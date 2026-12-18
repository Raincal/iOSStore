// External function and data addresses used by the pinned macOS 27.0.1
// AppleMediaServices shared-cache image (port of ipatool-rs sap_prelinked.rs).
#pragma once

#include <array>
#include <cstdint>
#include <utility>

#include "sap/machimage.h"

namespace ipa::sap::prelinked {

struct Address {
    uint64_t address;
    const char* name;
};

extern const std::array<Address, 23> kFunctions;
extern const std::array<Address, 2> kSlots;

// Map the pinned external addresses and install direct branches/data pointers.
void install(Memory& memory, const SymbolResolver& resolve);

}  // namespace ipa::sap::prelinked
