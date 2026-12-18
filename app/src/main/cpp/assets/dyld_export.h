// Reconstruction of a standalone Mach-O (with rebuilt linkedit) from the split
// dyld shared cache (port of ipatool-rs src/dyld_export.rs).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "assets/dyld_cache.h"
#include "assets/sap_system_os.h"
#include "core/bytes.h"

namespace ipa::assets::detail {

struct LinkeditResult {
    Bytes bytes;
    size_t original_symbols = 0;
    size_t exported_symbols = 0;
    size_t reexports = 0;
};

// Exports a cached dylib as a standalone Mach-O image.
Bytes export_image(SystemOsCache& cache, const std::string& path);

LinkeditResult rebuild_linkedit(SystemOsCache& cache, ImageLayout& layout,
                                const std::string& linkedit_suffix, uint64_t linkedit_offset,
                                uint64_t base_address);

struct ExportSymbol {
    Bytes name;
    uint8_t kind = 0;
    uint8_t section = 0;
    uint16_t description = 0;
    uint64_t value = 0;
};

// Re-export / exported symbols from an LC_DYLD_EXPORTS_TRIE payload.
std::vector<ExportSymbol> read_reexports(BytesView input, uint64_t base);

}  // namespace ipa::assets::detail
