// Locates the pinned encrypted cryptex images inside the macOS restore ZIP
// (port of ipatool-rs src/sap_archive.rs).
#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

#include "core/io.h"
#include "core/zip.h"

namespace ipa::assets::detail {

struct ArchiveEntry {
    uint64_t offset = 0;
    uint64_t size = 0;
    bool operator==(const ArchiveEntry&) const = default;
};

struct EntrySpec {
    const char* name;
    uint64_t size;
};

inline constexpr EntrySpec kFileSystemImage{"043-70867-640.dmg.aea", 11274289152ULL};
inline constexpr EntrySpec kSystemOsImage{"043-70701-651.dmg.aea", 2415919104ULL};

// Exact Stored member of the pinned size; returns its data offset.
ArchiveEntry pinned_entry(zip::Archive& archive, const EntrySpec& spec);

struct PinnedRestore {
    std::shared_ptr<RandomAccess> remote;
    ArchiveEntry file_system;
    ArchiveEntry system_os;

    static PinnedRestore open();
    // Same as open() over any source (tests).
    static PinnedRestore open_source(std::shared_ptr<RandomAccess> remote);
};

}  // namespace ipa::assets::detail
