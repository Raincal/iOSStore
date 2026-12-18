#include "store/ipa_patch.h"

#include <fcntl.h>
#include <sys/stat.h>

#include "core/fmt.h"
#include <set>

#include "core/error.h"
#include "core/fs.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/zip.h"
#include "store/ipa_zip.h"

namespace ipa::store {

namespace {

struct ArchiveIndex {
    std::optional<std::string> bundle;
    std::optional<size_t> info_index;
    std::vector<std::pair<std::string, size_t>> manifests;
    std::set<std::string> entries;  // non-empty Payload/ members
};

ArchiveIndex scan(zip::Archive& archive) {
    ArchiveIndex index;
    for (size_t i = 0; i < archive.size(); ++i) {
        op::check();
        const zip::Entry& entry = archive.entry(i);
        std::string entry_name = str::utf8_lossy(entry.name);
        auto parts = str::split(entry_name, '/');
        if (parts.size() == 3 && parts[0] == "Payload" && parts[1].ends_with(".app") && parts[1].size() > 4 &&
            parts[2] == "Info.plist" && !index.info_index) {
            index.bundle = parts[1];
            index.info_index = i;
        }
        if (parts.size() == 4 && parts[0] == "Payload" && parts[1].ends_with(".app") && parts[2] == "SC_Info" &&
            parts[3] == "Manifest.plist") {
            index.manifests.emplace_back(parts[1], i);
        }
        if (entry_name.starts_with("Payload/") && entry.size > 0) index.entries.insert(entry_name);
    }
    return index;
}

Plist read_plist_entry(zip::Archive& archive, size_t index) {
    Bytes data = with_context("read IPA plist entry", [&] { return archive.read(index); });
    return with_context("decode IPA plist", [&] { return Plist::parse(data); });
}

std::optional<size_t> manifest_for(const ArchiveIndex& index, const std::string& bundle) {
    for (const auto& [name, position] : index.manifests) {
        if (name == bundle) return position;
    }
    return std::nullopt;
}

std::vector<std::string> sinf_paths(zip::Archive& archive, size_t count) {
    ArchiveIndex index = scan(archive);
    if (!index.bundle) bail("IPA has no top-level app Info.plist");
    const std::string& bundle = *index.bundle;
    if (auto manifest_index = manifest_for(index, bundle)) {
        Plist manifest = read_plist_entry(archive, *manifest_index);
        const Plist* paths = manifest.get("SinfPaths");
        if (!paths || !paths->as_array()) bail("IPA SINF manifest has no paths");
        if (paths->as_array()->size() != count) bail("IPA SINF manifest count does not match Store SINF count");
        std::vector<std::string> out;
        for (const Plist& value : *paths->as_array()) {
            const std::string* relative = value.as_string();
            if (!relative) bail("invalid IPA SINF path");
            bool unsafe = relative->empty() || relative->starts_with('/') || relative->find('\\') != std::string::npos;
            for (const std::string& part : str::split(*relative, '/')) {
                if (part.empty() || part == "." || part == "..") unsafe = true;
            }
            if (unsafe) bail("unsafe IPA SINF path");
            out.push_back(ipa::fmt("Payload/{}/{}", bundle, *relative));
        }
        return out;
    }
    Plist info = read_plist_entry(archive, *index.info_index);
    const Plist* executable = info.get("CFBundleExecutable");
    const std::string* name = executable ? executable->as_string() : nullptr;
    if (!name || name->empty() || name->find('/') != std::string::npos || name->find('\\') != std::string::npos) {
        bail("IPA has no valid CFBundleExecutable");
    }
    return {ipa::fmt("Payload/{}/SC_Info/{}.sinf", bundle, *name)};
}

bool manifest_requires_missing_sinf(zip::Archive& archive) {
    ArchiveIndex index = scan(archive);
    if (!index.bundle) return false;
    auto manifest_index = manifest_for(index, *index.bundle);
    if (!manifest_index) return false;
    Plist manifest = read_plist_entry(archive, *manifest_index);
    const Plist* paths = manifest.get("SinfPaths");
    if (!paths || !paths->as_array() || paths->as_array()->empty()) return false;
    for (const Plist& value : *paths->as_array()) {
        const std::string* relative = value.as_string();
        if (!relative) return true;
        if (!index.entries.contains(ipa::fmt("Payload/{}/{}", *index.bundle, *relative))) return true;
    }
    return false;
}

// tempfile::Builder::make_in with mode 0644, preserving an existing destination's permissions.
fs::TempFile output_file(const std::string& parent, const std::string& destination) {
    std::optional<uint32_t> existing_permissions;
    try {
        if (auto meta = fs::metadata(destination)) existing_permissions = meta->mode & 07777;
    } catch (Error& error) {
        throw error.context("inspect existing IPA permissions");
    }
    fs::TempFile output = fs::TempFile::create_in(parent, ".tmp");
    // NamedTempFile defaults to 0600; the Rust engine created the file with 0644 (minus umask).
    mode_t mask = ::umask(0);
    ::umask(mask);
    uint32_t mode = existing_permissions ? *existing_permissions : (0644 & ~uint32_t(mask));
    try {
        output.file().set_permissions(mode);
    } catch (Error& error) {
        if (existing_permissions) throw error.context("preserve existing IPA permissions");
        throw;
    }
    return output;
}

class FileSink final : public Writer {
public:
    explicit FileSink(fs::File& file) : file_(file) {}
    void write(const uint8_t* data, size_t size) override { file_.write_all(data, size); }
    using Writer::write;

private:
    fs::File& file_;
};

}  // namespace

void patch_ipa(const std::string& source, const std::string& destination, const Plist& metadata,
               const std::string& apple_id, BytesView artwork, const std::vector<Plist>& sinfs) {
    if (!fs::exists(source)) {
        Error error = Error::io(ipa::fmt("open {}", source), ENOENT);
        throw error.context(ipa::fmt("open IPA {}", source));
    }
    zip::Archive archive = with_context("open downloaded IPA ZIP", [&] { return zip::Archive::open_file(source); });
    std::string parent = fs::parent(destination);
    if (parent.empty()) parent = ".";
    fs::TempFile output = with_context_lazy([&] { return ipa::fmt("create temporary IPA in {}", parent); },
                                            [&] { return output_file(parent, destination); });
    fs::TempFile additions =
        with_context_lazy([&] { return ipa::fmt("create temporary IPA entries in {}", parent); },
                          [&] { return fs::TempFile::create_in(parent, ".tmp"); });
    {
        zip::Writer writer(additions.file());
        if (!artwork.empty()) {
            with_context("create IPA artwork entry", [&] { writer.start_file("iTunesArtwork"); });
            with_context("write IPA artwork", [&] { writer.write(artwork); });
        }
        if (!metadata.as_dictionary()) bail("Store IPA metadata is not a dictionary");
        Plist patched = metadata;
        patched.set("apple-id", Plist(apple_id));
        patched.set("userName", Plist(apple_id));
        with_context("create IPA metadata entry", [&] { writer.start_file("iTunesMetadata.plist"); });
        Bytes encoded = with_context("write IPA metadata", [&] { return patched.to_binary(); });
        with_context("write IPA metadata", [&] { writer.write(encoded); });
        if (!sinfs.empty()) {
            std::vector<std::string> paths = sinf_paths(archive, sinfs.size());
            for (size_t i = 0; i < paths.size() && i < sinfs.size(); ++i) {
                const Plist& sinf = sinfs[i];
                if (!sinf.as_dictionary()) bail("Store SINF entry is not a dictionary");
                BytesView data;
                if (const Plist* field = sinf.get("sinf")) {
                    const Bytes* bytes = field->as_data();
                    if (!bytes) bail("Store SINF data has an invalid type");
                    data = *bytes;
                }
                with_context("create IPA SINF entry", [&] { writer.start_file(paths[i]); });
                with_context("write IPA SINF", [&] { writer.write(data); });
            }
        } else if (manifest_requires_missing_sinf(archive)) {
            bail(ErrorKind::LicenseRequired, "a license is required for this app");
        }
        with_context("finalize IPA replacement entries", [&] { writer.finish(); });
    }
    with_context("repack IPA ZIP", [&] {
        output.file().seek(0, SEEK_SET);
        repack_ipa(source, additions.path(), output.file());
    });
    with_context("sync patched IPA", [&] { output.file().sync(); });
    bool preserve_existing = op::transfer_identity().has_value();
    op::publish([&] {
        with_context_lazy([&] { return ipa::fmt("publish patched IPA {}", destination); }, [&] {
            if (preserve_existing) {
                output.persist_noclobber(destination);
            } else {
                output.persist(destination);
            }
        });
    });
}

}  // namespace ipa::store
