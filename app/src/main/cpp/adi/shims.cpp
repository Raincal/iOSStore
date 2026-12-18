// Port of ipatool-rs adi/shims.rs.
#include "adi/shims.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/random.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include "core/fmt.h"
#include <mutex>
#include <set>

#include "core/error.h"
#include "emu/unicorn_engine.h"

namespace ipa::adi {
namespace {

namespace reg = emu::x86_reg;

constexpr uint64_t SLOT_SIZE = 16;
constexpr uint8_t RET = 0xC3;

constexpr uint64_t PAGE_SIZE = 0x1000;
constexpr uint64_t MAX_TRANSFER = 64ull << 20;

constexpr uint64_t CORE_ADI_HANDLE = 0xDEAD'BEEF'0000'0001;

// Linux / Android Bionic x86-64 errno constants.
constexpr int32_t G_ENOENT = 2;
constexpr int32_t G_EBADF = 9;
constexpr int32_t G_EEXIST = 17;
constexpr int32_t G_EISDIR = 21;
constexpr int32_t G_EINVAL = 22;
constexpr int32_t G_EMFILE = 24;
constexpr size_t kMaxOpenFds = 1024;

// Linux / Android Bionic x86-64 open(2) flags and stat(2) mode bits.
constexpr int32_t G_O_ACCMODE = 03;
constexpr int32_t G_O_RDONLY = 00;
constexpr int32_t G_O_WRONLY = 01;
constexpr int32_t G_O_RDWR = 02;
constexpr int32_t G_O_CREAT = 0100;
constexpr int32_t G_O_EXCL = 0200;
constexpr int32_t G_O_TRUNC = 01000;
constexpr int32_t G_O_APPEND = 02000;

constexpr uint32_t G_S_IFDIR = 0040000;
constexpr uint32_t G_S_IFREG = 0100000;

constexpr uint64_t RESULT_ERROR = UINT64_MAX;

constexpr int ARG_REGISTERS[6] = {reg::RDI, reg::RSI, reg::RDX, reg::RCX, reg::R8, reg::R9};

// --- system environment ---------------------------------------------------

int64_t system_unix_seconds() {
    timespec ts{};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0 || ts.tv_sec < 0) return 0;
    return int64_t(ts.tv_sec);
}

std::pair<int64_t, int64_t> system_time_of_day() {
    timespec ts{};
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0 || ts.tv_sec < 0) bail("system clock before UNIX epoch");
    return {int64_t(ts.tv_sec), int64_t(ts.tv_nsec / 1000)};
}

// OS CSPRNG (getrandom crate equivalent).
void system_random(uint8_t* out, size_t size) {
#if defined(__APPLE__) || defined(__ANDROID__) || defined(__FreeBSD__) || defined(__OpenBSD__)
    ::arc4random_buf(out, size);
#else
    size_t done = 0;
    while (done < size) {
        const ssize_t n = ::getrandom(out + done, size - done, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            throw Error::io("getrandom", errno);
        }
        done += size_t(n);
    }
#endif
}

// --- guest access helpers ---------------------------------------------------

uint64_t argument(const emu::HookContext& guest, size_t index) {
    if (index < 6) return guest.reg_read(ARG_REGISTERS[index]);
    const uint64_t stack = guest.reg_read(reg::RSP);
    const uint64_t slot = stack + 8 + uint64_t(index - 6) * 8;
    return le64(guest.mem_read(slot, 8).data());
}

void set_result(const emu::HookContext& guest, uint64_t value) { guest.reg_write(reg::RAX, value); }

uint32_t read_u32_hook(const emu::HookContext& guest, uint64_t address) {
    return le32(guest.mem_read(address, 4).data());
}
void write_u32_hook(const emu::HookContext& guest, uint64_t address, uint32_t value) {
    uint8_t buf[4];
    store_le32(buf, value);
    guest.mem_write(address, BytesView(buf, 4));
}
uint64_t read_u64_hook(const emu::HookContext& guest, uint64_t address) {
    return le64(guest.mem_read(address, 8).data());
}
void write_u64_hook(const emu::HookContext& guest, uint64_t address, uint64_t value) {
    uint8_t buf[8];
    store_le64(buf, value);
    guest.mem_write(address, BytesView(buf, 8));
}

std::string read_c_string(const emu::HookContext& guest, uint64_t address) {
    constexpr size_t MAX = 4096;
    Bytes out;
    uint64_t cursor = address;
    while (out.size() < MAX) {
        const uint64_t chunk = std::min<uint64_t>(PAGE_SIZE - cursor % PAGE_SIZE, MAX - out.size());
        Bytes data = guest.mem_read(cursor, size_t(chunk));
        auto end = std::find(data.begin(), data.end(), uint8_t(0));
        if (end != data.end()) {
            out.insert(out.end(), data.begin(), end);
            return detail::utf8_lossy(out);
        }
        out.insert(out.end(), data.begin(), data.end());
        cursor += chunk;
    }
    bailf("ADI guest string at {:#x} exceeds {} bytes", address, MAX);
}

Bytes read_bounded_c_bytes(const emu::HookContext& guest, uint64_t address, size_t max) {
    Bytes out;
    out.reserve(std::min<size_t>(max, 256));
    uint64_t cursor = address;
    while (out.size() < max) {
        const uint64_t chunk = std::min<uint64_t>(PAGE_SIZE - cursor % PAGE_SIZE, max - out.size());
        Bytes data = guest.mem_read(cursor, size_t(chunk));
        auto end = std::find(data.begin(), data.end(), uint8_t(0));
        if (end != data.end()) {
            out.insert(out.end(), data.begin(), end);
            break;
        }
        out.insert(out.end(), data.begin(), data.end());
        cursor += chunk;
    }
    return out;
}

size_t checked_size(uint64_t size) {
    if (size > MAX_TRANSFER) bailf("ADI guest transfer of {} bytes exceeds limit", size);
    return size_t(size);
}

uint64_t reserved_for(uint64_t size) { return (std::max<uint64_t>(size, 1) + 15) / 16 * 16; }

uint64_t diff_result(int32_t diff) { return uint64_t(int64_t(diff)); }

// Writes the 144-byte Linux / Android Bionic x86-64 `struct stat`.
void write_linux_stat(const emu::HookContext& guest, uint64_t stat_ptr, const Vfs::Node& node) {
    uint64_t nlink;
    int64_t size;
    if (node.is_dir) {
        nlink = 2;
        size = 4096;
    } else {
        nlink = 1;
        size = int64_t(node.data.size());
    }
    const int64_t blocks = (size + 511) / 512;
    uint8_t buf[144] = {};
    store_le64(buf + 0, 1);                       // st_dev
    store_le64(buf + 8, node.ino);                // st_ino
    store_le64(buf + 16, nlink);                  // st_nlink
    store_le32(buf + 24, node.mode);              // st_mode
    store_le64(buf + 48, uint64_t(size));         // st_size
    store_le64(buf + 56, 4096);                   // st_blksize
    store_le64(buf + 64, uint64_t(blocks));       // st_blocks
    store_le64(buf + 72, uint64_t(node.mtime));   // st_atime
    store_le64(buf + 88, uint64_t(node.mtime));   // st_mtime
    store_le64(buf + 104, uint64_t(node.mtime));  // st_ctime
    guest.mem_write(stat_ptr, BytesView(buf, sizeof buf));
}

// --- host file helpers --------------------------------------------------------

std::string join(const std::string& base, std::string_view name) {
    if (base.empty()) return std::string(name);
    if (base.back() == '/') return base + std::string(name);
    return base + "/" + std::string(name);
}

std::string parent_of(const std::string& path) {
    auto pos = path.find_last_of('/');
    if (pos == std::string::npos) return "";
    if (pos == 0) return "/";
    return path.substr(0, pos);
}

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

bool is_dir_follow(const std::string& path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

// Directory entry names in readdir order (std::fs::read_dir), without . and ..
// Returns 0, or the errno of opendir (open_failed = true) / readdir.
int read_dir_names(const std::string& path, std::vector<std::string>& names, bool& open_failed) {
    open_failed = false;
    DIR* dir = ::opendir(path.c_str());
    if (!dir) {
        open_failed = true;
        return errno;
    }
    int err = 0;
    while (true) {
        errno = 0;
        dirent* entry = ::readdir(dir);
        if (!entry) {
            err = errno;
            break;
        }
        std::string_view name(entry->d_name);
        if (name == "." || name == "..") continue;
        names.emplace_back(name);
    }
    ::closedir(dir);
    return err;
}

Bytes read_whole_file(const std::string& path) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) throw Error::io(ipa::fmt("read {}", path), errno);
    Bytes out;
    uint8_t buffer[16384];
    while (true) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            throw Error::io(ipa::fmt("read {}", path), err);
        }
        if (n == 0) break;
        out.insert(out.end(), buffer, buffer + n);
    }
    ::close(fd);
    return out;
}

void prune_stale_files(const std::string& dir, const std::set<std::string>& expected) {
    std::vector<std::string> names;
    bool open_failed = false;
    if (read_dir_names(dir, names, open_failed) != 0 && open_failed) return;
    for (const auto& name : names) {
        const std::string path = join(dir, name);
        if (is_dir_follow(path)) {
            prune_stale_files(path, expected);
        } else if (!expected.count(path)) {
            if (ends_with(detail::utf8_lossy(view(name)), ".partial")) continue;
            ::unlink(path.c_str());
        }
    }
}

std::atomic<uint64_t> g_partial_seq{0};
// Serializes VFS flushes within the process so two machines flushing the same
// state directory cannot interleave their installs and prunes.
std::mutex g_flush_mutex;

}  // namespace

// --- environment ----------------------------------------------------------------

const ShimEnvironment& ShimEnvironment::system() {
    static const ShimEnvironment env{system_unix_seconds, system_time_of_day, system_random, {}, {}};
    return env;
}

// --- detail -----------------------------------------------------------------------

namespace detail {

Error os_error(int err) {
    const char* reason = std::strerror(err);
    Error error(ErrorKind::Io, ipa::fmt("{} (os error {})", reason ? reason : "unknown error", err));
    error.set_os_error(err);
    return error;
}

void create_dir_all(const std::string& path) {
    if (path.empty() || is_dir_follow(path)) return;
    const std::string parent = parent_of(path);
    if (!parent.empty() && parent != path) create_dir_all(parent);
    if (::mkdir(path.c_str(), 0700) != 0) {
        const int err = errno;
        if (err == EEXIST && is_dir_follow(path)) return;
        throw os_error(err);
    }
}

std::string utf8_lossy(BytesView src) {
    static constexpr char REPLACEMENT[] = "\xEF\xBF\xBD";
    std::string out;
    out.reserve(src.size());
    const size_t len = src.size();
    size_t start = 0;
    while (start < len) {
        size_t i = start;
        size_t valid_up_to = start;
        auto safe_get = [&](size_t idx) -> uint8_t { return idx < len ? src[idx] : 0; };
        while (i < len) {
            const uint8_t byte = src[i];
            i += 1;
            if (byte >= 128) {
                size_t width = 0;
                if (byte >= 0xC2 && byte <= 0xDF) width = 2;
                else if (byte >= 0xE0 && byte <= 0xEF) width = 3;
                else if (byte >= 0xF0 && byte <= 0xF4) width = 4;
                bool bad = false;
                if (width == 2) {
                    if ((safe_get(i) & 0xC0) != 0x80) bad = true;
                    else i += 1;
                } else if (width == 3) {
                    const uint8_t next = safe_get(i);
                    const bool ok = (byte == 0xE0 && next >= 0xA0 && next <= 0xBF) ||
                                    (byte >= 0xE1 && byte <= 0xEC && next >= 0x80 && next <= 0xBF) ||
                                    (byte == 0xED && next >= 0x80 && next <= 0x9F) ||
                                    (byte >= 0xEE && byte <= 0xEF && next >= 0x80 && next <= 0xBF);
                    if (!ok) {
                        bad = true;
                    } else {
                        i += 1;
                        if ((safe_get(i) & 0xC0) != 0x80) bad = true;
                        else i += 1;
                    }
                } else if (width == 4) {
                    const uint8_t next = safe_get(i);
                    const bool ok = (byte == 0xF0 && next >= 0x90 && next <= 0xBF) ||
                                    (byte >= 0xF1 && byte <= 0xF3 && next >= 0x80 && next <= 0xBF) ||
                                    (byte == 0xF4 && next >= 0x80 && next <= 0x8F);
                    if (!ok) {
                        bad = true;
                    } else {
                        i += 1;
                        if ((safe_get(i) & 0xC0) != 0x80) {
                            bad = true;
                        } else {
                            i += 1;
                            if ((safe_get(i) & 0xC0) != 0x80) bad = true;
                            else i += 1;
                        }
                    }
                } else {
                    bad = true;
                }
                if (bad) break;
            }
            valid_up_to = i;
        }
        out.append(reinterpret_cast<const char*>(src.data() + start), valid_up_to - start);
        if (i > valid_up_to) out.append(REPLACEMENT, 3);
        start = i;
    }
    return out;
}

std::string normalize_path(std::string_view raw) {
    std::vector<std::string_view> parts;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t next = raw.find('/', pos);
        if (next == std::string_view::npos) next = raw.size();
        std::string_view seg = raw.substr(pos, next - pos);
        if (seg == "..") {
            if (!parts.empty()) parts.pop_back();
        } else if (!seg.empty() && seg != ".") {
            parts.push_back(seg);
        }
        pos = next + 1;
    }
    if (parts.empty()) return "/";
    std::string out;
    for (auto part : parts) {
        out += '/';
        out += part;
    }
    return out;
}

}  // namespace detail

// --- Vfs ----------------------------------------------------------------------------

Vfs Vfs::empty(const ShimEnvironment& env) {
    const int64_t now = env.unix_seconds();
    Vfs vfs;
    vfs.insert_dir("/", 0755, now);
    vfs.insert_dir(VFS_ROOT, 0700, now);
    return vfs;
}

Vfs Vfs::load_from_disk(const std::string& dir, const ShimEnvironment& env) {
    const int64_t now = env.unix_seconds();
    Vfs vfs = empty(env);
    const std::string disk_vfs = join(dir, "vfs");
    struct stat st{};
    if (::stat(disk_vfs.c_str(), &st) == 0) vfs.load_tree(disk_vfs, std::string(VFS_ROOT), now);
    return vfs;
}

void Vfs::load_tree(const std::string& host_dir, const std::string& guest_prefix, int64_t now) {
    std::vector<std::string> names;
    bool open_failed = false;
    if (const int err = read_dir_names(host_dir, names, open_failed); err != 0) {
        if (open_failed) throw Error::io(ipa::fmt("read ADI state {}", host_dir), err);
        throw Error::io("read ADI state entry", err);
    }
    for (const auto& raw_name : names) {
        const std::string name = detail::utf8_lossy(view(raw_name));
        if (ends_with(name, ".partial")) continue;
        const std::string host_path = join(host_dir, raw_name);
        const std::string guest_path = guest_prefix + "/" + name;
        struct stat st{};
        if (::lstat(host_path.c_str(), &st) != 0) throw Error::io(ipa::fmt("stat {}", host_path), errno);
        if (S_ISDIR(st.st_mode)) {
            insert_dir(guest_path, 0700, now);
            load_tree(host_path, guest_path, now);
        } else if (S_ISREG(st.st_mode)) {
            insert_file(guest_path, read_whole_file(host_path), 0600, now);
        }
    }
}

void Vfs::flush_to_disk(const std::string& dir) const {
    std::lock_guard<std::mutex> lock(g_flush_mutex);
    const std::string disk_vfs = join(dir, "vfs");
    with_context("create ADI state directory", [&] { detail::create_dir_all(disk_vfs); });
    ::chmod(disk_vfs.c_str(), 0700);

    std::set<std::string> expected_files;
    std::vector<const std::string*> paths;
    paths.reserve(nodes.size());
    for (const auto& [path, node] : nodes) paths.push_back(&path);
    std::sort(paths.begin(), paths.end(), [](const std::string* a, const std::string* b) { return *a < *b; });

    for (const std::string* guest_path : paths) {
        constexpr std::string_view prefix = "/adi/";
        if (guest_path->compare(0, prefix.size(), prefix) != 0) continue;
        const std::string rel = guest_path->substr(prefix.size());
        if (rel.empty()) continue;
        bool bad = false;
        size_t pos = 0;
        while (pos <= rel.size()) {
            size_t next = rel.find('/', pos);
            if (next == std::string::npos) next = rel.size();
            std::string_view seg(rel.data() + pos, next - pos);
            if (seg.empty() || seg == "." || seg == "..") {
                bad = true;
                break;
            }
            pos = next + 1;
        }
        if (bad) continue;

        const std::string host_path = join(disk_vfs, rel);
        const Node& node = nodes.at(*guest_path);
        if (node.is_dir) {
            with_context_lazy([&] { return ipa::fmt("create {}", host_path); },
                              [&] { detail::create_dir_all(host_path); });
            continue;
        }
        const std::string parent = parent_of(host_path);
        if (!parent.empty())
            with_context_lazy([&] { return ipa::fmt("create {}", parent); }, [&] { detail::create_dir_all(parent); });

        const uint64_t seq = g_partial_seq.fetch_add(1, std::memory_order_relaxed);
        const std::string temp = ipa::fmt("{}.{}.{}.partial", host_path, ::getpid(), seq);
        ::unlink(temp.c_str());
        int write_error = 0;
        const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            write_error = errno;
        } else {
            size_t written = 0;
            while (written < node.data.size()) {
                const ssize_t n = ::write(fd, node.data.data() + written, node.data.size() - written);
                if (n < 0) {
                    if (errno == EINTR) continue;
                    write_error = errno;
                    break;
                }
                written += size_t(n);
            }
            if (write_error == 0 && ::fsync(fd) != 0) write_error = errno;
            ::close(fd);
        }
        if (write_error != 0) {
            ::unlink(temp.c_str());
            throw Error::io(ipa::fmt("write {}", temp), write_error);
        }
        if (::rename(temp.c_str(), host_path.c_str()) != 0) {
            const int err = errno;
            ::unlink(temp.c_str());
            throw Error::io(ipa::fmt("install {}", host_path), err);
        }
        expected_files.insert(host_path);
    }

    prune_stale_files(disk_vfs, expected_files);
}

void Vfs::insert_dir(std::string_view path, uint32_t mode, int64_t mtime) {
    const uint64_t ino = alloc_ino();
    Node node;
    node.is_dir = true;
    node.ino = ino;
    node.mode = G_S_IFDIR | (mode & 07777);
    node.mtime = mtime;
    nodes.insert_or_assign(detail::normalize_path(path), std::move(node));
}

void Vfs::insert_file(std::string_view path, Bytes data, uint32_t mode, int64_t mtime) {
    const uint64_t ino = alloc_ino();
    Node node;
    node.is_dir = false;
    node.ino = ino;
    node.data = std::move(data);
    node.mode = G_S_IFREG | (mode & 07777);
    node.mtime = mtime;
    nodes.insert_or_assign(detail::normalize_path(path), std::move(node));
}

// --- Shims ------------------------------------------------------------------------------

Shims::Shims(emu::Engine& engine, std::unordered_map<std::string, uint64_t> core_adi_exports, Vfs vfs_in,
             const ShimEnvironment& env)
    : vfs(std::move(vfs_in)), env_(env), core_adi_exports_(std::move(core_adi_exports)) {
    // `xor eax, eax; ret` — returned through by pthread_once initializers so
    // pthread_once yields 0 in rax.
    once_done_trampoline_ = SHIM_BASE + SHIM_CODE_SIZE;
    const uint8_t trampoline[] = {0x31, 0xC0, RET};
    engine.mem_write(once_done_trampoline_, BytesView(trampoline, sizeof trampoline));

    code_cursor_ = SHIM_BASE;
    data_cursor_ = SHIM_BASE + SHIM_CODE_SIZE + 16;
    const uint8_t zero8[8] = {};
    errno_addr_ = add_data("__guest_errno", BytesView(zero8, 8), engine);
    register_all(engine);
}

void Shims::reset(Vfs vfs_in) {
    vfs = std::move(vfs_in);
    allocations_.clear();
    free_blocks_.clear();
    heap_cursor_ = 0;
    scratch_.clear();
    scratch_.shrink_to_fit();
}

void Shims::register_all(emu::Engine& engine) {
    struct Service {
        std::initializer_list<const char*> names;
        Kind kind;
    };
    const Service services[] = {
        {{"malloc", "_Znwm"}, Kind::Malloc},
        {{"calloc"}, Kind::Calloc},
        {{"realloc"}, Kind::Realloc},
        {{"free", "_ZdlPv"}, Kind::Free},
        {{"memcpy", "memmove"}, Kind::Memmove},
        {{"memset"}, Kind::Memset},
        {{"memcmp"}, Kind::Memcmp},
        {{"strlen"}, Kind::Strlen},
        {{"strcmp"}, Kind::Strcmp},
        {{"strncmp"}, Kind::Strncmp},
        {{"strncpy"}, Kind::Strncpy},
        {{"__cxa_atexit", "__cxa_finalize", "dlclose", "pthread_rwlock_init", "pthread_rwlock_destroy",
          "pthread_rwlock_rdlock", "pthread_rwlock_wrlock", "pthread_rwlock_unlock", "pthread_mutex_init",
          "pthread_mutex_destroy", "pthread_mutex_lock", "pthread_mutex_unlock"},
         Kind::ReturnZero},
        {{"abort", "__stack_chk_fail"}, Kind::Abort},
        {{"__errno", "__errno_location"}, Kind::ErrnoLocation},
        {{"__system_property_get"}, Kind::SystemPropertyGet},
        {{"arc4random"}, Kind::Arc4Random},
        {{"gettimeofday"}, Kind::Gettimeofday},
        {{"dlopen"}, Kind::Dlopen},
        {{"dlsym"}, Kind::Dlsym},
        {{"pthread_once"}, Kind::PthreadOnce},
        {{"open", "open64"}, Kind::Open},
        {{"close"}, Kind::Close},
        {{"read"}, Kind::Read},
        {{"write"}, Kind::Write},
        {{"fstat", "fstat64"}, Kind::Fstat},
        {{"lstat", "lstat64", "stat", "stat64"}, Kind::Lstat},
        {{"ftruncate", "ftruncate64"}, Kind::Ftruncate},
        {{"mkdir"}, Kind::Mkdir},
        {{"chmod"}, Kind::Chmod},
        {{"umask"}, Kind::Umask},
        {{"unlink", "remove"}, Kind::Unlink},
        {{"rename"}, Kind::Rename},
    };
    for (const auto& service : services)
        for (const char* name : service.names) add_function(name, service.kind, engine);
}

uint64_t Shims::resolve(const std::string& name, emu::Engine& engine) {
    if (auto it = symbols_.find(name); it != symbols_.end()) return it->second;
    return add_function(name, Kind::Unsupported, engine);
}

uint64_t Shims::add_function(const std::string& name, Kind kind, emu::Engine& engine) {
    if (auto it = symbols_.find(name); it != symbols_.end()) return it->second;
    if (code_cursor_ + SLOT_SIZE > SHIM_BASE + SHIM_CODE_SIZE) bail("ADI guest stub area is full");
    const uint64_t addr = code_cursor_;
    code_cursor_ += SLOT_SIZE;
    const uint8_t ret = RET;
    engine.mem_write(addr, BytesView(&ret, 1));
    slots_.push_back({kind, name});
    symbols_.emplace(name, addr);
    return addr;
}

uint64_t Shims::add_data(const std::string& name, BytesView data, emu::Engine& engine) {
    if (auto it = symbols_.find(name); it != symbols_.end()) return it->second;
    data_cursor_ = (data_cursor_ + 7) / 8 * 8;
    if (data_cursor_ + data.size() > SHIM_BASE + SHIM_SIZE) bail("ADI guest data area is full");
    const uint64_t addr = data_cursor_;
    data_cursor_ += std::max<uint64_t>(data.size(), 8);
    engine.mem_write(addr, data);
    symbols_.emplace(name, addr);
    return addr;
}

void Shims::set_errno(const emu::HookContext& guest, int32_t err) {
    write_u32_hook(guest, errno_addr_, uint32_t(err));
}

void Shims::dispatch(const emu::HookContext& guest, uint64_t address) {
    const uint64_t offset = address - SHIM_BASE;
    if (address < SHIM_BASE || offset % SLOT_SIZE != 0 || offset / SLOT_SIZE >= slots_.size())
        bailf("ADI guest entered unknown stub {:#x}", address);
    const Entry& entry = slots_[size_t(offset / SLOT_SIZE)];
    if (!env_.trace) {
        dispatch_kind(entry, guest);
        return;
    }
    const uint64_t a0 = guest.reg_read(reg::RDI), a1 = guest.reg_read(reg::RSI);
    const uint64_t a2 = guest.reg_read(reg::RDX), a3 = guest.reg_read(reg::RCX);
    const uint64_t rsp = guest.reg_read(reg::RSP);
    try {
        dispatch_kind(entry, guest);
    } catch (const Error& error) {
        env_.trace(ipa::fmt("{:#x} {:#x} {:#x} {:#x} {:#x} {:#x} !! {}", address, a0, a1, a2, a3, rsp,
                               error.full()));
        throw;
    }
    env_.trace(ipa::fmt("{:#x} {:#x} {:#x} {:#x} {:#x} {:#x} -> {:#x} {:#x}", address, a0, a1, a2, a3, rsp,
                           guest.reg_read(reg::RAX), guest.reg_read(reg::RSP)));
}

void Shims::dispatch_kind(const Entry& entry, const emu::HookContext& guest) {
    switch (entry.kind) {
    case Kind::Malloc: return malloc_(guest);
    case Kind::Calloc: return calloc_(guest);
    case Kind::Realloc: return realloc_(guest);
    case Kind::Free: return free_(guest);
    case Kind::Memmove: {
        const uint64_t dst = argument(guest, 0);
        const uint64_t src = argument(guest, 1);
        const size_t len = checked_size(argument(guest, 2));
        Bytes data = guest.mem_read(src, len);
        guest.mem_write(dst, data);
        return set_result(guest, dst);
    }
    case Kind::Memset: {
        const uint64_t dst = argument(guest, 0);
        const uint8_t val = uint8_t(argument(guest, 1));
        const size_t len = checked_size(argument(guest, 2));
        if (scratch_.size() < len) scratch_.resize(len);
        std::fill_n(scratch_.begin(), len, val);
        guest.mem_write(dst, BytesView(scratch_.data(), len));
        return set_result(guest, dst);
    }
    case Kind::Memcmp: {
        const uint64_t a = argument(guest, 0);
        const uint64_t b = argument(guest, 1);
        const size_t len = checked_size(argument(guest, 2));
        Bytes left = guest.mem_read(a, len);
        Bytes right = guest.mem_read(b, len);
        int32_t diff = 0;
        for (size_t i = 0; i < len; ++i) {
            if (left[i] != right[i]) {
                diff = int32_t(left[i]) - int32_t(right[i]);
                break;
            }
        }
        return set_result(guest, diff_result(diff));
    }
    case Kind::Strlen: {
        const std::string s = read_c_string(guest, argument(guest, 0));
        return set_result(guest, s.size());
    }
    case Kind::Strcmp: {
        const std::string left = read_c_string(guest, argument(guest, 0));
        const std::string right = read_c_string(guest, argument(guest, 1));
        const size_t n = std::min(left.size(), right.size()) + 1;
        int32_t diff = 0;
        for (size_t i = 0; i < n; ++i) {
            const uint8_t x = i < left.size() ? uint8_t(left[i]) : 0;
            const uint8_t y = i < right.size() ? uint8_t(right[i]) : 0;
            if (x != y) {
                diff = int32_t(x) - int32_t(y);
                break;
            }
        }
        return set_result(guest, diff_result(diff));
    }
    case Kind::Strncmp: {
        const uint64_t a = argument(guest, 0);
        const uint64_t b = argument(guest, 1);
        const size_t limit = checked_size(argument(guest, 2));
        if (limit == 0) return set_result(guest, 0);
        Bytes left = read_bounded_c_bytes(guest, a, limit);
        Bytes right = read_bounded_c_bytes(guest, b, limit);
        for (size_t idx = 0; idx < limit; ++idx) {
            const uint8_t x = idx < left.size() ? left[idx] : 0;
            const uint8_t y = idx < right.size() ? right[idx] : 0;
            if (x != y || x == 0) return set_result(guest, diff_result(int32_t(x) - int32_t(y)));
        }
        return set_result(guest, 0);
    }
    case Kind::Strncpy: {
        const uint64_t dst = argument(guest, 0);
        const uint64_t src = argument(guest, 1);
        const size_t n = checked_size(argument(guest, 2));
        if (n != 0) {
            Bytes out(n, 0);
            Bytes src_bytes = read_bounded_c_bytes(guest, src, n);
            std::copy(src_bytes.begin(), src_bytes.end(), out.begin());
            guest.mem_write(dst, out);
        }
        return set_result(guest, dst);
    }
    case Kind::ReturnZero: return set_result(guest, 0);
    case Kind::Abort: bail("ADI guest called abort");
    case Kind::ErrnoLocation: return set_result(guest, errno_addr_);
    case Kind::SystemPropertyGet: {
        (void)read_c_string(guest, argument(guest, 0));
        const uint64_t value_ptr = argument(guest, 1);
        if (value_ptr != 0) {
            static constexpr uint8_t zero_value[] = {'0', 0};
            guest.mem_write(value_ptr, BytesView(zero_value, 2));
        }
        return set_result(guest, 1);
    }
    case Kind::Arc4Random: {
        uint8_t bytes[4];
        with_context("read system randomness", [&] { env_.random(bytes, 4); });
        return set_result(guest, le32(bytes));
    }
    case Kind::Gettimeofday: {
        const uint64_t tv_ptr = argument(guest, 0);
        const uint64_t tz_ptr = argument(guest, 1);
        const auto [secs, micros] = env_.time_of_day();
        if (tv_ptr != 0) {
            uint8_t tv[16];
            store_le64(tv, uint64_t(secs));
            store_le64(tv + 8, uint64_t(micros));
            guest.mem_write(tv_ptr, BytesView(tv, 16));
        }
        if (tz_ptr != 0) {
            const uint8_t tz[8] = {};
            guest.mem_write(tz_ptr, BytesView(tz, 8));
        }
        return set_result(guest, 0);
    }
    case Kind::Dlopen: {
        const uint64_t path_ptr = argument(guest, 0);
        if (path_ptr == 0) return set_result(guest, 0);
        const std::string path = read_c_string(guest, path_ptr);
        const bool core = path == "libCoreADI.so" || ends_with(path, "/libCoreADI.so");
        return set_result(guest, core ? CORE_ADI_HANDLE : 0);
    }
    case Kind::Dlsym: return dlsym_(guest);
    case Kind::PthreadOnce: return pthread_once_(guest);
    case Kind::Open: return vfs_open(guest);
    case Kind::Close: return vfs_close(guest);
    case Kind::Read: return vfs_read(guest);
    case Kind::Write: return vfs_write(guest);
    case Kind::Fstat: return vfs_fstat(guest);
    case Kind::Lstat: return vfs_lstat(guest);
    case Kind::Ftruncate: return vfs_ftruncate(guest);
    case Kind::Mkdir: return vfs_mkdir(guest);
    case Kind::Chmod: return vfs_chmod(guest);
    case Kind::Umask: return vfs_umask(guest);
    case Kind::Unlink: return vfs_unlink(guest);
    case Kind::Rename: return vfs_rename(guest);
    case Kind::Unsupported: bailf("ADI guest called unsupported import {}", entry.name);
    }
    bail("ADI guest entered unknown stub kind");
}

// --- heap -----------------------------------------------------------------------------------

uint64_t Shims::allocate(uint64_t size) {
    if (size > MAX_TRANSFER) bailf("ADI guest allocation size {} exceeds limit", size);
    const uint64_t reserved = reserved_for(size);
    for (size_t index = 0; index < free_blocks_.size(); ++index) {
        if (free_blocks_[index].size < reserved) continue;
        const FreeBlock block = free_blocks_[index];
        if (block.size == reserved) {
            free_blocks_.erase(free_blocks_.begin() + ptrdiff_t(index));
        } else {
            free_blocks_[index].address += reserved;
            free_blocks_[index].size -= reserved;
        }
        allocations_[block.address] = {size, reserved};
        return block.address;
    }
    if (heap_cursor_ > HEAP_SIZE || reserved > HEAP_SIZE - heap_cursor_) bail("ADI guest heap exhausted");
    const uint64_t address = HEAP_BASE + heap_cursor_;
    heap_cursor_ += reserved;
    allocations_[address] = {size, reserved};
    return address;
}

void Shims::release(const emu::HookContext& guest, uint64_t address) {
    auto it = allocations_.find(address);
    if (it == allocations_.end()) bailf("free unknown pointer {:#x}", address);
    const Allocation allocation = it->second;
    allocations_.erase(it);
    const size_t reserved = checked_size(allocation.reserved);
    if (scratch_.size() < reserved) scratch_.resize(reserved);
    std::fill_n(scratch_.begin(), reserved, uint8_t(0));
    guest.mem_write(address, BytesView(scratch_.data(), reserved));
    free_blocks_.push_back({address, allocation.reserved});
    coalesce();
}

void Shims::coalesce() {
    std::stable_sort(free_blocks_.begin(), free_blocks_.end(),
                     [](const FreeBlock& a, const FreeBlock& b) { return a.address < b.address; });
    std::vector<FreeBlock> merged;
    merged.reserve(free_blocks_.size());
    for (const FreeBlock& block : free_blocks_) {
        if (!merged.empty() && merged.back().address + merged.back().size == block.address) {
            merged.back().size += block.size;
        } else {
            merged.push_back(block);
        }
    }
    while (!merged.empty()) {
        const FreeBlock& last = merged.back();
        if (last.address + last.size != HEAP_BASE + heap_cursor_) break;
        heap_cursor_ -= last.size;
        merged.pop_back();
    }
    free_blocks_ = std::move(merged);
}

void Shims::malloc_(const emu::HookContext& guest) {
    const uint64_t size = argument(guest, 0);
    set_result(guest, allocate(size));
}

void Shims::calloc_(const emu::HookContext& guest) {
    const uint64_t count = argument(guest, 0);
    const uint64_t size = argument(guest, 1);
    uint64_t total;
    if (__builtin_mul_overflow(count, size, &total)) bail("calloc size overflow");
    const uint64_t addr = allocate(total);
    if (total != 0) {
        const size_t len = checked_size(total);
        if (scratch_.size() < len) scratch_.resize(len);
        std::fill_n(scratch_.begin(), len, uint8_t(0));
        guest.mem_write(addr, BytesView(scratch_.data(), len));
    }
    set_result(guest, addr);
}

void Shims::realloc_(const emu::HookContext& guest) {
    const uint64_t old_addr = argument(guest, 0);
    const uint64_t new_size = argument(guest, 1);
    if (old_addr == 0) return set_result(guest, allocate(new_size));
    auto it = allocations_.find(old_addr);
    if (it == allocations_.end()) bailf("realloc unknown pointer {:#x}", old_addr);
    const Allocation old = it->second;
    if (new_size <= old.reserved) {
        it->second = {new_size, old.reserved};
        return set_result(guest, old_addr);
    }
    const uint64_t new_addr = allocate(new_size);
    Bytes data = guest.mem_read(old_addr, checked_size(old.size));
    guest.mem_write(new_addr, data);
    release(guest, old_addr);
    set_result(guest, new_addr);
}

void Shims::free_(const emu::HookContext& guest) {
    const uint64_t addr = argument(guest, 0);
    if (addr != 0) release(guest, addr);
    set_result(guest, 0);
}

void Shims::dlsym_(const emu::HookContext& guest) {
    const uint64_t handle = argument(guest, 0);
    const uint64_t sym_ptr = argument(guest, 1);
    if (handle != CORE_ADI_HANDLE || sym_ptr == 0) return set_result(guest, 0);
    const std::string name = read_c_string(guest, sym_ptr);
    auto it = core_adi_exports_.find(name);
    set_result(guest, it == core_adi_exports_.end() ? 0 : it->second);
}

void Shims::pthread_once_(const emu::HookContext& guest) {
    const uint64_t control = argument(guest, 0);
    const uint64_t initializer = argument(guest, 1);
    if (read_u32_hook(guest, control) != 0) return set_result(guest, 0);
    write_u32_hook(guest, control, 2);
    if (initializer != 0) {
        const uint64_t rsp = guest.reg_read(reg::RSP);
        const uint64_t caller_ret = read_u64_hook(guest, rsp);
        const uint64_t new_rsp = rsp - 16;
        write_u64_hook(guest, new_rsp, initializer);
        write_u64_hook(guest, new_rsp + 8, once_done_trampoline_);
        write_u64_hook(guest, new_rsp + 16, caller_ret);
        guest.reg_write(reg::RSP, new_rsp);
    }
    set_result(guest, 0);
}

// --- VFS ---------------------------------------------------------------------------------------

void Shims::vfs_open(const emu::HookContext& guest) {
    const std::string raw_path = read_c_string(guest, argument(guest, 0));
    const int32_t flags = int32_t(argument(guest, 1));
    const uint32_t mode = uint32_t(argument(guest, 2)) & 07777;

    std::string path = detail::normalize_path(raw_path);
    const int32_t acc = flags & G_O_ACCMODE;
    const bool readable = acc == G_O_RDONLY || acc == G_O_RDWR;
    const bool writable = acc == G_O_WRONLY || acc == G_O_RDWR;
    const bool create = (flags & G_O_CREAT) != 0;
    const bool excl = (flags & G_O_EXCL) != 0;
    const bool trunc = (flags & G_O_TRUNC) != 0;
    const bool append = (flags & G_O_APPEND) != 0;
    const int64_t now = env_.unix_seconds();

    if (auto it = vfs.nodes.find(path); it != vfs.nodes.end()) {
        if (create && excl) {
            set_errno(guest, G_EEXIST);
            return set_result(guest, RESULT_ERROR);
        }
        Vfs::Node& node = it->second;
        if (node.is_dir && writable) {
            set_errno(guest, G_EISDIR);
            return set_result(guest, RESULT_ERROR);
        }
        if (!node.is_dir && writable && trunc) {
            node.data.clear();
            node.mtime = now;
        }
    } else if (create) {
        const uint32_t effective_mode = mode & ~vfs.umask & 0777;
        vfs.insert_file(path, Bytes(), effective_mode, now);
    } else {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }

    if (vfs.fds.size() >= kMaxOpenFds) {
        set_errno(guest, G_EMFILE);
        return set_result(guest, RESULT_ERROR);
    }
    const int32_t fd = vfs.next_fd;
    vfs.next_fd += 1;
    vfs.fds.insert_or_assign(fd, Vfs::OpenFile{std::move(path), 0, readable, writable, append});
    set_result(guest, uint64_t(int64_t(fd)));
}

void Shims::vfs_close(const emu::HookContext& guest) {
    const int32_t fd = int32_t(argument(guest, 0));
    if (vfs.fds.erase(fd) == 0) {
        set_errno(guest, G_EBADF);
        return set_result(guest, RESULT_ERROR);
    }
    set_result(guest, 0);
}

void Shims::vfs_read(const emu::HookContext& guest) {
    const int32_t fd = int32_t(argument(guest, 0));
    const uint64_t buf = argument(guest, 1);
    const size_t count = checked_size(argument(guest, 2));

    auto open_it = vfs.fds.find(fd);
    if (open_it == vfs.fds.end() || !open_it->second.readable) {
        set_errno(guest, G_EBADF);
        return set_result(guest, RESULT_ERROR);
    }
    const size_t offset = open_it->second.offset;
    auto node_it = vfs.nodes.find(open_it->second.path);
    if (node_it == vfs.nodes.end() || node_it->second.is_dir) {
        set_errno(guest, G_EINVAL);
        return set_result(guest, RESULT_ERROR);
    }
    const Bytes& data = node_it->second.data;
    const size_t available = data.size() > offset ? data.size() - offset : 0;
    const size_t n = std::min(count, available);
    if (n != 0) {
        guest.mem_write(buf, BytesView(data.data() + offset, n));
        open_it->second.offset += n;
    }
    set_result(guest, n);
}

void Shims::vfs_write(const emu::HookContext& guest) {
    const int32_t fd = int32_t(argument(guest, 0));
    const uint64_t buf = argument(guest, 1);
    const size_t count = checked_size(argument(guest, 2));

    auto open_it = vfs.fds.find(fd);
    if (open_it == vfs.fds.end() || !open_it->second.writable) {
        set_errno(guest, G_EBADF);
        return set_result(guest, RESULT_ERROR);
    }
    const Vfs::OpenFile open = open_it->second;

    Bytes incoming = guest.mem_read(buf, count);
    const int64_t now = env_.unix_seconds();

    auto node_it = vfs.nodes.find(open.path);
    if (node_it == vfs.nodes.end() || node_it->second.is_dir) {
        set_errno(guest, G_EINVAL);
        return set_result(guest, RESULT_ERROR);
    }
    Bytes& data = node_it->second.data;
    const size_t write_offset = open.append ? data.size() : open.offset;
    size_t end;
    if (__builtin_add_overflow(write_offset, count, &end)) bail("VFS write offset overflow");
    if (end > MAX_TRANSFER) bail("VFS file size exceeds limit");
    if (end > data.size()) data.resize(end, 0);
    std::copy(incoming.begin(), incoming.end(), data.begin() + ptrdiff_t(write_offset));
    node_it->second.mtime = now;

    if (auto again = vfs.fds.find(fd); again != vfs.fds.end()) again->second.offset = end;
    set_result(guest, count);
}

void Shims::vfs_ftruncate(const emu::HookContext& guest) {
    const int32_t fd = int32_t(argument(guest, 0));
    const int64_t length = int64_t(argument(guest, 1));
    if (length < 0 || uint64_t(length) > MAX_TRANSFER) {
        set_errno(guest, G_EINVAL);
        return set_result(guest, RESULT_ERROR);
    }
    auto open_it = vfs.fds.find(fd);
    if (open_it == vfs.fds.end()) {
        set_errno(guest, G_EBADF);
        return set_result(guest, RESULT_ERROR);
    }
    if (!open_it->second.writable) {
        set_errno(guest, G_EINVAL);
        return set_result(guest, RESULT_ERROR);
    }
    auto node_it = vfs.nodes.find(open_it->second.path);
    if (node_it == vfs.nodes.end() || node_it->second.is_dir) {
        set_errno(guest, G_EINVAL);
        return set_result(guest, RESULT_ERROR);
    }
    node_it->second.data.resize(size_t(length), 0);
    node_it->second.mtime = env_.unix_seconds();
    set_result(guest, 0);
}

void Shims::vfs_fstat(const emu::HookContext& guest) {
    const int32_t fd = int32_t(argument(guest, 0));
    const uint64_t stat_ptr = argument(guest, 1);
    auto open_it = vfs.fds.find(fd);
    if (open_it == vfs.fds.end()) {
        set_errno(guest, G_EBADF);
        return set_result(guest, RESULT_ERROR);
    }
    auto node_it = vfs.nodes.find(open_it->second.path);
    if (node_it == vfs.nodes.end()) {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }
    write_linux_stat(guest, stat_ptr, node_it->second);
    set_result(guest, 0);
}

void Shims::vfs_lstat(const emu::HookContext& guest) {
    const std::string raw_path = read_c_string(guest, argument(guest, 0));
    const uint64_t stat_ptr = argument(guest, 1);
    auto node_it = vfs.nodes.find(detail::normalize_path(raw_path));
    if (node_it == vfs.nodes.end()) {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }
    write_linux_stat(guest, stat_ptr, node_it->second);
    set_result(guest, 0);
}

void Shims::vfs_mkdir(const emu::HookContext& guest) {
    const std::string raw_path = read_c_string(guest, argument(guest, 0));
    const uint32_t mode = uint32_t(argument(guest, 1));
    std::string path = detail::normalize_path(raw_path);
    if (vfs.nodes.count(path)) {
        set_errno(guest, G_EEXIST);
        return set_result(guest, RESULT_ERROR);
    }
    const uint32_t effective = mode & ~vfs.umask & 0777;
    vfs.insert_dir(path, effective, env_.unix_seconds());
    set_result(guest, 0);
}

void Shims::vfs_chmod(const emu::HookContext& guest) {
    const std::string raw_path = read_c_string(guest, argument(guest, 0));
    const uint32_t new_mode = uint32_t(argument(guest, 1)) & 07777;
    auto node_it = vfs.nodes.find(detail::normalize_path(raw_path));
    if (node_it == vfs.nodes.end()) {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }
    node_it->second.mode = (node_it->second.mode & ~uint32_t(07777)) | new_mode;
    set_result(guest, 0);
}

void Shims::vfs_umask(const emu::HookContext& guest) {
    const uint32_t mask = uint32_t(argument(guest, 0)) & 0777;
    const uint32_t previous = vfs.umask;
    vfs.umask = mask;
    set_result(guest, previous);
}

void Shims::vfs_unlink(const emu::HookContext& guest) {
    const std::string raw_path = read_c_string(guest, argument(guest, 0));
    if (vfs.nodes.erase(detail::normalize_path(raw_path)) == 0) {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }
    set_result(guest, 0);
}

void Shims::vfs_rename(const emu::HookContext& guest) {
    std::string old_path = detail::normalize_path(read_c_string(guest, argument(guest, 0)));
    std::string new_path = detail::normalize_path(read_c_string(guest, argument(guest, 1)));
    auto node_it = vfs.nodes.find(old_path);
    if (node_it == vfs.nodes.end()) {
        set_errno(guest, G_ENOENT);
        return set_result(guest, RESULT_ERROR);
    }
    Vfs::Node node = std::move(node_it->second);
    vfs.nodes.erase(node_it);
    vfs.nodes.insert_or_assign(new_path, std::move(node));
    for (auto& [_, open] : vfs.fds) {
        if (open.path == old_path) open.path = new_path;
    }
    set_result(guest, 0);
}

}  // namespace ipa::adi
