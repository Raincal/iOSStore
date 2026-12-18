// Port of ipatool-rs src/sap_archive.rs.

#include "assets/sap_archive.h"

#include "core/fmt.h"

#include "assets/sap_remote.h"
#include "core/error.h"

namespace ipa::assets::detail {

ArchiveEntry pinned_entry(zip::Archive& archive, const EntrySpec& spec) {
    std::optional<size_t> index = archive.find(spec.name);
    if (!index) {
        Error error("specified file not found in archive");
        error.context(ipa::fmt("restore image does not contain {}", spec.name));
        throw error;
    }
    const zip::Entry& file = archive.entry(*index);
    if (file.method != zip::kStored || file.compressed_size != spec.size || file.size != spec.size)
        bailf("restore member {} does not match the pinned image", spec.name);
    uint64_t offset = with_context("restore member data offset is unavailable",
                                   [&] { return archive.data_start(*index); });
    return ArchiveEntry{offset, spec.size};
}

PinnedRestore PinnedRestore::open_source(std::shared_ptr<RandomAccess> remote) {
    zip::Archive archive = with_context("read pinned macOS restore archive",
                                        [&] { return zip::Archive(remote); });
    ArchiveEntry file_system = pinned_entry(archive, kFileSystemImage);
    ArchiveEntry system_os = pinned_entry(archive, kSystemOsImage);
    for (const ArchiveEntry& entry : {file_system, system_os}) {
        if (entry.offset > UINT64_MAX - entry.size || entry.offset + entry.size > remote->size())
            bail("pinned restore member exceeds remote image");
    }
    return PinnedRestore{std::move(remote), file_system, system_os};
}

PinnedRestore PinnedRestore::open() { return open_source(RemoteFile::open_pinned()); }

}  // namespace ipa::assets::detail
