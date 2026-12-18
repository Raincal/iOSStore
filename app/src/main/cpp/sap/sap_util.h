// Small helpers shared by the SAP guest modules (not part of the Rust layout).
#pragma once

#include <cstddef>
#include <cstdint>

namespace ipa::emu {
class Engine;
class HookContext;
}  // namespace ipa::emu

namespace ipa::sap::detail {

// Strict UTF-8 validation (Rust String::from_utf8 / str::from_utf8).
bool valid_utf8(const uint8_t* data, size_t size);

// Zero `size` guest bytes without allocating a size-sized host buffer.
void write_zeros(emu::Engine& engine, uint64_t address, uint64_t size);
void write_zeros(const emu::HookContext& context, uint64_t address, uint64_t size);

}  // namespace ipa::sap::detail
