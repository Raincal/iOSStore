// Port of ipatool-rs adi/machine.rs (+ adi_state_directory from adi/mod.rs).
#include "adi/machine.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unicorn/unicorn.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include "core/fmt.h"
#include <mutex>
#include <unordered_map>
#include <vector>

#include "adi/elf.h"
#include "assets/adi_assets.h"
#include "core/error.h"
#include "core/log.h"
#include "core/strings.h"
#include "emu/unicorn_engine.h"

namespace ipa::adi {
namespace {

namespace reg = emu::x86_reg;

constexpr uint64_t RETURN_ADDRESS = 0x0000'0001'0000'0000;
constexpr uint8_t HLT = 0xF4;

constexpr uint64_t CORE_ADI_BASE = 0x0000'1000'0000'0000;
constexpr uint64_t SSC_BASE = 0x0000'1000'4000'0000;

constexpr uint64_t SCRATCH_BASE = 0x0000'3000'0000'0000;
constexpr uint64_t SCRATCH_SIZE = 8ull << 20;

constexpr uint64_t STACK_BASE = 0x0000'5000'0000'0000;
constexpr uint64_t STACK_SIZE = 8ull << 20;
constexpr uint64_t STACK_END = STACK_BASE + STACK_SIZE;

constexpr size_t PAGE_SIZE = 0x1000;
constexpr uint32_t MAX_OUTPUT = 16u << 20;

constexpr std::chrono::milliseconds CALL_TIMEOUT{15'000};
// 0 lets Unicorn chain translated blocks at full JIT speed while CALL_TIMEOUT
// still guards against runaway guest execution.
constexpr size_t CALL_INSTRUCTION_LIMIT = 0;

constexpr int32_t ERR_NOT_PROVISIONED = -45061;
constexpr int32_t ERR_ERASE_NOT_PROVISIONED = -45062;

constexpr std::string_view LIBRARY_DIR = "/adi_lib";

constexpr uint64_t STORE_DSID_ARG = uint64_t(STORE_DSID);

std::string join(const std::string& base, std::string_view name) {
    if (base.empty()) return std::string(name);
    if (base.back() == '/') return base + std::string(name);
    return base + "/" + std::string(name);
}

// Decodes one UTF-8 scalar starting at `i` (input is valid UTF-8).
char32_t decode_at(std::string_view s, size_t i, size_t& len) {
    const auto b0 = uint8_t(s[i]);
    if (b0 < 0x80) {
        len = 1;
        return b0;
    }
    if (b0 < 0xE0) {
        len = 2;
        return char32_t(b0 & 0x1F) << 6 | (uint8_t(s[i + 1]) & 0x3F);
    }
    if (b0 < 0xF0) {
        len = 3;
        return char32_t(b0 & 0x0F) << 12 | char32_t(uint8_t(s[i + 1]) & 0x3F) << 6 | (uint8_t(s[i + 2]) & 0x3F);
    }
    len = 4;
    return char32_t(b0 & 0x07) << 18 | char32_t(uint8_t(s[i + 1]) & 0x3F) << 12 |
           char32_t(uint8_t(s[i + 2]) & 0x3F) << 6 | (uint8_t(s[i + 3]) & 0x3F);
}

// char::is_whitespace (Unicode White_Space).
bool is_unicode_whitespace(char32_t c) {
    return (c >= 0x09 && c <= 0x0D) || c == 0x20 || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
           c == 0x3000;
}

// str::trim on a valid UTF-8 string.
std::string_view unicode_trim(std::string_view s) {
    size_t start = 0;
    while (start < s.size()) {
        size_t len = 1;
        if (!is_unicode_whitespace(decode_at(s, start, len))) break;
        start += len;
    }
    size_t end = s.size();
    while (end > start) {
        size_t begin = end - 1;
        while (begin > start && (uint8_t(s[begin]) & 0xC0) == 0x80) --begin;
        size_t len = 1;
        if (!is_unicode_whitespace(decode_at(s, begin, len))) break;
        end = begin;
    }
    return s.substr(start, end - start);
}

bool read_text_file(const std::string& path, std::string& out) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buffer[4096];
    bool ok = true;
    while (true) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) break;
        out.append(buffer, size_t(n));
    }
    ::close(fd);
    // fs::read_to_string fails on invalid UTF-8.
    return ok && str::is_valid_utf8(out);
}

// Test scaffolding: deterministic RDTSC (UC_HOOK_INSN, skips the instruction).
int deterministic_rdtsc(uc_engine* uc, void* user_data) {
    const auto* env = static_cast<const ShimEnvironment*>(user_data);
    const uint64_t value = env->tsc();
    const uint64_t rax = value & 0xFFFF'FFFF, rdx = value >> 32;
    uc_reg_write(uc, UC_X86_REG_RAX, &rax);
    uc_reg_write(uc, UC_X86_REG_RDX, &rdx);
    return 1;
}

// Serializes device_id creation inside this process so concurrent machine
// opens on a fresh state directory cannot install different identifiers.
std::mutex g_device_id_mutex;
std::atomic<uint64_t> g_device_id_seq{0};

}  // namespace

std::string adi_state_directory(const std::string& state_dir) { return join(state_dir, "adi"); }

namespace detail {

std::string load_or_create_device_id(const std::string& state_dir, const ShimEnvironment& env) {
    std::lock_guard<std::mutex> lock(g_device_id_mutex);
    const std::string path = join(state_dir, "device_id");
    std::string existing;
    if (read_text_file(path, existing)) {
        const std::string_view trimmed = unicode_trim(existing);
        bool valid = trimmed.size() == 16;
        for (char c : trimmed) valid = valid && std::isxdigit(static_cast<unsigned char>(c));
        if (valid) return str::lower(trimmed);
        bailf("stored ADI device_id in {} is invalid; refusing to overwrite", path);
    }

    uint8_t random[8];
    with_context("generate ADI device_id", [&] { env.random(random, sizeof random); });
    const std::string hex_id = hex_lower(BytesView(random, sizeof random));

    with_context_lazy([&] { return ipa::fmt("create {}", state_dir); }, [&] { create_dir_all(state_dir); });
    ::chmod(state_dir.c_str(), 0700);

    const uint64_t seq = g_device_id_seq.fetch_add(1, std::memory_order_relaxed);
    const std::string temp = join(state_dir, ipa::fmt("device_id.{}.{}.partial", ::getpid(), seq));
    {
        const int fd = ::open(temp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) throw Error::io(ipa::fmt("write {}", temp), errno);
        size_t written = 0;
        while (written < hex_id.size()) {
            const ssize_t n = ::write(fd, hex_id.data() + written, hex_id.size() - written);
            if (n < 0) {
                if (errno == EINTR) continue;
                const int err = errno;
                ::close(fd);
                throw Error::io(ipa::fmt("write {}", temp), err);
            }
            written += size_t(n);
        }
        ::close(fd);
    }
    ::chmod(temp.c_str(), 0600);
    if (::rename(temp.c_str(), path.c_str()) != 0) throw Error::io(ipa::fmt("install {}", path), errno);
    return hex_id;
}

void check_adi(std::string_view context, int32_t code) {
    if (code == 0) return;
    const char* description;
    switch (code) {
    case -45001: description = "invalid parameters or missing initialization"; break;
    case -45002: description = "decipher failure"; break;
    case -45003: description = "invalid trust key"; break;
    case -45006: description = "ptm/tk mismatch with cpim"; break;
    case -45018: description = "invalid input header"; break;
    case -45019: description = "unknown ADI function"; break;
    case -45020: description = "invalid input data"; break;
    case -45025: description = "unknown provisioning session"; break;
    case -45026: description = "empty provisioning session"; break;
    case -45033:
    case -45032:
    case -45031: description = "malformed provisioning payload"; break;
    case -45036: description = "clock skew error"; break;
    case -45046: description = "empty hardware identifier"; break;
    case -45054: description = "filesystem or libc error"; break;
    case -45061: description = "machine is not provisioned"; break;
    case -45062: description = "not provisioned (cannot erase)"; break;
    case -45063: description = "provisioning session already pending"; break;
    case -45066: description = "provisioning session already consumed"; break;
    case -45075: description = "CoreADI library loading error"; break;
    default: description = "unexpected CoreADI error"; break;
    }
    bailf("ADI {}: {} ({})", context, description, code);
}

}  // namespace detail

// --- prepared engines -------------------------------------------------------------

namespace {

struct EntryPoints {
    uint64_t load_library = 0;
    uint64_t set_android_id = 0;
    uint64_t set_provisioning_path = 0;
    uint64_t provisioning_erase = 0;
    uint64_t synchronize = 0;
    uint64_t provisioning_destroy = 0;
    uint64_t provisioning_end = 0;
    uint64_t provisioning_start = 0;
    uint64_t get_login_code = 0;
    uint64_t dispose = 0;
    uint64_t otp_request = 0;
};

struct ParsedLibraries {
    ElfImage core_adi;
    ElfImage ssc;
    EntryPoints entry;
    std::unordered_map<std::string, uint64_t> core_adi_exports;
};

ParsedLibraries parse_libraries(const assets::AdiAssetBundle& bundle) {
    ElfImage core_adi = ElfImage::open("libCoreADI.so", bundle.core_adi);
    ElfImage ssc = ElfImage::open("libstoreservicescore.so", bundle.store_services_core);
    EntryPoints entry;
    entry.load_library = ssc.export_address("kq56gsgHG6", SSC_BASE);
    entry.set_android_id = ssc.export_address("Sph98paBcz", SSC_BASE);
    entry.set_provisioning_path = ssc.export_address("nf92ngaK92", SSC_BASE);
    entry.provisioning_erase = ssc.export_address("p435tmhbla", SSC_BASE);
    entry.synchronize = ssc.export_address("tn46gtiuhw", SSC_BASE);
    entry.provisioning_destroy = ssc.export_address("fy34trz2st", SSC_BASE);
    entry.provisioning_end = ssc.export_address("uv5t6nhkui", SSC_BASE);
    entry.provisioning_start = ssc.export_address("rsegvyrt87", SSC_BASE);
    entry.get_login_code = ssc.export_address("aslgmuibau", SSC_BASE);
    entry.dispose = ssc.export_address("jk24uiwqrg", SSC_BASE);
    entry.otp_request = ssc.export_address("qi864985u0", SSC_BASE);
    auto exports = core_adi.all_exports(CORE_ADI_BASE);
    return {std::move(core_adi), std::move(ssc), entry, std::move(exports)};
}

size_t host_page_size() {
    static const size_t size = [] {
        const long value = ::sysconf(_SC_PAGESIZE);
        return value > 0 ? size_t(value) : size_t(PAGE_SIZE);
    }();
    return size;
}

// Guest RAM backed by host memory we own (uc_mem_map_ptr), so pooled engines
// can be reset cheaply.
struct HostMapping {
    uint64_t guest = 0;
    size_t size = 0;  // guest bytes (multiple of 4 KiB)
    uint8_t* host = nullptr;
    size_t host_size = 0;  // multiple of the host page size
};

uint8_t* map_anonymous(size_t size, uint8_t* fixed) {
    void* address = ::mmap(fixed, size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED : 0), -1, 0);
    if (address == MAP_FAILED) throw Error::io("map ADI guest memory", errno);
    return static_cast<uint8_t*>(address);
}

}  // namespace

struct PreparedEngine {
    std::shared_ptr<const assets::AdiAssetBundle> bundle;  // pool identity
    const ShimEnvironment* env = nullptr;
    bool poolable = false;
    bool poisoned = false;
    bool executed_data = false;  // guest ran code from scratch/heap/stack
    EntryPoints entry;
    std::unique_ptr<emu::Engine> engine;
    std::unique_ptr<Shims> shims;
    uc_context* fresh_cpu = nullptr;
    std::vector<HostMapping> mappings;
    // Mappings restored page by page from a pristine copy (images, stubs,
    // return page) and mappings reset to zero (scratch, heap, stack).
    std::vector<std::pair<size_t, Bytes>> restorable;
    std::vector<size_t> zeroed;

    PreparedEngine() = default;
    PreparedEngine(const PreparedEngine&) = delete;
    PreparedEngine& operator=(const PreparedEngine&) = delete;

    ~PreparedEngine() {
        // Close the emulator (and its hooks) before the shims and host memory they reference.
        engine.reset();
        if (fresh_cpu) uc_context_free(fresh_cpu);
        for (const auto& mapping : mappings) ::munmap(mapping.host, mapping.host_size);
    }

    size_t map(uint64_t guest, size_t size) {
        HostMapping mapping;
        mapping.guest = guest;
        mapping.size = size;
        mapping.host_size = (size + host_page_size() - 1) / host_page_size() * host_page_size();
        mapping.host = map_anonymous(mapping.host_size, nullptr);
        const uc_err code = uc_mem_map_ptr(engine->handle(), guest, size, UC_PROT_ALL, mapping.host);
        if (code != UC_ERR_OK) {
            ::munmap(mapping.host, mapping.host_size);
            bailf("failed to map Unicorn memory: error {}", int(code));
        }
        mappings.push_back(mapping);
        return mappings.size() - 1;
    }

    // Returns the guest to the state captured right after loading.
    void scrub() {
        uc_engine* uc = engine->handle();
        if (uc_context_restore(uc, fresh_cpu) != UC_ERR_OK) bail("failed to restore ADI guest CPU state");
        for (const auto& [index, pristine] : restorable) {
            const HostMapping& mapping = mappings[index];
            for (size_t offset = 0; offset < mapping.size; offset += PAGE_SIZE) {
                if (std::memcmp(mapping.host + offset, pristine.data() + offset, PAGE_SIZE) == 0) continue;
                std::memcpy(mapping.host + offset, pristine.data() + offset, PAGE_SIZE);
                // Host writes bypass QEMU's code tracking: drop translations of this page.
                if (uc_ctl_remove_cache(uc, mapping.guest + offset, mapping.guest + offset + PAGE_SIZE) != UC_ERR_OK)
                    bail("failed to invalidate ADI guest translations");
            }
        }
        // Fresh zero pages at the same host addresses. These regions never held
        // executed code (engines that ran code there are not pooled), so no
        // translation can refer to their old contents.
        for (size_t index : zeroed) {
            const HostMapping& mapping = mappings[index];
            map_anonymous(mapping.host_size, mapping.host);
        }
        shims->reset(Vfs());
    }
};

namespace {

// Builds a loaded engine (machine.rs AdiMachine::open up to initialize()).
std::unique_ptr<PreparedEngine> build_engine(ParsedLibraries& libs, Vfs vfs, const ShimEnvironment& env) {
    auto prepared = std::make_unique<PreparedEngine>();
    prepared->env = &env;
    prepared->entry = libs.entry;
    prepared->engine =
        with_context("create x86-64 Unicorn engine for ADI", [] { return emu::Engine::x86_64(); });
    emu::Engine& engine = *prepared->engine;

    const size_t return_page = prepared->map(RETURN_ADDRESS, PAGE_SIZE);
    prepared->zeroed.push_back(prepared->map(SCRATCH_BASE, SCRATCH_SIZE));
    prepared->zeroed.push_back(prepared->map(HEAP_BASE, HEAP_SIZE));
    prepared->zeroed.push_back(prepared->map(STACK_BASE, STACK_SIZE));
    const uint8_t hlt = HLT;
    engine.mem_write(RETURN_ADDRESS, BytesView(&hlt, 1));

    const size_t shim_area = prepared->map(SHIM_BASE, SHIM_SIZE);
    prepared->shims = std::make_unique<Shims>(engine, std::move(libs.core_adi_exports), std::move(vfs), env);
    Shims* shims = prepared->shims.get();
    const ElfImage::Resolver resolve = [&](const std::string& name) { return shims->resolve(name, engine); };
    for (const auto& [image, base] : {std::pair<const ElfImage*, uint64_t>{&libs.core_adi, CORE_ADI_BASE},
                                      {&libs.ssc, SSC_BASE}}) {
        Bytes memory = image->relocated_image(base, resolve);
        const size_t index = prepared->map(base, memory.size());
        std::memcpy(prepared->mappings[index].host, memory.data(), memory.size());
        prepared->restorable.emplace_back(index, std::move(memory));
    }
    for (size_t index : {shim_area, return_page}) {
        const HostMapping& mapping = prepared->mappings[index];
        prepared->restorable.emplace_back(index, Bytes(mapping.host, mapping.host + mapping.size));
    }

    engine.add_code_hook(SHIM_BASE, SHIM_BASE + SHIM_CODE_SIZE - 1,
                         [shims](const emu::HookContext& guest, uint64_t address, uint32_t) {
                             shims->dispatch(guest, address);
                         });
    if (env.tsc) {
        uc_hook hook = 0;
        const uc_err code = uc_hook_add(engine.handle(), &hook, UC_HOOK_INSN,
                                        reinterpret_cast<void*>(&deterministic_rdtsc),
                                        const_cast<ShimEnvironment*>(&env), 1, 0, UC_X86_INS_RDTSC);
        if (code != UC_ERR_OK) bailf("failed to hook RDTSC: Unicorn error {}", int(code));
    }

    // Pool safety: notice guest execution inside the regions scrub() resets by
    // remapping (bounded block hooks only instrument blocks in that range).
    {
        uc_hook hook = 0;
        static constexpr auto on_block = +[](uc_engine*, uint64_t, uint32_t, void* user_data) {
            static_cast<PreparedEngine*>(user_data)->executed_data = true;
        };
        if (uc_hook_add(engine.handle(), &hook, UC_HOOK_BLOCK, reinterpret_cast<void*>(on_block), prepared.get(),
                        SCRATCH_BASE, STACK_END - 1) != UC_ERR_OK)
            bail("failed to hook ADI guest blocks");
    }
    if (uc_context_alloc(engine.handle(), &prepared->fresh_cpu) != UC_ERR_OK ||
        uc_context_save(engine.handle(), prepared->fresh_cpu) != UC_ERR_OK)
        bail("failed to save ADI guest CPU state");
    return prepared;
}

// Idle engines ready for reuse (leaked singleton: never torn down at exit
// while another thread may still be emulating).
struct EnginePool {
    std::mutex mutex;
    std::vector<std::unique_ptr<PreparedEngine>> idle;
};
constexpr size_t MAX_IDLE_ENGINES = 1;

EnginePool& engine_pool() {
    static EnginePool* pool = new EnginePool();
    return *pool;
}

bool same_libraries(const assets::AdiAssetBundle& a, const assets::AdiAssetBundle& b) {
    return &a == &b || (equal(a.core_adi, b.core_adi) && equal(a.store_services_core, b.store_services_core));
}

std::unique_ptr<PreparedEngine> take_idle(const std::shared_ptr<const assets::AdiAssetBundle>& bundle,
                                          const ShimEnvironment& env) {
    EnginePool& pool = engine_pool();
    std::lock_guard<std::mutex> lock(pool.mutex);
    for (auto it = pool.idle.begin(); it != pool.idle.end(); ++it) {
        if ((*it)->env == &env && same_libraries(*(*it)->bundle, *bundle)) {
            auto prepared = std::move(*it);
            pool.idle.erase(it);
            return prepared;
        }
    }
    return nullptr;
}

void give_back(std::unique_ptr<PreparedEngine> prepared) {
    if (!prepared || !prepared->poolable || prepared->poisoned || prepared->executed_data) return;
    try {
        prepared->scrub();
    } catch (...) {
        return;  // destroyed
    }
    std::unique_ptr<PreparedEngine> evicted;
    {
        EnginePool& pool = engine_pool();
        std::lock_guard<std::mutex> lock(pool.mutex);
        if (pool.idle.size() >= MAX_IDLE_ENGINES) {
            evicted = std::move(pool.idle.front());
            pool.idle.erase(pool.idle.begin());
        }
        pool.idle.push_back(std::move(prepared));
    }
}

}  // namespace

void release_cached_engines() {
    std::vector<std::unique_ptr<PreparedEngine>> idle;
    EnginePool& pool = engine_pool();
    std::lock_guard<std::mutex> lock(pool.mutex);
    idle.swap(pool.idle);
}

// --- AdiMachine -------------------------------------------------------------------

std::unique_ptr<AdiMachine> AdiMachine::open(const std::string& state_dir, const assets::AdiAssetBundle& bundle,
                                             const ShimEnvironment& env) {
    ParsedLibraries libs = parse_libraries(bundle);
    Vfs vfs = Vfs::load_from_disk(state_dir, env);
    const std::string device_id = detail::load_or_create_device_id(state_dir, env);
    auto prepared = build_engine(libs, std::move(vfs), env);
    auto machine = start(state_dir, std::move(prepared), false);
    machine->initialize(device_id);
    return machine;
}

std::unique_ptr<AdiMachine> AdiMachine::open_pooled(const std::string& state_dir,
                                                    std::shared_ptr<const assets::AdiAssetBundle> bundle,
                                                    const ShimEnvironment& env) {
    if (!bundle) bail("ADI asset bundle is missing");
    std::unique_ptr<PreparedEngine> prepared = take_idle(bundle, env);
    const bool reused = prepared != nullptr;
    std::string device_id;
    if (reused) {
        try {
            Vfs vfs = Vfs::load_from_disk(state_dir, env);
            device_id = detail::load_or_create_device_id(state_dir, env);
            prepared->shims->reset(std::move(vfs));
        } catch (...) {
            give_back(std::move(prepared));
            throw;
        }
    } else {
        ParsedLibraries libs = parse_libraries(*bundle);
        Vfs vfs = Vfs::load_from_disk(state_dir, env);
        device_id = detail::load_or_create_device_id(state_dir, env);
        prepared = build_engine(libs, std::move(vfs), env);
    }
    prepared->bundle = std::move(bundle);
    prepared->poolable = true;
    auto machine = start(state_dir, std::move(prepared), reused);
    machine->initialize(device_id);
    log::debug("Store ADI machine ready (engine {})", reused ? "reused" : "created");
    return machine;
}

std::unique_ptr<AdiMachine> AdiMachine::start(const std::string& state_dir, std::unique_ptr<PreparedEngine> prepared,
                                              bool reused) {
    std::unique_ptr<AdiMachine> machine(new AdiMachine());
    machine->engine_ = prepared->engine.get();
    machine->shims_ = prepared->shims.get();
    machine->prepared_ = std::move(prepared);
    machine->state_dir_ = state_dir;
    machine->reused_ = reused;
    return machine;
}

AdiMachine::~AdiMachine() { give_back(std::move(prepared_)); }

namespace {

constexpr size_t kZeroChunkSize = 16 * 1024;
alignas(64) uint8_t kAdiZeroChunk[kZeroChunkSize];

void write_adi_zeros(emu::Engine& engine, uint64_t address, uint64_t size) {
    while (size != 0) {
        size_t chunk = size_t(std::min<uint64_t>(size, kZeroChunkSize));
        engine.mem_write(address, BytesView(kAdiZeroChunk, chunk));
        address += chunk;
        size -= chunk;
    }
}

}  // namespace

template <typename F>
decltype(auto) AdiMachine::with_scratch(F&& f) {
    scratch_cursor_ = 0;
    struct Cleanup {
        AdiMachine* machine;
        ~Cleanup() {
            if (machine->scratch_cursor_ != 0) {
                try {
                    write_adi_zeros(*machine->engine_, SCRATCH_BASE, machine->scratch_cursor_);
                } catch (...) {
                }
                machine->scratch_cursor_ = 0;
            }
        }
    } cleanup{this};
    return f();
}

void AdiMachine::initialize(const std::string& device_id) {
    with_scratch([&] {
        const uint64_t lib_dir = scratch_c_string(LIBRARY_DIR);
        detail::check_adi("load CoreADI library", invoke_i32(prepared_->entry.load_library, {lib_dir}));

        const uint64_t prov_dir = scratch_c_string(VFS_ROOT);
        detail::check_adi("set ADI provisioning path", invoke_i32(prepared_->entry.set_provisioning_path, {prov_dir}));

        const uint64_t id_ptr = scratch_bytes(view(device_id));
        detail::check_adi("set ADI device identifier",
                          invoke_i32(prepared_->entry.set_android_id, {id_ptr, uint64_t(device_id.size())}));
    });
}

uint64_t AdiMachine::scratch(const uint8_t* data, size_t data_len, uint64_t size) {
    const uint64_t reserved = (std::max<uint64_t>(size, 1) + 15) / 16 * 16;
    if (scratch_cursor_ > SCRATCH_SIZE || reserved > SCRATCH_SIZE - scratch_cursor_)
        bail("ADI guest scratch space exhausted");
    const uint64_t addr = SCRATCH_BASE + scratch_cursor_;
    scratch_cursor_ += reserved;
    write_adi_zeros(*engine_, addr, reserved);
    if (data && data_len != 0) {
        if (data_len > size) bail("ADI scratch data exceeds reservation");
        engine_->mem_write(addr, BytesView(data, data_len));
    }
    return addr;
}

uint64_t AdiMachine::scratch_c_string(std::string_view value) {
    Bytes bytes;
    bytes.reserve(value.size() + 1);
    append(bytes, value);
    bytes.push_back(0);
    return scratch_bytes(bytes);
}

uint64_t AdiMachine::read_u64(uint64_t address) const {
    uint8_t buf[8];
    engine_->mem_read_into(address, buf, 8);
    return le64(buf);
}

uint32_t AdiMachine::read_u32(uint64_t address) const {
    uint8_t buf[4];
    engine_->mem_read_into(address, buf, 4);
    return le32(buf);
}

uint64_t AdiMachine::invoke(uint64_t function, std::initializer_list<uint64_t> arguments) {
    if (function == 0) bail("ADI guest entry point is null");
    static constexpr int REGISTERS[6] = {reg::RDI, reg::RSI, reg::RDX, reg::RCX, reg::R8, reg::R9};
    const uint64_t* args = arguments.begin();
    const size_t count = arguments.size();

    for (size_t idx = 0; idx < 6; ++idx) engine_->reg_write(REGISTERS[idx], idx < count ? args[idx] : 0);

    const size_t spilled = count > 6 ? count - 6 : 0;
    uint64_t stack = STACK_END - (uint64_t(spilled) + 1) * 8;
    if (stack % 16 != 8) stack -= 8;
    uint8_t word[8];
    store_le64(word, RETURN_ADDRESS);
    engine_->mem_write(stack, BytesView(word, 8));
    for (size_t idx = 0; idx < spilled; ++idx) {
        store_le64(word, args[6 + idx]);
        engine_->mem_write(stack + 8 + uint64_t(idx) * 8, BytesView(word, 8));
    }
    engine_->reg_write(reg::RSP, stack);

    const auto started = std::chrono::steady_clock::now();
    try {
        engine_->start_bounded(function, RETURN_ADDRESS, CALL_TIMEOUT, CALL_INSTRUCTION_LIMIT);
    } catch (...) {
        prepared_->poisoned = true;  // never reuse an engine stopped mid-call
        throw;
    }

    const uint64_t rip = engine_->reg_read(reg::RIP);
    if (rip != RETURN_ADDRESS) {
        prepared_->poisoned = true;
        const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        if (elapsed >= std::chrono::duration<double>(CALL_TIMEOUT).count()) {
            bailf("ADI guest timed out at {:#x} after {:.1f}s (limit {}s)", rip, elapsed,
                  std::chrono::duration_cast<std::chrono::seconds>(CALL_TIMEOUT).count());
        }
        bailf("ADI guest stopped unexpectedly at {:#x} after {:.1f}s", rip, elapsed);
    }
    return engine_->reg_read(reg::RAX);
}

Bytes AdiMachine::consume_u32_buffer(uint64_t ptr_field, uint64_t len_field) {
    const uint64_t ptr = read_u64(ptr_field);
    const uint32_t len = read_u32(len_field);

    Bytes result;
    std::exception_ptr failure;
    try {
        if (len > MAX_OUTPUT) {
            bailf("ADI guest output length {} exceeds {}", len, MAX_OUTPUT);
        } else if (len == 0) {
            // empty
        } else if (ptr == 0) {
            bail("ADI guest returned null output pointer");
        } else {
            result = engine_->mem_read(ptr, len);
        }
    } catch (...) {
        failure = std::current_exception();
    }

    if (ptr != 0) {
        try {
            (void)invoke_i32(prepared_->entry.dispose, {ptr});
        } catch (...) {
        }
    }
    if (failure) std::rethrow_exception(failure);
    return result;
}

void AdiMachine::flush_vfs() { shims_->vfs.flush_to_disk(state_dir_); }

std::optional<AmdHeaders> AdiMachine::headers() {
    const int32_t status = invoke_i32(prepared_->entry.get_login_code, {STORE_DSID_ARG});
    if (status == ERR_NOT_PROVISIONED) return std::nullopt;
    if (status != 0) detail::check_adi("check Store provisioning state", status);

    auto [otp, mid] = with_scratch([&]() -> std::pair<Bytes, Bytes> {
        const uint64_t mid_ptr = scratch_reserve(8);
        const uint64_t mid_len = scratch_reserve(4);
        const uint64_t otp_ptr = scratch_reserve(8);
        const uint64_t otp_len = scratch_reserve(4);

        const int32_t rc = invoke_i32(prepared_->entry.otp_request, {STORE_DSID_ARG, mid_ptr, mid_len, otp_ptr, otp_len});
        if (rc == ERR_NOT_PROVISIONED) return {};
        detail::check_adi("request Store OTP", rc);

        Bytes mid_bytes = consume_u32_buffer(mid_ptr, mid_len);
        Bytes otp_bytes = consume_u32_buffer(otp_ptr, otp_len);
        return {std::move(otp_bytes), std::move(mid_bytes)};
    });

    if (otp.empty() || mid.empty()) return std::nullopt;
    return AmdHeaders{base64_encode(otp), base64_encode(mid)};
}

std::pair<Bytes, uint32_t> AdiMachine::start_provisioning(BytesView spim) {
    if (spim.empty()) bail("server provisioning challenge is empty");
    return with_scratch([&]() -> std::pair<Bytes, uint32_t> {
        const uint64_t spim_ptr = scratch_bytes(spim);
        const uint64_t cpim_ptr = scratch_reserve(8);
        const uint64_t cpim_len = scratch_reserve(4);
        const uint64_t session_ptr = scratch_reserve(4);

        const int32_t rc = invoke_i32(prepared_->entry.provisioning_start,
                                      {STORE_DSID_ARG, spim_ptr, uint64_t(spim.size()), cpim_ptr, cpim_len, session_ptr});
        detail::check_adi("start Store provisioning", rc);

        const uint32_t session = read_u32(session_ptr);
        Bytes cpim = consume_u32_buffer(cpim_ptr, cpim_len);
        if (cpim.empty()) {
            try {
                (void)invoke_i32(prepared_->entry.provisioning_destroy, {uint64_t(session)});
            } catch (...) {
            }
            bail("CoreADI produced empty client provisioning data");
        }
        return {std::move(cpim), session};
    });
}

void AdiMachine::end_provisioning(uint32_t session, BytesView ptm, BytesView tk) {
    with_scratch([&] {
        const uint64_t ptm_ptr = scratch_bytes(ptm);
        const uint64_t tk_ptr = scratch_bytes(tk);
        const int32_t rc = invoke_i32(prepared_->entry.provisioning_end, {uint64_t(session), ptm_ptr, uint64_t(ptm.size()),
                                                                 tk_ptr, uint64_t(tk.size())});
        detail::check_adi("end Store provisioning", rc);
        flush_vfs();
    });
}

void AdiMachine::destroy_provisioning(uint32_t session) {
    const int32_t rc = invoke_i32(prepared_->entry.provisioning_destroy, {uint64_t(session)});
    detail::check_adi("destroy Store provisioning session", rc);
}

std::pair<Bytes, Bytes> AdiMachine::synchronize(BytesView sim) {
    return with_scratch([&]() -> std::pair<Bytes, Bytes> {
        const uint64_t sim_ptr = scratch_bytes(sim);
        const uint64_t mid_ptr = scratch_reserve(8);
        const uint64_t mid_len = scratch_reserve(4);
        const uint64_t srm_ptr = scratch_reserve(8);
        const uint64_t srm_len = scratch_reserve(4);

        const int32_t rc = invoke_i32(prepared_->entry.synchronize, {STORE_DSID_ARG, sim_ptr, uint64_t(sim.size()), mid_ptr,
                                                            mid_len, srm_ptr, srm_len});
        detail::check_adi("synchronize Store provisioning", rc);

        Bytes mid = consume_u32_buffer(mid_ptr, mid_len);
        Bytes srm = consume_u32_buffer(srm_ptr, srm_len);
        flush_vfs();
        return {std::move(mid), std::move(srm)};
    });
}

void AdiMachine::erase_provisioning() {
    const int32_t rc = invoke_i32(prepared_->entry.provisioning_erase, {STORE_DSID_ARG});
    if (rc != 0 && rc != ERR_ERASE_NOT_PROVISIONED && rc != ERR_NOT_PROVISIONED)
        detail::check_adi("erase Store provisioning", rc);
    shims_->vfs = Vfs::empty(*prepared_->env);
    flush_vfs();
}

}  // namespace ipa::adi
