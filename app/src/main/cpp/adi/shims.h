// Guest libc environment and in-memory virtual filesystem for Android CoreADI
// (port of ipatool-rs adi/shims.rs).
//
// libCoreADI.so and libstoreservicescore.so execute inside an x86-64 Unicorn
// instance with no host Android or POSIX descriptors exposed. Every external
// import resolves to a one-byte `ret` stub in SHIM_BASE, intercepted by a code
// hook and serviced here.
//
// File operations under /adi are backed by an in-memory Vfs using Linux x86-64
// (Bionic) flags and `struct stat` layout, flushed atomically with 0600
// permissions to <state_dir>/adi/vfs on disk.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/bytes.h"

namespace ipa::emu {
class Engine;
class HookContext;
}  // namespace ipa::emu

namespace ipa::adi {

inline constexpr uint64_t SHIM_BASE = 0x0000'2000'0000'0000;
inline constexpr uint64_t SHIM_CODE_SIZE = 0x0008'0000;
inline constexpr uint64_t SHIM_SIZE = 0x0010'0000;

inline constexpr uint64_t HEAP_BASE = 0x0000'4000'0000'0000;
inline constexpr uint64_t HEAP_SIZE = 64ull << 20;

inline constexpr std::string_view VFS_ROOT = "/adi";

// Host services the shims depend on. Defaults are the system clock and the OS
// CSPRNG; tests substitute deterministic sources (the Rust reference used
// SystemTime::now() and getrandom directly).
struct ShimEnvironment {
    // UNIX seconds used for VFS timestamps.
    std::function<int64_t()> unix_seconds;
    // gettimeofday(): (seconds, microseconds).
    std::function<std::pair<int64_t, int64_t>()> time_of_day;
    // Fills `size` random bytes (arc4random, device_id generation).
    std::function<void(uint8_t*, size_t)> random;
    // Optional: receives one line per serviced import (differential tests).
    std::function<void(std::string_view)> trace;
    // Optional (tests only): value returned by guest RDTSC instructions. CoreADI
    // reads the time-stamp counter; when unset Unicorn's host-derived TSC is used.
    std::function<uint64_t()> tsc;

    static const ShimEnvironment& system();
};

namespace detail {
// String::from_utf8_lossy (maximal-subpart U+FFFD substitution, like Rust).
std::string utf8_lossy(BytesView bytes);
// std::fs::create_dir_all (new directories 0700); errors carry only the OS reason
// ("<strerror> (os error N)", like Rust's io::Error Display).
void create_dir_all(const std::string& path);
// Path normalization used by the VFS ("/adi//x/../y" -> "/adi/y").
std::string normalize_path(std::string_view raw);
}  // namespace detail

class Vfs {
public:
    struct Node {
        bool is_dir = false;
        uint64_t ino = 0;
        uint32_t mode = 0;
        int64_t mtime = 0;
        Bytes data;  // files only
    };
    struct OpenFile {
        std::string path;
        size_t offset = 0;
        bool readable = false;
        bool writable = false;
        bool append = false;
    };

    static Vfs empty(const ShimEnvironment& env);
    // Loads <dir>/vfs (if present) under /adi.
    static Vfs load_from_disk(const std::string& dir, const ShimEnvironment& env);
    // Persists /adi/* to <dir>/vfs atomically and prunes stale files.
    void flush_to_disk(const std::string& dir) const;

    void insert_dir(std::string_view path, uint32_t mode, int64_t mtime);
    void insert_file(std::string_view path, Bytes data, uint32_t mode, int64_t mtime);

    std::unordered_map<std::string, Node> nodes;
    std::unordered_map<int32_t, OpenFile> fds;
    int32_t next_fd = 3;
    uint64_t next_ino = 1;
    uint32_t umask = 0022;

private:
    void load_tree(const std::string& host_dir, const std::string& guest_prefix, int64_t now);
    uint64_t alloc_ino() { return next_ino++; }
};

class Shims {
public:
    // Registers every serviced import. The caller maps [SHIM_BASE, SHIM_BASE + SHIM_SIZE).
    Shims(emu::Engine& engine, std::unordered_map<std::string, uint64_t> core_adi_exports, Vfs vfs,
          const ShimEnvironment& env);

    // Returns the mutable service state (heap allocator, VFS) to what a freshly
    // constructed instance has; the stub table is kept. Guest memory is reset
    // by the caller.
    void reset(Vfs vfs);

    // Address for import `name` (an "unsupported import" stub if unknown).
    uint64_t resolve(const std::string& name, emu::Engine& engine);
    // Services the stub at `address` (called from the code hook).
    void dispatch(const emu::HookContext& guest, uint64_t address);

    Vfs vfs;

private:
    enum class Kind : uint8_t {
        Malloc, Calloc, Realloc, Free, Memmove, Memset, Memcmp, Strlen, Strcmp, Strncmp, Strncpy,
        ReturnZero, Abort, ErrnoLocation, SystemPropertyGet, Arc4Random, Gettimeofday, Dlopen, Dlsym,
        PthreadOnce, Open, Close, Read, Write, Fstat, Lstat, Ftruncate, Mkdir, Chmod, Umask, Unlink,
        Rename, Unsupported,
    };
    struct Entry {
        Kind kind;
        std::string name;  // import name (first registered name for the slot)
    };
    struct Allocation {
        uint64_t size;
        uint64_t reserved;
    };
    struct FreeBlock {
        uint64_t address;
        uint64_t size;
    };

    void register_all(emu::Engine& engine);
    uint64_t add_function(const std::string& name, Kind kind, emu::Engine& engine);
    uint64_t add_data(const std::string& name, BytesView data, emu::Engine& engine);
    void dispatch_kind(const Entry& entry, const emu::HookContext& guest);
    void set_errno(const emu::HookContext& guest, int32_t err);

    uint64_t allocate(uint64_t size);
    void release(const emu::HookContext& guest, uint64_t address);
    void coalesce();

    void malloc_(const emu::HookContext& guest);
    void calloc_(const emu::HookContext& guest);
    void realloc_(const emu::HookContext& guest);
    void free_(const emu::HookContext& guest);
    void dlsym_(const emu::HookContext& guest);
    void pthread_once_(const emu::HookContext& guest);
    void vfs_open(const emu::HookContext& guest);
    void vfs_close(const emu::HookContext& guest);
    void vfs_read(const emu::HookContext& guest);
    void vfs_write(const emu::HookContext& guest);
    void vfs_ftruncate(const emu::HookContext& guest);
    void vfs_fstat(const emu::HookContext& guest);
    void vfs_lstat(const emu::HookContext& guest);
    void vfs_mkdir(const emu::HookContext& guest);
    void vfs_chmod(const emu::HookContext& guest);
    void vfs_umask(const emu::HookContext& guest);
    void vfs_unlink(const emu::HookContext& guest);
    void vfs_rename(const emu::HookContext& guest);

    const ShimEnvironment& env_;
    std::vector<Entry> slots_;  // index = (address - SHIM_BASE) / SLOT_SIZE
    std::unordered_map<std::string, uint64_t> symbols_;
    uint64_t code_cursor_ = SHIM_BASE;
    uint64_t data_cursor_ = 0;
    std::unordered_map<uint64_t, Allocation> allocations_;
    std::vector<FreeBlock> free_blocks_;
    uint64_t heap_cursor_ = 0;
    uint64_t errno_addr_ = 0;
    uint64_t once_done_trampoline_ = 0;
    std::unordered_map<std::string, uint64_t> core_adi_exports_;
    Bytes scratch_;  // reusable transfer buffer
};

}  // namespace ipa::adi
