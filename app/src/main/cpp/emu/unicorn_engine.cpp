#include "emu/unicorn_engine.h"

#include <unicorn/unicorn.h>

#include <condition_variable>
#include "core/fmt.h"
#include <mutex>
#include <thread>

#include "core/operation.h"

namespace ipa::emu {
namespace {

constexpr uint32_t kProtAll = UC_PROT_ALL;

[[noreturn]] void throw_uc(uc_err code, std::string_view what) {
    const char* message = uc_strerror(code);
    Error error(ipa::fmt("Unicorn error {}: {}", int(code), message ? message : "unknown"));
    if (!what.empty()) error.context(std::string(what));
    throw error;
}

void require_scalar_register(bool arm64, int reg) {
    if (arm64 && reg >= REG_V0 && reg < REG_PC) {
        bail(ipa::fmt("Unicorn register {} is 128-bit; use reg_read_128 or reg_write_128", reg));
    }
}

}  // namespace

std::pair<unsigned, unsigned> api_version() {
    unsigned major = 0, minor = 0;
    uc_version(&major, &minor);
    return {major, minor};
}

struct Engine::Hook {
    uint64_t id = 0;
    uc_hook handle = 0;
    Engine* engine = nullptr;
    CodeHook code;
    FaultHook fault;
    AccessHook access;
    bool running = false;
    std::exception_ptr failure;
};

// --- Trampolines --------------------------------------------------------------

static void code_trampoline(uc_engine* uc, uint64_t address, uint32_t size, void* user_data) {
    auto* hook = static_cast<Engine::Hook*>(user_data);
    if (!hook || hook->failure) return;
    if (hook->running) {
        hook->failure = std::make_exception_ptr(Error("reentrant Unicorn code hook"));
        uc_emu_stop(uc);
        return;
    }
    hook->running = true;
    try {
        hook->code(HookContext(hook->engine), address, size);
    } catch (...) {
        hook->failure = std::current_exception();
        uc_emu_stop(uc);
    }
    hook->running = false;
}

static bool fault_trampoline(uc_engine* uc, uc_mem_type, uint64_t address, int size, int64_t,
                             void* user_data) {
    auto* hook = static_cast<Engine::Hook*>(user_data);
    if (!hook || hook->failure) return false;
    if (hook->running) {
        hook->failure = std::make_exception_ptr(Error("reentrant Unicorn memory fault hook"));
        uc_emu_stop(uc);
        return false;
    }
    hook->running = true;
    bool retry = false;
    try {
        retry = hook->fault(HookContext(hook->engine), address, uint32_t(size < 0 ? 0 : size));
    } catch (...) {
        hook->failure = std::current_exception();
        uc_emu_stop(uc);
        retry = false;
    }
    hook->running = false;
    return retry;
}

static void access_trampoline(uc_engine* uc, uc_mem_type, uint64_t address, int size, int64_t,
                              void* user_data) {
    auto* hook = static_cast<Engine::Hook*>(user_data);
    if (!hook || hook->failure) return;
    if (hook->running) {
        hook->failure = std::make_exception_ptr(Error("reentrant Unicorn memory access hook"));
        uc_emu_stop(uc);
        return;
    }
    hook->running = true;
    try {
        hook->access(HookContext(hook->engine), address, uint32_t(size < 0 ? 0 : size));
    } catch (...) {
        hook->failure = std::current_exception();
        uc_emu_stop(uc);
    }
    hook->running = false;
}

// --- HookContext ----------------------------------------------------------------

void HookContext::stop() const {
    uc_err code = uc_emu_stop(engine_->handle_);
    if (code != UC_ERR_OK) bail(ipa::fmt("failed to stop Unicorn emulator: error {}", int(code)));
}

void HookContext::mem_map(uint64_t address, size_t size) const {
    uc_err code = uc_mem_map(engine_->handle_, address, size, kProtAll);
    if (code != UC_ERR_OK) bail(ipa::fmt("failed to map Unicorn memory: error {}", int(code)));
}

void HookContext::mem_write(uint64_t address, BytesView data) const {
    if (data.empty()) return;
    engine_->check_memory(address, data.size());
    uc_err code = uc_mem_write(engine_->handle_, address, data.data(), data.size());
    if (code != UC_ERR_OK) bail(ipa::fmt("failed to write Unicorn memory: error {}", int(code)));
}

Bytes HookContext::mem_read(uint64_t address, size_t size) const {
    engine_->check_memory(address, size);
    Bytes data(size);
    if (size != 0) {
        uc_err code = uc_mem_read(engine_->handle_, address, data.data(), size);
        if (code != UC_ERR_OK) bail(ipa::fmt("failed to read Unicorn memory: error {}", int(code)));
    }
    return data;
}

uint64_t HookContext::reg_read(int reg) const {
    require_scalar_register(engine_->is_arm64_, reg);
    uint64_t value = 0;
    uc_err code = uc_reg_read(engine_->handle_, reg, &value);
    if (code != UC_ERR_OK)
        bail(ipa::fmt("failed to read Unicorn register {}: error {}", reg, int(code)));
    return value;
}

void HookContext::reg_write(int reg, uint64_t value) const {
    require_scalar_register(engine_->is_arm64_, reg);
    uc_err code = uc_reg_write(engine_->handle_, reg, &value);
    if (code != UC_ERR_OK)
        bail(ipa::fmt("failed to write Unicorn register {}: error {}", reg, int(code)));
}

std::array<uint8_t, 16> HookContext::reg_read_128(int reg) const {
    std::array<uint8_t, 16> value{};
    uc_err code = uc_reg_read(engine_->handle_, reg, value.data());
    if (code != UC_ERR_OK)
        bail(ipa::fmt("failed to read Unicorn register {}: error {}", reg, int(code)));
    return value;
}

void HookContext::reg_write_128(int reg, const std::array<uint8_t, 16>& value) const {
    uc_err code = uc_reg_write(engine_->handle_, reg, value.data());
    if (code != UC_ERR_OK)
        bail(ipa::fmt("failed to write Unicorn register {}: error {}", reg, int(code)));
}

// --- Engine ---------------------------------------------------------------------

Engine::Engine(uc_struct* handle, bool arm64) : handle_(handle), is_arm64_(arm64) {}

std::unique_ptr<Engine> Engine::arm64() {
    uc_engine* handle = nullptr;
    uc_err code = uc_open(UC_ARCH_ARM64, UC_MODE_ARM, &handle);
    if (code != UC_ERR_OK) throw_uc(code, "failed to create ARM64 emulator");
    std::unique_ptr<Engine> engine(new Engine(handle, true));
    code = uc_ctl_set_cpu_model(handle, UC_CPU_ARM64_MAX);
    if (code != UC_ERR_OK) throw_uc(code, "failed to configure ARM64 CPU model");
    return engine;
}

std::unique_ptr<Engine> Engine::x86_64() {
    uc_engine* handle = nullptr;
    uc_err code = uc_open(UC_ARCH_X86, UC_MODE_64, &handle);
    if (code != UC_ERR_OK) throw_uc(code, "failed to create x86-64 emulator");
    return std::unique_ptr<Engine>(new Engine(handle, false));
}

Engine::~Engine() {
    try {
        close();
    } catch (...) {
    }
}

void Engine::close() {
    if (!handle_) return;
    for (auto& hook : hooks_) uc_hook_del(handle_, hook->handle);
    hooks_.clear();
    uc_engine* handle = handle_;
    handle_ = nullptr;
    uc_err code = uc_close(handle);
    if (code != UC_ERR_OK) throw_uc(code, "");
}

void Engine::check(int code, const char* what) const {
    if (code != UC_ERR_OK) throw_uc(uc_err(code), what ? what : "");
}

void Engine::check_memory(uint64_t address, size_t size) const {
    if (size != 0 && guard_) guard_(address, size);
}

void Engine::mem_map(uint64_t address, size_t size) {
    check(uc_mem_map(handle_, address, size, kProtAll), nullptr);
}

void Engine::mem_unmap(uint64_t address, size_t size) {
    check(uc_mem_unmap(handle_, address, size), nullptr);
}

Bytes Engine::mem_read(uint64_t address, size_t size) const {
    Bytes data(size);
    mem_read_into(address, data.data(), size);
    return data;
}

void Engine::mem_read_into(uint64_t address, uint8_t* out, size_t size) const {
    check_memory(address, size);
    if (size != 0) check(uc_mem_read(handle_, address, out, size), nullptr);
}

void Engine::mem_write(uint64_t address, BytesView data) {
    if (data.empty()) return;
    check_memory(address, data.size());
    check(uc_mem_write(handle_, address, data.data(), data.size()), nullptr);
}

uint64_t Engine::reg_read(int reg) const {
    require_scalar_register(is_arm64_, reg);
    uint64_t value = 0;
    check(uc_reg_read(handle_, reg, &value), nullptr);
    return value;
}

void Engine::reg_write(int reg, uint64_t value) {
    require_scalar_register(is_arm64_, reg);
    check(uc_reg_write(handle_, reg, &value), nullptr);
}

std::array<uint8_t, 16> Engine::reg_read_128(int reg) const {
    std::array<uint8_t, 16> value{};
    check(uc_reg_read(handle_, reg, value.data()), nullptr);
    return value;
}

void Engine::reg_write_128(int reg, const std::array<uint8_t, 16>& value) {
    check(uc_reg_write(handle_, reg, value.data()), nullptr);
}

void Engine::stop() { check(uc_emu_stop(handle_), nullptr); }

void Engine::start_bounded(uint64_t begin, uint64_t end, std::chrono::milliseconds timeout,
                           size_t instruction_limit) {
    op::check();
    if (timeout.count() <= 0) bail("Unicorn timeout must be positive");
    if (guard_failure_) std::rethrow_exception(guard_failure_);

    auto operation = op::current();
    const auto started = std::chrono::steady_clock::now();
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    bool timed_out = false;
    uc_engine* handle = handle_;

    // Unicorn's own timer has reported spurious timeouts; use a host monotonic
    // clock and uc_emu_stop like ipatool-rs does.
    std::thread watchdog([&] {
        std::unique_lock<std::mutex> lock(mutex);
        while (!done) {
            auto elapsed = std::chrono::steady_clock::now() - started;
            auto remaining = timeout - std::chrono::duration_cast<std::chrono::milliseconds>(elapsed);
            if (remaining.count() < 0) remaining = std::chrono::milliseconds(0);
            auto wait = remaining;
            if (operation || remaining.count() == 0) {
                wait = std::min(remaining, std::chrono::milliseconds(100));
                if (wait.count() < 1) wait = std::chrono::milliseconds(1);
            }
            condition.wait_for(lock, wait, [&] { return done; });
            if (done) break;
            bool expired = std::chrono::steady_clock::now() - started >= timeout;
            bool cancelled = operation && operation->is_cancelled();
            if (!expired && !cancelled) continue;
            if (expired) timed_out = true;
            // Keep watching until execution acknowledges the stop.
            uc_emu_stop(handle);
        }
    });
    uc_err code = uc_emu_start(handle_, begin, end, 0, instruction_limit);
    {
        std::lock_guard<std::mutex> lock(mutex);
        done = true;
    }
    condition.notify_all();
    watchdog.join();

    op::check();
    for (auto& hook : hooks_) {
        if (hook->failure) {
            auto failure = hook->failure;
            hook->failure = nullptr;
            std::rethrow_exception(failure);
        }
    }
    if (guard_failure_) std::rethrow_exception(guard_failure_);
    if (timed_out) {
        uint64_t pc = 0;
        uc_reg_read(handle_, is_arm64_ ? REG_PC : x86_reg::RIP, &pc);
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        bail(ipa::fmt("Unicorn emulation timed out (requested {}ms, elapsed {}ms, pc={:#x})",
                         timeout.count(), elapsed.count(), pc));
    }
    check(code, nullptr);
}

uint64_t Engine::add_hook(int type, void* callback, std::unique_ptr<Hook> hook, uint64_t begin,
                          uint64_t end) {
    hook->id = next_hook_id_;
    hook->engine = this;
    uc_hook handle = 0;
    check(uc_hook_add(handle_, &handle, type, callback, hook.get(), begin, end), nullptr);
    hook->handle = handle;
    next_hook_id_ += 1;
    uint64_t id = hook->id;
    hooks_.push_back(std::move(hook));
    return id;
}

uint64_t Engine::add_code_hook(uint64_t begin, uint64_t end, CodeHook callback) {
    auto hook = std::make_unique<Hook>();
    hook->code = std::move(callback);
    return add_hook(UC_HOOK_CODE, reinterpret_cast<void*>(&code_trampoline), std::move(hook), begin, end);
}

uint64_t Engine::add_memory_fault_hook(FaultHook callback) {
    auto hook = std::make_unique<Hook>();
    hook->fault = std::move(callback);
    return add_hook(UC_HOOK_MEM_UNMAPPED, reinterpret_cast<void*>(&fault_trampoline), std::move(hook),
                    1, 0);
}

uint64_t Engine::add_memory_read_hook(AccessHook callback) {
    auto hook = std::make_unique<Hook>();
    hook->access = std::move(callback);
    return add_hook(UC_HOOK_MEM_READ, reinterpret_cast<void*>(&access_trampoline), std::move(hook), 1, 0);
}

uint64_t Engine::add_memory_write_hook(AccessHook callback) {
    auto hook = std::make_unique<Hook>();
    hook->access = std::move(callback);
    return add_hook(UC_HOOK_MEM_WRITE, reinterpret_cast<void*>(&access_trampoline), std::move(hook), 1,
                    0);
}

void Engine::guard_memory(GuardCheck check_fn) {
    if (guard_) bail("Unicorn memory validator is already installed");
    auto shared = std::make_shared<GuardCheck>(std::move(check_fn));
    auto make = [this, shared](const HookContext& context, uint64_t address, uint32_t size) {
        if (guard_failure_) {
            context.stop();
            return;
        }
        try {
            (*shared)(address, size);
        } catch (...) {
            guard_failure_ = std::current_exception();
            context.stop();
        }
    };
    auto access = std::make_unique<Hook>();
    access->access = make;
    uint64_t access_id = add_hook(UC_HOOK_MEM_READ | UC_HOOK_MEM_WRITE,
                                  reinterpret_cast<void*>(&access_trampoline), std::move(access), 1, 0);
    uint64_t code_id;
    try {
        code_id = add_code_hook(1, 0, make);
    } catch (...) {
        remove_hook(access_id);
        throw;
    }
    guard_access_hook_ = access_id;
    guard_code_hook_ = code_id;
    guard_ = [shared](uint64_t address, uint64_t size) { (*shared)(address, size); };
}

void Engine::remove_hook(uint64_t id) {
    if (guard_ && (id == guard_access_hook_ || id == guard_code_hook_))
        bail("cannot remove an active Unicorn memory guard hook");
    for (auto it = hooks_.begin(); it != hooks_.end(); ++it) {
        if ((*it)->id == id) {
            check(uc_hook_del(handle_, (*it)->handle), nullptr);
            hooks_.erase(it);
            return;
        }
    }
    bail("Unicorn hook not found");
}

}  // namespace ipa::emu
