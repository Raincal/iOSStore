// Guest memory region type shared by the Mach-O image loader (port of the
// MemoryRegion part of ipatool-rs store_memory.rs; the Store profile page
// grouping is only used by the StoreRuntime guest, which the app does not need).
#pragma once

#include <cstdint>

namespace ipa::sap {

struct MemoryRegion {
    uint64_t address = 0;
    uint64_t size = 0;

    bool operator==(const MemoryRegion&) const = default;
};

}  // namespace ipa::sap
