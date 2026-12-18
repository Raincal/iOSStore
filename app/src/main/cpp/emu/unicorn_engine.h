// Typed Unicorn 2.1.4 operations for ARM64 and x86-64 guests
// (port of ipatool-rs unicorn_runtime/engine.rs; links libunicorn directly).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/error.h"

struct uc_struct;

namespace ipa::emu {

// ARM64 register identifiers as numbered by Unicorn 2 (UC_ARM64_REG_*).
constexpr int REG_X29 = 1;
constexpr int REG_X30 = 2;
constexpr int REG_NZCV = 3;
constexpr int REG_SP = 4;
constexpr int REG_X0 = 199;
constexpr int REG_X1 = 200;
constexpr int REG_V0 = 228;
constexpr int REG_PC = 260;
// X0..X28 are contiguous: REG_X0 + n.
constexpr int reg_x(int n) { return n == 29 ? REG_X29 : n == 30 ? REG_X30 : REG_X0 + n; }

// x86-64 register identifiers (UC_X86_REG_*).
namespace x86_reg {
constexpr int RAX = 35;
constexpr int RBP = 36;
constexpr int RBX = 37;
constexpr int RCX = 38;
constexpr int RDI = 39;
constexpr int RDX = 40;
constexpr int RIP = 41;
constexpr int RSI = 43;
constexpr int RSP = 44;
constexpr int R8 = 106;
constexpr int R9 = 107;
constexpr int R10 = 108;
constexpr int R11 = 109;
constexpr int R12 = 110;
constexpr int R13 = 111;
constexpr int R14 = 112;
constexpr int R15 = 113;
constexpr int FS_BASE = 245;  // UC_X86_REG_FS_BASE
constexpr int GS_BASE = 246;  // UC_X86_REG_GS_BASE
}  // namespace x86_reg

// Unicorn library version (uc_version).
std::pair<unsigned, unsigned> api_version();

class Engine;

// Access to the engine from inside hook callbacks (HookContext).
class HookContext {
public:
    explicit HookContext(Engine* engine) : engine_(engine) {}
    void stop() const;
    void mem_map(uint64_t address, size_t size) const;
    void mem_write(uint64_t address, BytesView data) const;
    Bytes mem_read(uint64_t address, size_t size) const;
    uint64_t reg_read(int reg) const;
    void reg_write(int reg, uint64_t value) const;
    std::array<uint8_t, 16> reg_read_128(int reg) const;
    void reg_write_128(int reg, const std::array<uint8_t, 16>& value) const;
    Engine& engine() const { return *engine_; }

private:
    Engine* engine_;
};

// Callback types. Exceptions thrown by callbacks are captured, emulation is
// stopped and the exception is rethrown from start_bounded().
using CodeHook = std::function<void(const HookContext&, uint64_t address, uint32_t size)>;
// Return true to retry the access after mapping memory, false to fault.
using FaultHook = std::function<bool(const HookContext&, uint64_t address, uint32_t size)>;
using AccessHook = std::function<void(const HookContext&, uint64_t address, uint32_t size)>;
// Memory guard: throw to reject an access of `size` bytes at `address`.
using GuardCheck = std::function<void(uint64_t address, uint64_t size)>;

class Engine {
public:
    // ARM64 engine with the maximum CPU model (UC_CPU_ARM64_MAX).
    static std::unique_ptr<Engine> arm64();
    static std::unique_ptr<Engine> x86_64();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool is_arm64() const { return is_arm64_; }

    void mem_map(uint64_t address, size_t size);  // RWX
    void mem_unmap(uint64_t address, size_t size);
    Bytes mem_read(uint64_t address, size_t size) const;
    void mem_read_into(uint64_t address, uint8_t* out, size_t size) const;
    void mem_write(uint64_t address, BytesView data);
    uint64_t reg_read(int reg) const;  // ARM64: rejects 128-bit V registers
    void reg_write(int reg, uint64_t value);
    std::array<uint8_t, 16> reg_read_128(int reg) const;
    void reg_write_128(int reg, const std::array<uint8_t, 16>& value);

    // Runs from `begin` until `end`, timeout, instruction limit (0 = unlimited)
    // or stop(). A watchdog thread enforces `timeout` with uc_emu_stop and also
    // stops when the current operation is cancelled (then throws Cancelled).
    // Rethrows hook exceptions and guard failures.
    void start_bounded(uint64_t begin, uint64_t end, std::chrono::milliseconds timeout,
                       size_t instruction_limit);
    void stop();

    // Hook ids are engine-local and stable. [begin, end] inclusive; begin > end
    // means all addresses (Unicorn convention: 1, 0).
    uint64_t add_code_hook(uint64_t begin, uint64_t end, CodeHook callback);
    uint64_t add_memory_fault_hook(FaultHook callback);
    uint64_t add_memory_read_hook(AccessHook callback);
    uint64_t add_memory_write_hook(AccessHook callback);
    // Validates every guest access/instruction and host mem_read/mem_write.
    void guard_memory(GuardCheck check);
    void remove_hook(uint64_t id);

    // Explicit close (also done by the destructor).
    void close();

    uc_struct* handle() const { return handle_; }

    struct Hook;  // implementation detail (public for the C trampolines)

private:
    friend class HookContext;
    Engine(uc_struct* handle, bool arm64);
    uint64_t add_hook(int type, void* callback, std::unique_ptr<Hook> hook, uint64_t begin, uint64_t end);
    void check_memory(uint64_t address, size_t size) const;
    void check(int code, const char* what) const;

    uc_struct* handle_ = nullptr;
    bool is_arm64_ = true;
    std::vector<std::unique_ptr<Hook>> hooks_;
    uint64_t next_hook_id_ = 1;
    GuardCheck guard_;
    uint64_t guard_access_hook_ = 0;
    uint64_t guard_code_hook_ = 0;
    std::exception_ptr guard_failure_;
};

}  // namespace ipa::emu
