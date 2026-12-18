// Read an IPA's top-level application metadata and FairPlay encryption state
// (port of the former Rust bridge ipacore/ipa_inspect.rs).
#include <algorithm>
#include "core/fmt.h"

#include "core/bytes.h"
#include "core/error.h"
#include "core/plist.h"
#include "core/strings.h"
#include "core/zip.h"
#include "engine/engine.h"

namespace ipa::engine {
namespace {

constexpr uint32_t kLcEncryptionInfo = 0x21;
constexpr uint32_t kLcEncryptionInfo64 = 0x2c;
constexpr size_t kSliceHeader = 64 * 1024;
// Upper bound on Mach-O candidates opened per IPA (each read is a few KB).
constexpr size_t kMaxImages = 1024;

const char* arch_name(uint32_t cpu) {
    switch (cpu) {
        case 0x0100000c: return "arm64";
        case 0x0200000c: return "arm64_32";
        case 12: return "armv7";
        case 0x01000007: return "x86_64";
        default: return "other";
    }
}

size_t read_full(Reader& reader, uint8_t* buffer, size_t size) {
    size_t total = 0;
    while (total < size) {
        size_t count = reader.read(buffer + total, size - total);
        if (count == 0) break;
        total += count;
    }
    return total;
}

Json slice_state(BytesView header, std::optional<uint32_t> fat_cpu) {
    if (header.size() < 28) bail("Mach-O header is truncated");
    uint32_t magic = le32(header.data());
    bool wide;
    if (magic == 0xfeedfacf) wide = true;
    else if (magic == 0xfeedface) wide = false;
    else bail("not a Mach-O slice");
    uint32_t cpu = le32(header.data() + 4);
    size_t commands = std::min<size_t>(le32(header.data() + 16), 4096);
    size_t offset = wide ? 32 : 28;
    std::optional<uint32_t> cryptid;
    for (size_t i = 0; i < commands; ++i) {
        if (offset + 8 > header.size()) break;
        uint32_t command = le32(header.data() + offset);
        size_t size = le32(header.data() + offset + 4);
        if (size < 8) break;
        if ((command == kLcEncryptionInfo || command == kLcEncryptionInfo64) && offset + 20 <= header.size()) {
            cryptid = le32(header.data() + offset + 16);
            break;
        }
        offset += size;
    }
    uint32_t selected = fat_cpu.value_or(cpu);
    return Json::object({{"cpuType", selected},
                         {"arch", arch_name(selected)},
                         {"cryptid", cryptid ? Json(*cryptid) : Json()}});
}

// Report every slice's cryptid. Fat headers are big-endian; thin Mach-O
// headers are little-endian on all Apple ARM targets.
Json cryptid(Reader& entry) {
    Bytes head(4096);
    head.resize(read_full(entry, head.data(), head.size()));
    if (head.size() < 8) bail("executable is too short");
    uint32_t magic_be = be32(head.data());
    Json::Array slices;
    if (magic_be == 0xcafebabe || magic_be == 0xcafebabf) {
        bool wide = magic_be == 0xcafebabf;
        size_t count = be32(head.data() + 4);
        size_t stride = wide ? 32 : 20;
        std::vector<std::pair<uint64_t, uint32_t>> offsets;
        for (size_t index = 0; index < std::min<size_t>(count, 16); ++index) {
            size_t base = 8 + index * stride;
            if (base + stride > head.size()) break;
            uint32_t cpu = be32(head.data() + base);
            uint64_t offset = wide ? be64(head.data() + base + 8) : uint64_t(be32(head.data() + base + 8));
            offsets.emplace_back(offset, cpu);
        }
        std::sort(offsets.begin(), offsets.end());
        // Stream forward to each slice; the ZIP entry is not seekable.
        uint64_t position = head.size();
        Bytes buffered = head;
        uint64_t buffered_start = 0;
        for (auto [offset, cpu] : offsets) {
            Bytes header;
            if (offset < buffered_start) continue;
            if (offset < position) {
                size_t in_buf = size_t(offset - buffered_start);
                size_t take = std::min(buffered.size() - in_buf, kSliceHeader);
                header.assign(buffered.begin() + ptrdiff_t(in_buf),
                              buffered.begin() + ptrdiff_t(in_buf + take));
                if (header.size() < kSliceHeader) {
                    size_t need = kSliceHeader - header.size();
                    size_t old_size = header.size();
                    header.resize(old_size + need);
                    size_t got = read_full(entry, header.data() + old_size, need);
                    header.resize(old_size + got);
                    position += got;
                    buffered = header;
                    buffered_start = offset;
                }
            } else {
                entry.skip(offset - position);
                header.resize(kSliceHeader);
                size_t got = read_full(entry, header.data(), header.size());
                header.resize(got);
                position = offset + got;
                buffered = header;
                buffered_start = offset;
            }
            slices.push_back(slice_state(header, cpu));
        }
    } else {
        Bytes header = head;
        if (header.size() == 4096) {
            Bytes more(kSliceHeader - 4096);
            size_t got = read_full(entry, more.data(), more.size());
            header.insert(header.end(), more.begin(), more.begin() + ptrdiff_t(got));
        }
        slices.push_back(slice_state(header, std::nullopt));
    }
    bool encrypted = false;
    for (const auto& slice : slices) {
        auto id = slice["cryptid"].as_u64();
        if (id && *id != 0) encrypted = true;
    }
    return Json::object({{"encrypted", encrypted}, {"slices", Json(std::move(slices))}});
}

std::optional<Plist> read_info_plist(zip::Archive& archive, const std::string& name) {
    auto index = archive.find(name);
    if (!index) return std::nullopt;
    try {
        Bytes bytes = archive.read(*index, 8u << 20);
        Plist plist = Plist::parse(bytes);
        if (!plist.as_dictionary()) return std::nullopt;
        return plist;
    } catch (const Error&) {
        return std::nullopt;
    }
}

}  // namespace

Json inspect_ipa(const std::string& path) {
    zip::Archive archive = with_context(ipa::fmt("open {}", path), [&] { return zip::Archive::open_file(path); });

    std::string app_dir;
    for (const auto& entry : archive.entries()) {
        auto parts = str::splitn(entry.name, '/', 3);
        if (parts.size() == 3 && parts[0] == "Payload" && parts[1].size() > 4 &&
            parts[1].ends_with(".app")) {
            app_dir = "Payload/" + parts[1] + "/";
            break;
        }
    }
    if (app_dir.empty()) bail("not an IPA: no Payload/*.app bundle");

    // Info.plist is read when present and well-formed; an IPA without one is
    // still inspected (and decrypted) by its Mach-O images.
    auto info = read_info_plist(archive, app_dir + "Info.plist");
    auto text = [&](std::string_view key) -> Json {
        if (!info) return Json();
        const Plist* value = info->get(key);
        if (value && value->as_string()) return Json(*value->as_string());
        return Json();
    };
    Json executable = text("CFBundleExecutable");
    Json encryption;
    std::optional<size_t> main_index;
    bool main_ok = false;
    if (executable.is_string()) {
        if (auto index = archive.find(app_dir + *executable.as_string())) {
            main_index = *index;
            try {
                auto reader = archive.open(*index);
                encryption = cryptid(*reader);
                main_ok = true;
            } catch (const Error& error) {
                encryption = Json::object({{"error", error.full()}});
            }
        }
    }

    // Every executable image in the bundle: main binary, app extensions,
    // frameworks and dylibs. Candidates are extension-less files and dylibs;
    // anything that is not Mach-O is skipped by its magic.
    size_t images = 0;
    size_t candidates = 0;
    bool has_sinf = false;
    Json::Array encrypted_images;
    for (size_t index = 0; index < archive.size(); ++index) {
        const auto& entry = archive.entry(index);
        const std::string& name = entry.name;
        if (!name.starts_with(app_dir)) continue;
        if (name.ends_with(".sinf")) has_sinf = true;
        if (candidates >= kMaxImages) continue;
        std::string_view relative = std::string_view(name).substr(app_dir.size());
        auto slash = relative.rfind('/');
        std::string_view leaf = slash == std::string_view::npos ? relative : relative.substr(slash + 1);
        if (name.ends_with('/') || str::contains(relative, "_CodeSignature/") || leaf.empty() ||
            (str::contains(leaf, ".") && !leaf.ends_with(".dylib")))
            continue;
        ++candidates;
        if (entry.size < 4096) continue;
        try {
            Json state;
            if (main_index && index == *main_index) {
                if (!main_ok) continue;
                state = encryption;
            } else {
                auto reader = archive.open(index);
                state = cryptid(*reader);
            }
            ++images;
            if (state["encrypted"].as_bool() == std::optional<bool>(true))
                encrypted_images.push_back(Json(std::string(relative)));
        } catch (const Error&) {
        }
    }
    std::optional<bool> main_encrypted = encryption["encrypted"].as_bool();
    Json encrypted;
    if (images > 0) encrypted = Json(!encrypted_images.empty() || main_encrypted == std::optional<bool>(true));
    else if (main_encrypted) encrypted = Json(*main_encrypted);

    bool has_metadata = archive.find("iTunesMetadata.plist").has_value();
    Json name = text("CFBundleDisplayName");
    if (name.is_null()) name = text("CFBundleName");
    std::string bundle_directory = app_dir.substr(std::string("Payload/").size());
    bundle_directory.pop_back();
    return Json::object({{"bundleId", text("CFBundleIdentifier")},
                         {"name", name},
                         {"shortVersion", text("CFBundleShortVersionString")},
                         {"buildVersion", text("CFBundleVersion")},
                         {"minimumOsVersion", text("MinimumOSVersion")},
                         {"executable", executable},
                         {"bundleDirectory", bundle_directory},
                         {"encryption", encryption},
                         {"encrypted", encrypted},
                         {"machOImages", uint64_t(images)},
                         {"encryptedImages", Json(std::move(encrypted_images))},
                         {"hasSinf", has_sinf},
                         {"hasItunesMetadata", has_metadata}});
}

}  // namespace ipa::engine
