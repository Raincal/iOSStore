// Fallback for ARM64 instructions unsupported by the pinned Unicorn runtime
// (port of ipatool-rs arm64_compat.rs).
#pragma once

#include <cstdint>

namespace ipa::emu {
class Engine;
class HookContext;
}  // namespace ipa::emu

namespace ipa::sap {

bool needs_compat_hook(uint32_t instruction);

// Execute the unsigned instruction that the image loader would have written at
// a preserved arm64e text site, while leaving its original bytes intact.
void emulate_preserved_pointer_auth(const emu::HookContext& context, uint64_t address, uint32_t prepared);

// Execute a compatibility opcode from a Unicorn code hook and skip its native
// instruction. Returns false when the opcode is outside the compatibility set.
bool emulate_hook_instruction(const emu::HookContext& context, uint64_t address, uint32_t instruction);

// Emulate the instruction at PC after Unicorn reports an invalid instruction.
// Returns false when the opcode is outside the compatibility set.
bool emulate_invalid_instruction(emu::Engine& engine);

}  // namespace ipa::sap
