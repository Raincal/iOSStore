#include "sap/arm64_compat.h"

#include <array>
#include "core/fmt.h"
#include <optional>

#include "core/bytes.h"
#include "core/error.h"
#include "emu/unicorn_engine.h"

namespace ipa::sap {
namespace {

constexpr uint32_t kAtomicMask = 0xffe0'fc00;
constexpr uint32_t kCasal32 = 0x88e0'fc00;
constexpr uint32_t kCasal64 = 0xc8e0'fc00;
constexpr uint32_t kSwpal32 = 0xb8e0'8000;
constexpr uint32_t kSwpal64 = 0xf8e0'8000;
constexpr uint32_t kEor3Mask = 0xffe0'8000;
constexpr uint32_t kEor3 = 0xce00'0000;

enum class Kind { Eor3, Casal, Swpal };
struct Instruction {
    Kind kind;
    size_t width;
};

std::optional<Instruction> classify(uint32_t instruction) {
    if ((instruction & kEor3Mask) == kEor3) return Instruction{Kind::Eor3, 0};
    switch (instruction & kAtomicMask) {
        case kCasal32: return Instruction{Kind::Casal, 4};
        case kCasal64: return Instruction{Kind::Casal, 8};
        case kSwpal32: return Instruction{Kind::Swpal, 4};
        case kSwpal64: return Instruction{Kind::Swpal, 8};
        default: return std::nullopt;
    }
}

int general_register(uint32_t index) {
    if (index <= 28) return emu::REG_X0 + int(index);
    if (index == 29) return emu::REG_X29;
    if (index == 30) return emu::REG_X30;
    bailf("invalid arm64 general register {}", index);
}

// Register/memory access shared by the hook-context and engine variants.
template <typename Access>
void emulate_eor3(Access& access, uint32_t instruction) {
    int destination = int(instruction & 31);
    int first = int((instruction >> 5) & 31);
    int third = int((instruction >> 10) & 31);
    int second = int((instruction >> 16) & 31);
    auto a = access.reg_read_128(emu::REG_V0 + first);
    auto b = access.reg_read_128(emu::REG_V0 + second);
    auto c = access.reg_read_128(emu::REG_V0 + third);
    std::array<uint8_t, 16> result{};
    for (size_t index = 0; index < 16; ++index) result[index] = uint8_t(a[index] ^ b[index] ^ c[index]);
    access.reg_write_128(emu::REG_V0 + destination, result);
}

template <typename Access>
uint64_t read_value_register(Access& access, uint32_t index) {
    return index == 31 ? 0 : access.reg_read(general_register(index));
}

template <typename Access>
void write_value_register(Access& access, uint32_t index, uint64_t value) {
    if (index != 31) access.reg_write(general_register(index), value);
}

}  // namespace

bool needs_compat_hook(uint32_t instruction) { return classify(instruction).has_value(); }

void emulate_preserved_pointer_auth(const emu::HookContext& context, uint64_t address, uint32_t prepared) {
    uint64_t next;
    if (__builtin_add_overflow(address, uint64_t(4), &next)) bail("arm64 instruction address overflows");
    if (prepared == 0xd503'201f) {
        context.reg_write(emu::REG_PC, next);
    } else if (prepared == 0xd65f'03c0) {
        context.reg_write(emu::REG_PC, context.reg_read(emu::REG_X30));
    } else if ((prepared & 0xffff'fc1f) == 0xd61f'0000) {
        uint32_t reg = (prepared >> 5) & 31;
        context.reg_write(emu::REG_PC, context.reg_read(general_register(reg)));
    } else if ((prepared & 0xffff'fc1f) == 0xd63f'0000) {
        uint32_t reg = (prepared >> 5) & 31;
        uint64_t target = context.reg_read(general_register(reg));
        context.reg_write(emu::REG_X30, next);
        context.reg_write(emu::REG_PC, target);
    } else {
        bailf("unsupported preserved arm64e instruction at {:#x}", address);
    }
}

bool emulate_hook_instruction(const emu::HookContext& context, uint64_t address, uint32_t instruction) {
    auto kind = classify(instruction);
    if (!kind) return false;
    if (kind->kind == Kind::Eor3) {
        emulate_eor3(context, instruction);
    } else {
        const size_t width = kind->width;
        uint32_t source = (instruction >> 16) & 31;
        uint32_t base = (instruction >> 5) & 31;
        uint32_t destination = instruction & 31;
        uint64_t operand = base == 31 ? context.reg_read(emu::REG_SP) : context.reg_read(general_register(base));
        Bytes memory = context.mem_read(operand, width);
        uint8_t padded[8] = {};
        std::memcpy(padded, memory.data(), width);
        uint64_t old_value = le64(padded);
        uint64_t source_value = read_value_register(context, source);
        if (width == 4) source_value = uint32_t(source_value);
        uint8_t encoded[8];
        if (kind->kind == Kind::Casal) {
            uint64_t new_value = read_value_register(context, destination);
            if (width == 4) new_value = uint32_t(new_value);
            if (old_value == source_value) {
                store_le64(encoded, new_value);
                context.mem_write(operand, BytesView(encoded, width));
            }
            write_value_register(context, source, old_value);
        } else {
            store_le64(encoded, source_value);
            context.mem_write(operand, BytesView(encoded, width));
            write_value_register(context, destination, old_value);
        }
    }
    uint64_t next;
    if (__builtin_add_overflow(address, uint64_t(4), &next)) bail("arm64 instruction address overflows");
    context.reg_write(emu::REG_PC, next);
    return true;
}

bool emulate_invalid_instruction(emu::Engine& engine) {
    uint64_t pc = with_context("read arm64 instruction address", [&] { return engine.reg_read(emu::REG_PC); });
    uint8_t data[4];
    try {
        engine.mem_read_into(pc, data, 4);
    } catch (const Error&) {
        return false;
    }
    uint32_t instruction = le32(data);
    auto kind = classify(instruction);
    if (!kind) return false;
    if (kind->kind == Kind::Eor3) {
        emulate_eor3(engine, instruction);
    } else {
        const size_t width = kind->width;
        uint32_t source = (instruction >> 16) & 31;
        uint32_t base = (instruction >> 5) & 31;
        uint32_t destination = instruction & 31;
        uint64_t address = base == 31 ? engine.reg_read(emu::REG_SP) : engine.reg_read(general_register(base));
        uint8_t padded[8] = {};
        with_context_lazy([&] { return ipa::fmt("read arm64 atomic operand at {:#x}", address); },
                          [&] { engine.mem_read_into(address, padded, width); });
        uint64_t old_value = le64(padded);
        uint64_t source_value = read_value_register(engine, source);
        if (width == 4) source_value = uint32_t(source_value);
        auto write_memory = [&](uint64_t value) {
            uint8_t encoded[8];
            store_le64(encoded, value);
            with_context_lazy([&] { return ipa::fmt("write arm64 atomic operand at {:#x}", address); },
                              [&] { engine.mem_write(address, BytesView(encoded, width)); });
        };
        if (kind->kind == Kind::Casal) {
            uint64_t new_value = read_value_register(engine, destination);
            if (width == 4) new_value = uint32_t(new_value);
            if (old_value == source_value) write_memory(new_value);
            write_value_register(engine, source, old_value);
        } else {
            write_memory(source_value);
            write_value_register(engine, destination, old_value);
        }
    }
    uint64_t next;
    if (__builtin_add_overflow(pc, uint64_t(4), &next)) bail("arm64 instruction address overflows");
    with_context("advance arm64 instruction address", [&] { engine.reg_write(emu::REG_PC, next); });
    return true;
}

}  // namespace ipa::sap
