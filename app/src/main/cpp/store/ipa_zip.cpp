#include "store/ipa_zip.h"

#include "core/fmt.h"
#include <set>

#include "core/error.h"
#include "core/operation.h"
#include "core/plist.h"
#include "core/strings.h"
#include "core/zip.h"

namespace ipa::store {

namespace {

constexpr uint32_t kLocal = 0x04034b50;
constexpr uint32_t kCentral = 0x02014b50;
constexpr uint32_t kDescriptor = 0x08074b50;
constexpr uint32_t kEnd = 0x06054b50;
constexpr uint32_t kEnd64 = 0x06064b50;
constexpr uint32_t kLocator64 = 0x07064b50;
constexpr uint16_t kZip64Extra = 1;

uint16_t at_least_zip_version(uint16_t value, uint8_t minimum) {
    return uint16_t((value & 0xff00) | std::max<uint8_t>(uint8_t(value), minimum));
}

void append_extra(Bytes& extra, BytesView payload) {
    ensure(payload.size() <= UINT16_MAX, "ZIP64 extra field is too large");
    put_le16(extra, kZip64Extra);
    put_le16(extra, uint16_t(payload.size()));
    append(extra, payload);
}

Bytes without_zip64(BytesView extra) {
    Bytes result;
    BytesView rest = extra;
    while (!rest.empty()) {
        ensure(rest.size() >= 4, "truncated ZIP extra field");
        size_t size = size_t(le16(rest.data() + 2)) + 4;
        ensure(size <= rest.size(), "invalid ZIP extra field length");
        if (le16(rest.data()) != kZip64Extra) append(result, rest.subspan(0, size));
        rest = rest.subspan(size);
    }
    return result;
}

uint16_t checked_len(size_t length, const char* what) {
    if (length > UINT16_MAX) {
        Error error("out of range integral type conversion attempted");
        throw error.context(ipa::fmt("{} is too long for ZIP", what));
    }
    return uint16_t(length);
}

Bytes raw_central_name(RandomAccess& source, uint64_t offset) {
    uint8_t header[46];
    source.read_exact_at(offset, header, sizeof header);
    ensure(le32(header) == kCentral, "invalid IPA ZIP central header");
    return source.read_bytes_at(offset + 46, le16(header + 28));
}

class OutputStream {
public:
    explicit OutputStream(fs::File& file) : file_(file), position_(file.seek(0, SEEK_CUR)) {}
    uint64_t position() const { return position_; }
    void write(const uint8_t* data, size_t size) {
        file_.write_all(data, size);
        position_ += size;
    }
    void write(BytesView data) { write(data.data(), data.size()); }
    void write_le16(uint16_t value) {
        uint8_t bytes[2];
        store_le16(bytes, value);
        write(bytes, 2);
    }
    void write_le32(uint32_t value) {
        uint8_t bytes[4];
        store_le32(bytes, value);
        write(bytes, 4);
    }
    void write_le64(uint64_t value) {
        uint8_t bytes[8];
        store_le64(bytes, value);
        write(bytes, 8);
    }

private:
    fs::File& file_;
    uint64_t position_;
};

void copy_member(zip::Archive& archive, OutputStream& output, Bytes& central_records, size_t index) {
    RandomAccess& source = archive.source();
    const zip::Entry& entry = archive.entry(index);
    uint64_t compressed = entry.compressed_size;
    uint64_t uncompressed = entry.size;
    uint32_t crc = entry.crc32;
    uint64_t data_start = with_context("locate IPA ZIP member data", [&] { return archive.data_start(index); });
    uint8_t central[46];
    source.read_exact_at(entry.central_header_start, central, sizeof central);
    ensure(le32(central) == kCentral, "invalid IPA ZIP central header");
    size_t central_name_len = le16(central + 28);
    size_t central_extra_len = le16(central + 30);
    size_t comment_len = le16(central + 32);
    Bytes central_metadata =
        source.read_bytes_at(entry.central_header_start + 46, central_name_len + central_extra_len + comment_len);
    BytesView name(central_metadata.data(), central_name_len);

    uint8_t local[30];
    source.read_exact_at(entry.header_start, local, sizeof local);
    ensure(le32(local) == kLocal, "invalid IPA ZIP local header");
    size_t local_name_len = le16(local + 26);
    size_t local_extra_len = le16(local + 28);
    Bytes local_metadata = source.read_bytes_at(entry.header_start + 30, local_name_len + local_extra_len);
    ensure(equal(BytesView(local_metadata.data(), local_name_len), name), "IPA ZIP local name mismatch");
    ensure(entry.header_start + 30 + local_metadata.size() == data_start, "IPA ZIP data offset mismatch");

    bool directory = !name.empty() && name.back() == '/';
    uint16_t method = le16(central + 10);
    bool is_stored = method == 0 || directory;
    bool is_deflated = method == 8 && !directory;
    uint16_t flags = le16(central + 8);
    ensure((flags & 1) == 0, "ZIP-encrypted IPA members are unsupported");
    if (is_stored) {
        flags &= uint16_t(~8);
    } else if (is_deflated) {
        flags |= 8;
    }
    bool uses_descriptor = (flags & 8) != 0;
    store_le16(local + 6, flags);
    store_le16(central + 8, flags);

    bool large_size = compressed >= UINT32_MAX || uncompressed >= UINT32_MAX;
    Bytes local_extra = without_zip64(BytesView(local_metadata).subspan(local_name_len));
    if (large_size) {
        Bytes sizes;
        if (uses_descriptor) {
            put_le64(sizes, 0);
            put_le64(sizes, 0);
        } else {
            put_le64(sizes, uncompressed);
            put_le64(sizes, compressed);
        }
        append_extra(local_extra, sizes);
        store_le16(local + 4, at_least_zip_version(le16(local + 4), 45));
    }
    store_le16(local + 28, checked_len(local_extra.size(), "local extra"));
    if (uses_descriptor) {
        store_le32(local + 14, 0);
        store_le32(local + 18, large_size ? UINT32_MAX : 0);
        store_le32(local + 22, large_size ? UINT32_MAX : 0);
    } else {
        store_le32(local + 14, crc);
        store_le32(local + 18, uint32_t(std::min<uint64_t>(compressed, UINT32_MAX)));
        store_le32(local + 22, uint32_t(std::min<uint64_t>(uncompressed, UINT32_MAX)));
    }

    uint64_t offset = output.position();
    output.write(local, sizeof local);
    output.write(name);
    output.write(local_extra);
    std::vector<uint8_t> buffer(64 * 1024);
    uint64_t copied = 0;
    while (copied < compressed) {
        op::check();
        size_t want = size_t(std::min<uint64_t>(buffer.size(), compressed - copied));
        size_t count = source.read_at(data_start + copied, buffer.data(), want);
        if (count == 0) break;
        output.write(buffer.data(), count);
        copied += count;
    }
    ensure(copied == compressed, "truncated IPA ZIP member");
    if (uses_descriptor) {
        output.write_le32(kDescriptor);
        output.write_le32(crc);
        if (large_size) {
            output.write_le64(compressed);
            output.write_le64(uncompressed);
        } else {
            output.write_le32(uint32_t(compressed));
            output.write_le32(uint32_t(uncompressed));
        }
    }

    Bytes central_extra = without_zip64(BytesView(central_metadata).subspan(central_name_len, central_extra_len));
    Bytes zip64;
    if (uncompressed >= UINT32_MAX) put_le64(zip64, uncompressed);
    if (compressed >= UINT32_MAX) put_le64(zip64, compressed);
    if (offset >= UINT32_MAX) put_le64(zip64, offset);
    if (!zip64.empty()) {
        append_extra(central_extra, zip64);
        store_le16(central + 6, at_least_zip_version(le16(central + 6), 45));
        store_le16(central + 4, at_least_zip_version(le16(central + 4), 45));
    }
    store_le16(central + 30, checked_len(central_extra.size(), "central extra"));
    store_le32(central + 16, crc);
    store_le32(central + 20, uint32_t(std::min<uint64_t>(compressed, UINT32_MAX)));
    store_le32(central + 24, uint32_t(std::min<uint64_t>(uncompressed, UINT32_MAX)));
    store_le32(central + 42, uint32_t(std::min<uint64_t>(offset, UINT32_MAX)));
    append(central_records, BytesView(central, sizeof central));
    append(central_records, name);
    append(central_records, central_extra);
    append(central_records, BytesView(central_metadata).subspan(central_name_len + central_extra_len));
}

}  // namespace

void repack_ipa(const std::string& source_path, const std::string& replacements_path, fs::File& output_file) {
    zip::Archive source = zip::Archive::open_file(source_path);
    zip::Archive replacements = zip::Archive::open_file(replacements_path);
    std::set<Bytes> replacement_names;
    for (size_t index = 0; index < replacements.size(); ++index) {
        replacement_names.insert(raw_central_name(replacements.source(), replacements.entry(index).central_header_start));
    }
    OutputStream output(output_file);
    Bytes central_records;
    uint64_t count = 0;
    for (size_t index = 0; index < source.size(); ++index) {
        Bytes name = raw_central_name(source.source(), source.entry(index).central_header_start);
        if (replacement_names.contains(name)) continue;
        copy_member(source, output, central_records, index);
        ++count;
    }
    for (size_t index = 0; index < replacements.size(); ++index) {
        copy_member(replacements, output, central_records, index);
        ++count;
    }
    uint64_t central_offset = output.position();
    output.write(central_records);
    uint64_t central_size = central_records.size();
    const Bytes& comment = source.archive_comment();
    uint16_t comment_len = checked_len(comment.size(), "archive comment");
    bool needs_zip64 = count >= UINT16_MAX || central_size >= UINT32_MAX || central_offset >= UINT32_MAX;
    if (needs_zip64) {
        uint64_t end64_offset = output.position();
        output.write_le32(kEnd64);
        output.write_le64(44);
        output.write_le16(45);
        output.write_le16(45);
        output.write_le32(0);
        output.write_le32(0);
        output.write_le64(count);
        output.write_le64(count);
        output.write_le64(central_size);
        output.write_le64(central_offset);
        output.write_le32(kLocator64);
        output.write_le32(0);
        output.write_le64(end64_offset);
        output.write_le32(1);
    }
    output.write_le32(kEnd);
    output.write_le16(0);
    output.write_le16(0);
    output.write_le16(uint16_t(std::min<uint64_t>(count, UINT16_MAX)));
    output.write_le16(uint16_t(std::min<uint64_t>(count, UINT16_MAX)));
    output.write_le32(uint32_t(std::min<uint64_t>(central_size, UINT32_MAX)));
    output.write_le32(uint32_t(std::min<uint64_t>(central_offset, UINT32_MAX)));
    output.write_le16(comment_len);
    output.write(comment);
}

void validate_ipa_platform(const std::string& path, Platform platform) {
    const char* expected = nullptr;
    switch (platform) {
        case Platform::Iphone:
        case Platform::Ipad: expected = "iPhoneOS"; break;
        case Platform::Appletv: expected = "AppleTVOS"; break;
        case Platform::Watchos: expected = "WatchOS"; break;
        case Platform::Visionos: expected = "XROS"; break;
        case Platform::Unknown:
        case Platform::Macos: return;
    }
    if (!fs::exists(path)) {
        Error error = Error::io(ipa::fmt("open {}", path), ENOENT);
        throw error.context(ipa::fmt("open IPA {}", path));
    }
    zip::Archive archive = with_context("open IPA ZIP", [&] { return zip::Archive::open_file(path); });
    for (size_t index = 0; index < archive.size(); ++index) {
        const zip::Entry& entry = archive.entry(index);
        std::string entry_name = str::utf8_lossy(entry.name);
        auto parts = str::split(entry_name, '/');
        if (parts.size() != 3 || parts[0] != "Payload" || !parts[1].ends_with(".app") || parts[2] != "Info.plist") continue;
        Bytes data = with_context("read IPA Info.plist", [&] { return archive.read(index); });
        Plist info = with_context("decode IPA Info.plist", [&] { return Plist::parse(data); });
        if (!info.as_dictionary()) bail("IPA Info.plist is not a dictionary");
        const Plist* declared = info.get("CFBundleSupportedPlatforms");
        if (!declared && std::string_view(expected) == "iPhoneOS") return;
        if (declared && declared->as_array()) {
            for (const Plist& value : *declared->as_array()) {
                if (const std::string* text = value.as_string(); text && *text == expected) return;
            }
        }
    }
    bail(ipa::fmt("downloaded package does not declare {} support", expected));
}

}  // namespace ipa::store
