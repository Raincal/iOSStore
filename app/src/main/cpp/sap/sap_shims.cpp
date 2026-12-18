#include "sap/sap_shims.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include "core/fmt.h"
#include <unordered_map>

#include "core/bytes.h"
#include "core/error.h"
#include "emu/unicorn_engine.h"
#include "sap/sap_util.h"

namespace ipa::sap {
namespace {

constexpr uint64_t kSlotSize = 16;
constexpr uint64_t kFakeHandle = UINT64_MAX;
constexpr uint64_t kHeapBase = 0x0000'4000'0000'0000;
constexpr uint64_t kHeapSize = 64 << 20;
constexpr uint64_t kMaxTransfer = 64 << 20;
constexpr const char* kCoreFpPath = "/System/Library/PrivateFrameworks/CoreFP.framework/CoreFP";
constexpr uint64_t kOnceDone = 0x4f4e'4345;

constexpr const char* kZeroAliases[] = {
    "_CFBundleGetMainBundle",
    "_CFDataGetBytePtr",
    "_CFDataGetLength",
    "_CFStringGetLength",
    "_CFStringGetMaximumSizeForEncoding",
    "_CFUUIDCreateString",
    "_IORegistryEntryFromPath",
    "_IORegistryEntrySearchCFProperty",
    "_IOServiceMatching",
    "_getenv",
    "_pthread_self",
    "_CFRelease",
    "_IOObjectRelease",
    "_close",
    "_close$UNIX2003",
    "_pthread_mutex_lock",
    "_pthread_mutex_unlock",
    "_pthread_rwlock_init",
    "_pthread_rwlock_init$UNIX2003",
    "_pthread_rwlock_unlock",
    "_pthread_rwlock_unlock$UNIX2003",
    "_pthread_rwlock_wrlock",
    "_pthread_rwlock_wrlock$UNIX2003",
};
constexpr const char* kFakeAliases[] = {
    "_CFDictionaryGetValue",           "_DADiskCopyDescription", "_DADiskCreateFromBSDName",
    "_DASessionCreate",                "_IORegistryEntryCreateCFProperty",
};
constexpr const char* kMinusOneAliases[] = {
    "_fcntl", "_fcntl$UNIX2003", "_lstat$INODE64", "_statfs", "_statfs$INODE64", "_sysctl",
};
constexpr const char* kMaxU32Aliases[] = {"_IOServiceGetMatchingService"};
constexpr const char* kUnchangedAliases[] = {"___chkstk_darwin", "____chkstk_darwin"};

enum class Handler {
    Return,
    Unchanged,
    PthreadOnce,
    DispatchOnce,
    CallbackComplete,
    Malloc,
    MallocGoodSize,
    MallocSize,
    Calloc,
    Realloc,
    Free,
    Arc4random,
    ErrorPointer,
    Abort,
    Gettimeofday,
    Sysctlbyname,
    Sysconf,
    Dlopen,
    Dlsym,
    Mmap,
    Munmap,
    VmAllocate,
    VmDeallocate,
    Basename,
    BootstrapLookUp,
    Unsupported,
};

struct Allocation {
    uint64_t size;
    uint64_t reserved;
};

struct FreeBlock {
    uint64_t address;
    uint64_t size;
};

struct Entry {
    std::string name;
    Handler handler;
    uint64_t value;  // Handler::Return
};

}  // namespace

struct SapShims::State {
    std::unordered_map<std::string, uint64_t> symbols;
    // Function slots are handed out sequentially from kShimBase, so the slot
    // index doubles as the dispatch key (Rust: HashMap<address, Entry>).
    std::vector<Entry> entries;
    std::vector<std::pair<uint64_t, Bytes>> data;
    uint64_t code_cursor = kShimBase;
    uint64_t data_cursor = kShimBase + kShimCodeSize;
    std::optional<std::string> fault;
    std::vector<uint64_t> callback_returns;
    uint64_t heap_cursor = 0;
    std::unordered_map<uint64_t, Allocation> allocations;
    std::vector<FreeBlock> free_blocks;
    std::unordered_map<std::string, uint64_t> core_exports;

    uint64_t function(const std::string& name, Handler handler, uint64_t value = 0) {
        if (auto found = symbols.find(name); found != symbols.end()) return found->second;
        uint64_t end;
        if (__builtin_add_overflow(code_cursor, kSlotSize, &end)) bail("guest service code overflow");
        if (end > kShimBase + kShimCodeSize) bail("guest service code area is full");
        uint64_t address = code_cursor;
        code_cursor = end;
        symbols.emplace(name, address);
        entries.push_back(Entry{name, handler, value});
        return address;
    }

    uint64_t add_data(const std::string& name, BytesView bytes) {
        if (auto found = symbols.find(name); found != symbols.end()) return found->second;
        uint64_t address = (data_cursor + 7) & ~uint64_t(7);
        uint64_t end;
        if (__builtin_add_overflow(address, uint64_t(std::max<size_t>(bytes.size(), 8)), &end))
            bail("guest service data overflow");
        if (end > kShimBase + kShimSize) bail("guest service data area is full");
        data_cursor = end;
        symbols.emplace(name, address);
        data.emplace_back(address, Bytes(bytes.begin(), bytes.end()));
        return address;
    }

    const Entry* entry(uint64_t address) const {
        if (address < kShimBase) return nullptr;
        uint64_t relative = address - kShimBase;
        if (relative % kSlotSize != 0) return nullptr;
        uint64_t index = relative / kSlotSize;
        return index < entries.size() ? &entries[index] : nullptr;
    }

    uint64_t allocate(uint64_t size) {
        if (size > kMaxTransfer) bail("guest allocation exceeds transfer limit");
        uint64_t reserved = (std::max<uint64_t>(size, 1) + 15) & ~uint64_t(15);
        for (size_t index = 0; index < free_blocks.size(); ++index) {
            FreeBlock& block = free_blocks[index];
            if (block.size < reserved) continue;
            uint64_t address = block.address;
            block.address += reserved;
            block.size -= reserved;
            if (block.size == 0) free_blocks.erase(free_blocks.begin() + std::ptrdiff_t(index));
            allocations.insert_or_assign(address, Allocation{size, reserved});
            return address;
        }
        if (reserved > (kHeapSize > heap_cursor ? kHeapSize - heap_cursor : 0)) bail("guest heap exhausted");
        uint64_t address = kHeapBase + heap_cursor;
        heap_cursor += reserved;
        allocations.insert_or_assign(address, Allocation{size, reserved});
        return address;
    }

    uint64_t allocate_aligned(uint64_t size, uint64_t alignment) {
        if (size > kMaxTransfer) bail("guest allocation exceeds transfer limit");
        uint64_t reserved = (std::max<uint64_t>(size, 1) + (alignment - 1)) & ~(alignment - 1);
        uint64_t cursor = (heap_cursor + (alignment - 1)) & ~(alignment - 1);
        if (cursor > kHeapSize || reserved > kHeapSize - cursor) bail("guest heap exhausted");
        uint64_t address = kHeapBase + cursor;
        heap_cursor = cursor + reserved;
        allocations.insert_or_assign(address, Allocation{size, reserved});
        return address;
    }

    void release(const emu::HookContext& context, uint64_t address) {
        auto found = allocations.find(address);
        if (found == allocations.end()) bailf("free unknown pointer {:#x}", address);
        Allocation allocation = found->second;
        detail::write_zeros(context, address, allocation.reserved);
        allocations.erase(found);
        free_blocks.push_back(FreeBlock{address, allocation.reserved});
        std::sort(free_blocks.begin(), free_blocks.end(),
                  [](const FreeBlock& a, const FreeBlock& b) { return a.address < b.address; });
        std::vector<FreeBlock> merged;
        merged.reserve(free_blocks.size());
        for (const FreeBlock& block : free_blocks) {
            if (!merged.empty() && merged.back().address + merged.back().size == block.address) {
                merged.back().size += block.size;
                continue;
            }
            merged.push_back(block);
        }
        while (!merged.empty()) {
            const FreeBlock& last = merged.back();
            if (last.address + last.size != kHeapBase + heap_cursor) break;
            heap_cursor -= last.size;
            merged.pop_back();
        }
        free_blocks = std::move(merged);
    }
};

namespace {

using State = SapShims::State;

uint64_t read_u64(const emu::HookContext& context, uint64_t address) {
    Bytes bytes = context.mem_read(address, 8);
    return le64(bytes.data());
}

void write_u64(const emu::HookContext& context, uint64_t address, uint64_t value) {
    uint8_t bytes[8];
    store_le64(bytes, value);
    context.mem_write(address, BytesView(bytes, 8));
}

std::string read_c_string(const emu::HookContext& context, uint64_t address) {
    constexpr uint64_t kLimit = 4096;
    std::string bytes;
    uint64_t offset = 0;
    while (offset < kLimit) {
        uint64_t position;
        if (__builtin_add_overflow(address, offset, &position)) bail("guest string address overflows");
        // Read up to the end of the current page: a terminated string never
        // touches the following (possibly unmapped) page.
        uint64_t page_left = 4096 - (position & 4095);
        uint64_t count = std::min(page_left, kLimit - offset);
        if (position + count < position) count = UINT64_MAX - position + 1;
        Bytes chunk = context.mem_read(position, size_t(count));
        for (uint8_t byte : chunk) {
            if (byte == 0) {
                if (!detail::valid_utf8(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()))
                    bail("guest string is invalid UTF-8");
                return bytes;
            }
            bytes.push_back(char(byte));
        }
        offset += count;
    }
    bail("guest string exceeds 4096 bytes");
}

void invoke_callback(const emu::HookContext& context, State& state, uint64_t initializer) {
    uint64_t return_address = context.reg_read(emu::REG_X30);
    uint64_t completion = state.symbols.at("callback.complete");
    state.callback_returns.push_back(return_address);
    context.reg_write(emu::REG_X30, completion);
    context.reg_write(emu::REG_PC, initializer);
}

void dispatch(const emu::HookContext& context, State& state, uint64_t address) {
    const Entry* entry = state.entry(address);
    if (!entry) bailf("guest entered unknown service address {:#x}", address);
    const Handler handler = entry->handler;
    const uint64_t value = entry->value;
    const std::string name = entry->name;
    switch (handler) {
        case Handler::Return:
            with_context_lazy([&] { return ipa::fmt("execute {}", name); },
                              [&] { context.reg_write(emu::REG_X0, value); });
            return;
        case Handler::Unchanged:
            return;
        case Handler::PthreadOnce: {
            uint64_t control = context.reg_read(emu::REG_X0);
            uint64_t initializer = context.reg_read(emu::REG_X1);
            uint64_t current = read_u64(context, control);
            if (current == 0 || current == kOnceDone) {
                context.reg_write(emu::REG_X0, 0);
                return;
            }
            write_u64(context, control, kOnceDone);
            invoke_callback(context, state, initializer);
            return;
        }
        case Handler::DispatchOnce: {
            uint64_t predicate = context.reg_read(emu::REG_X0);
            uint64_t block = context.reg_read(emu::REG_X1);
            if (read_u64(context, predicate) == UINT64_MAX) {
                context.reg_write(emu::REG_X0, 0);
                return;
            }
            write_u64(context, predicate, UINT64_MAX);
            uint64_t field;
            if (__builtin_add_overflow(block, uint64_t(16), &field)) bail("dispatch block overflows");
            uint64_t initializer = read_u64(context, field);
            context.reg_write(emu::REG_X0, block);
            invoke_callback(context, state, initializer);
            return;
        }
        case Handler::CallbackComplete: {
            if (state.callback_returns.empty()) bail("guest callback has no return address");
            uint64_t return_address = state.callback_returns.back();
            state.callback_returns.pop_back();
            context.reg_write(emu::REG_X30, return_address);
            context.reg_write(emu::REG_X0, 0);
            return;
        }
        case Handler::Malloc: {
            uint64_t size = context.reg_read(emu::REG_X0);
            context.reg_write(emu::REG_X0, state.allocate(size));
            return;
        }
        case Handler::MallocGoodSize: {
            uint64_t size = std::max<uint64_t>(context.reg_read(emu::REG_X0), 1);
            uint64_t rounded;
            if (__builtin_add_overflow(size, uint64_t(15), &rounded)) bail("malloc good size overflows");
            context.reg_write(emu::REG_X0, rounded & ~uint64_t(15));
            return;
        }
        case Handler::MallocSize: {
            uint64_t pointer = context.reg_read(emu::REG_X0);
            auto found = state.allocations.find(pointer);
            context.reg_write(emu::REG_X0, found == state.allocations.end() ? 0 : found->second.reserved);
            return;
        }
        case Handler::Calloc: {
            uint64_t count = context.reg_read(emu::REG_X0);
            uint64_t item_size = context.reg_read(emu::REG_X1);
            uint64_t size;
            if (__builtin_mul_overflow(count, item_size, &size)) bail("calloc size overflows");
            uint64_t pointer = state.allocate(size);
            if (size != 0) {
                try {
                    detail::write_zeros(context, pointer, size);
                } catch (...) {
                    try {
                        state.release(context, pointer);
                    } catch (...) {
                    }
                    throw;
                }
            }
            context.reg_write(emu::REG_X0, pointer);
            return;
        }
        case Handler::Realloc: {
            uint64_t old = context.reg_read(emu::REG_X0);
            uint64_t size = context.reg_read(emu::REG_X1);
            if (old == 0) {
                context.reg_write(emu::REG_X0, state.allocate(size));
                return;
            }
            auto found = state.allocations.find(old);
            if (found == state.allocations.end()) bailf("reallocate unknown pointer {:#x}", old);
            Allocation previous = found->second;
            if (size <= previous.reserved) {
                found->second.size = size;
                context.reg_write(emu::REG_X0, old);
                return;
            }
            uint64_t pointer = state.allocate(size);
            Bytes bytes = context.mem_read(old, size_t(previous.size));
            try {
                context.mem_write(pointer, bytes);
            } catch (...) {
                try {
                    state.release(context, pointer);
                } catch (...) {
                }
                throw;
            }
            state.release(context, old);
            context.reg_write(emu::REG_X0, pointer);
            return;
        }
        case Handler::Free: {
            uint64_t pointer = context.reg_read(emu::REG_X0);
            if (pointer != 0) state.release(context, pointer);
            context.reg_write(emu::REG_X0, 0);
            return;
        }
        case Handler::Arc4random: {
            uint32_t random = 0;
            with_context("generate guest random value", [&] { arc4random_buf(&random, sizeof(random)); });
            context.reg_write(emu::REG_X0, random);
            return;
        }
        case Handler::ErrorPointer:
            context.reg_write(emu::REG_X0, state.symbols.at("guest.errno"));
            return;
        case Handler::Abort:
            bailf("guest aborted via {}", name);
        case Handler::Gettimeofday: {
            uint64_t time_address = context.reg_read(emu::REG_X0);
            uint64_t zone_address = context.reg_read(emu::REG_X1);
            auto now = std::chrono::system_clock::now().time_since_epoch();
            if (now.count() < 0) bail("guest clock precedes Unix epoch");
            auto micros = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
            if (time_address != 0) {
                uint8_t value[16] = {};
                store_le64(value, uint64_t(micros / 1'000'000));
                store_le32(value + 8, uint32_t(micros % 1'000'000));
                context.mem_write(time_address, BytesView(value, 16));
            }
            if (zone_address != 0) write_u64(context, zone_address, 0);
            context.reg_write(emu::REG_X0, 0);
            return;
        }
        case Handler::Sysctlbyname: {
            uint64_t length_address = context.reg_read(emu::REG_X0 + 2);
            if (length_address != 0) write_u64(context, length_address, 0);
            context.reg_write(emu::REG_X0, 0);
            return;
        }
        case Handler::Sysconf: {
            uint64_t result;
            switch (context.reg_read(emu::REG_X0)) {
                case 29: result = 4096; break;
                case 57:
                case 58: result = 1; break;
                case 200: result = kHeapSize / 4096; break;
                default: result = UINT64_MAX; break;
            }
            context.reg_write(emu::REG_X0, result);
            return;
        }
        case Handler::Dlopen: {
            std::string path = read_c_string(context, context.reg_read(emu::REG_X0));
            context.reg_write(emu::REG_X0, path == kCoreFpPath ? kFakeHandle : 0);
            return;
        }
        case Handler::Dlsym: {
            std::string symbol = read_c_string(context, context.reg_read(emu::REG_X1));
            auto found = state.core_exports.find("_" + symbol);
            context.reg_write(emu::REG_X0, found == state.core_exports.end() ? 0 : found->second);
            return;
        }
        case Handler::Mmap: {
            uint64_t size = context.reg_read(emu::REG_X1);
            uint64_t pointer;
            try {
                pointer = state.allocate_aligned(size, 4096);
            } catch (const Error&) {
                context.reg_write(emu::REG_X0, UINT64_MAX);
                return;
            }
            try {
                detail::write_zeros(context, pointer, size);
            } catch (...) {
                try {
                    state.release(context, pointer);
                } catch (...) {
                }
                throw;
            }
            context.reg_write(emu::REG_X0, pointer);
            return;
        }
        case Handler::Munmap: {
            uint64_t pointer = context.reg_read(emu::REG_X0);
            uint64_t result = 0;
            try {
                state.release(context, pointer);
            } catch (const Error&) {
                result = UINT64_MAX;
            }
            context.reg_write(emu::REG_X0, result);
            return;
        }
        case Handler::VmAllocate: {
            uint64_t field = context.reg_read(emu::REG_X1);
            uint64_t size = context.reg_read(emu::REG_X0 + 2);
            uint64_t pointer;
            try {
                pointer = state.allocate_aligned(size, 4096);
            } catch (const Error&) {
                context.reg_write(emu::REG_X0, 3);
                return;
            }
            detail::write_zeros(context, pointer, size);
            write_u64(context, field, pointer);
            context.reg_write(emu::REG_X0, 0);
            return;
        }
        case Handler::VmDeallocate: {
            uint64_t pointer = context.reg_read(emu::REG_X1);
            uint64_t result = 0;
            try {
                state.release(context, pointer);
            } catch (const Error&) {
                result = 1;
            }
            context.reg_write(emu::REG_X0, result);
            return;
        }
        case Handler::Basename: {
            uint64_t pointer = context.reg_read(emu::REG_X0);
            std::string path = read_c_string(context, pointer);
            size_t end = path.size();
            while (end > 0 && path[end - 1] == '/') --end;
            std::string_view trimmed(path.data(), end);
            size_t index = trimmed.rfind('/');
            context.reg_write(emu::REG_X0, index == std::string_view::npos ? pointer : pointer + index + 1);
            return;
        }
        case Handler::BootstrapLookUp: {
            uint64_t service = context.reg_read(emu::REG_X0 + 2);
            if (service != 0) {
                uint8_t zero[4] = {};
                context.mem_write(service, BytesView(zero, 4));
            }
            context.reg_write(emu::REG_X0, 5);
            return;
        }
        case Handler::Unsupported:
            bailf("guest called unsupported import {}", name);
    }
}

}  // namespace

SapShims::SapShims() : state_(std::make_shared<State>()) {
    State& state = *state_;
    for (const char* name : kZeroAliases) state.function(name, Handler::Return, 0);
    for (const char* name : kFakeAliases) state.function(name, Handler::Return, kFakeHandle);
    for (const char* name : kMinusOneAliases) state.function(name, Handler::Return, UINT64_MAX);
    for (const char* name : kMaxU32Aliases) state.function(name, Handler::Return, UINT32_MAX);
    for (const char* name : kUnchangedAliases) state.function(name, Handler::Unchanged);
    state.function("_pthread_once", Handler::PthreadOnce);
    state.function("_dispatch_once", Handler::DispatchOnce);
    state.function("callback.complete", Handler::CallbackComplete);
    state.function("_malloc", Handler::Malloc);
    state.function("_malloc_good_size", Handler::MallocGoodSize);
    state.function("_malloc_size", Handler::MallocSize);
    state.function("_calloc", Handler::Calloc);
    state.function("_realloc", Handler::Realloc);
    state.function("_reallocf", Handler::Realloc);
    state.function("_free", Handler::Free);
    state.function("_arc4random", Handler::Arc4random);
    state.function("___error", Handler::ErrorPointer);
    state.function("_gettimeofday", Handler::Gettimeofday);
    state.function("_sysctlbyname", Handler::Sysctlbyname);
    state.function("_sysconf", Handler::Sysconf);
    state.function("_dlopen", Handler::Dlopen);
    state.function("_dlsym", Handler::Dlsym);
    state.function("_mmap", Handler::Mmap);
    state.function("_munmap", Handler::Munmap);
    state.function("_vm_allocate", Handler::VmAllocate);
    state.function("_vm_deallocate", Handler::VmDeallocate);
    state.function("_basename", Handler::Basename);
    state.function("_bootstrap_look_up", Handler::BootstrapLookUp);
    for (const char* name : {"_abort", "___stack_chk_fail", "dyld_stub_binder"}) state.function(name, Handler::Abort);
    const uint8_t zeros[8] = {};
    state.add_data("guest.errno", BytesView(zeros, 8));
    const uint8_t guard[8] = {0xa5, 0x71, 0x3c, 0xd9, 0x86, 0x42, 0xef, 0x10};
    state.add_data("___stack_chk_guard", BytesView(guard, 8));
    for (const char* name :
         {"_kCFAllocatorDefault", "_kCFAllocatorNull", "_kDADiskDescriptionVolumeUUIDKey", "_kIOMasterPortDefault"}) {
        state.add_data(name, BytesView(zeros, 8));
    }
}

SapShims::~SapShims() = default;
SapShims::SapShims(SapShims&&) noexcept = default;
SapShims& SapShims::operator=(SapShims&&) noexcept = default;

void SapShims::install(emu::Engine& engine) {
    if (installed_) bail("SAP guest services are already installed");
    with_context("map SAP guest services", [&] { engine.mem_map(kShimBase, kShimSize); });
    Bytes code(kShimCodeSize, 0);
    for (size_t slot = 0; slot < code.size(); slot += kSlotSize) store_le32(code.data() + slot, 0xd65f'03c0);
    with_context("write SAP guest service stubs", [&] { engine.mem_write(kShimBase, code); });
    for (const auto& [address, bytes] : state_->data) {
        with_context_lazy([&] { return ipa::fmt("write SAP guest service data at {:#x}", address); },
                          [&] { engine.mem_write(address, bytes); });
    }
    std::shared_ptr<State> state = state_;
    with_context("register SAP guest service dispatcher", [&] {
        engine.add_code_hook(kShimBase, kShimBase + kShimCodeSize - 1,
                             [state](const emu::HookContext& context, uint64_t address, uint32_t) {
                                 std::string failure;
                                 try {
                                     dispatch(context, *state, address);
                                     return;
                                 } catch (const Error& error) {
                                     failure = error.message();
                                 } catch (const std::exception& error) {
                                     failure = error.what();
                                 } catch (...) {
                                     failure = "unknown guest service failure";
                                 }
                                 if (!state->fault) state->fault = std::move(failure);
                                 try {
                                     context.stop();
                                 } catch (...) {
                                 }
                             });
    });
    installed_ = true;
}

uint64_t SapShims::resolve(const std::string& name) { return state_->function(name, Handler::Unsupported); }

void SapShims::add_zero_aliases(std::span<const char* const> names) {
    for (const char* name : names) state_->function(name, Handler::Return, 0);
}

void SapShims::set_core_exports(const std::vector<std::pair<std::string, uint64_t>>& exports) {
    for (const auto& [name, address] : exports) state_->core_exports.insert_or_assign(name, address);
}

std::optional<std::string> SapShims::take_fault() {
    std::optional<std::string> fault = std::move(state_->fault);
    state_->fault.reset();
    return fault;
}

SapShims::HandlerKind SapShims::handler_kind(uint64_t address) const {
    const Entry* entry = state_->entry(address);
    if (!entry) bail("unknown shim address");
    switch (entry->handler) {
        case Handler::Return: return HandlerKind::Return;
        case Handler::Unchanged: return HandlerKind::Unchanged;
        case Handler::Unsupported: return HandlerKind::Unsupported;
        default: return HandlerKind::Other;
    }
}

uint64_t SapShims::handler_value(uint64_t address) const {
    const Entry* entry = state_->entry(address);
    if (!entry) bail("unknown shim address");
    return entry->value;
}

}  // namespace ipa::sap
