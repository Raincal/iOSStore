// Host tests for the CoreADI guest (adi/).
//
// Differential fixtures in tests/data/adi come from the Rust reference: a
// scratch crate depending on ipatool-rs v0.3.6 ran the crate's own
// adi::elf::ElfImage (elf_reference.txt) and a verbatim copy of adi/machine.rs +
// shims.rs + elf.rs (trace_*.txt) in which only the sources of
// nondeterminism were replaced: getrandom -> splitmix64(seed) one call per
// byte, SystemTime -> fixed seconds, gettimeofday -> seconds + n/4 and
// (n * 250013) % 1e6 us, and guest RDTSC -> 0x123_4500_0000 + n * 7919 (CoreADI
// reads the TSC; Unicorn otherwise returns host ticks). Each shim call is
// traced as "<stub> rdi rsi rdx rcx rsp -> rax rsp'", so the comparison covers
// relocation, stub layout, heap allocator addresses, guest stack/register
// state, return codes, error texts and the bytes written to disk. Hashes are
// FNV-1a 64. DeterministicEnv below mirrors the Rust substitutions.
#include <sys/stat.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>

#include "adi/adi_machine.h"
#include "adi/elf.h"
#include "adi/machine.h"
#include "adi/shims.h"
#include "assets/adi_assets.h"
#include "core/error.h"
#include "emu/unicorn_engine.h"
#include "tests/test.h"

namespace ipa::adi {
namespace {

namespace stdfs = std::filesystem;

constexpr uint64_t CORE_ADI_BASE = 0x0000'1000'0000'0000;
constexpr uint64_t SSC_BASE = 0x0000'1000'4000'0000;

std::string adi_cache_dir() {
    return test::repo_path("build/test-cache/ipatool/adi/apple-adi-android-4.9.6-x86_64-v1");
}

Bytes read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw test::Failure{"cannot read " + path};
    return Bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

std::string read_text(const std::string& path) {
    Bytes data = read_file(path);
    return std::string(data.begin(), data.end());
}

void write_file(const std::string& path, BytesView data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), std::streamsize(data.size()));
}

const std::shared_ptr<const assets::AdiAssetBundle>& shared_bundle() {
    static const auto value = std::make_shared<const assets::AdiAssetBundle>(assets::AdiAssetBundle{
        read_file(adi_cache_dir() + "/libCoreADI.so"), read_file(adi_cache_dir() + "/libstoreservicescore.so")});
    return value;
}

const assets::AdiAssetBundle& bundle() { return *shared_bundle(); }

std::string fnv(BytesView bytes) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint8_t b : bytes) {
        h ^= b;
        h *= 0x100000001b3ull;
    }
    return std::format("{:016x}", h);
}
std::string fnv(const std::string& text) { return fnv(view(text)); }

Bytes pattern(uint8_t seed, size_t len) {
    Bytes out(len);
    for (size_t i = 0; i < len; ++i) out[i] = uint8_t(uint8_t(i) * 31 + seed);
    return out;
}

// Mirrors det.rs of the reference driver.
struct DeterministicEnv {
    uint64_t rng;
    int64_t seconds;
    uint64_t tod_calls = 0;
    uint64_t tsc_calls = 0;
    std::vector<std::string> trace;
    ShimEnvironment env;

    void reset(uint64_t seed, int64_t secs) {
        rng = seed;
        seconds = secs;
        tod_calls = 0;
        tsc_calls = 0;
        trace.clear();
    }

    DeterministicEnv(uint64_t seed, int64_t secs) : rng(seed), seconds(secs) {
        env.unix_seconds = [this] { return seconds; };
        env.time_of_day = [this] {
            const uint64_t n = tod_calls++;
            return std::pair<int64_t, int64_t>(seconds + int64_t(n / 4), int64_t((n * 250'013) % 1'000'000));
        };
        env.random = [this](uint8_t* out, size_t size) {
            for (size_t i = 0; i < size; ++i) out[i] = uint8_t(next());
        };
        env.trace = [this](std::string_view line) { trace.emplace_back(line); };
        env.tsc = [this] { return 0x0000'0123'4500'0000ull + tsc_calls++ * 7919; };
    }
    uint64_t next() {
        rng += 0x9E37'79B9'7F4A'7C15ull;
        uint64_t z = rng;
        z = (z ^ (z >> 30)) * 0xBF58'476D'1CE4'E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D0'49BB'1331'11EBull;
        return z ^ (z >> 31);
    }
};

void setup_scenario(const std::string& state, const std::string& scenario) {
    stdfs::remove_all(state);
    stdfs::create_directories(state);
    if (scenario == "stored") {
        write_file(state + "/device_id", view(std::string("  0123456789ABCDEF\n")));
        stdfs::create_directories(state + "/vfs/sub");
        write_file(state + "/vfs/adi.pb", pattern(9, 1000));
        write_file(state + "/vfs/stale.bin", view(std::string("stale")));
        write_file(state + "/vfs/sub/inner.bin", pattern(1, 33));
        write_file(state + "/vfs/adi.pb.123.4.partial", view(std::string("inflight")));
    } else if (scenario == "badid") {
        write_file(state + "/device_id", view(std::string("not-a-device-id")));
    }
}

void disk_listing(const std::string& dir, std::string& out) {
    std::vector<std::pair<std::string, Bytes>> files;
    for (auto it = stdfs::recursive_directory_iterator(dir); it != stdfs::recursive_directory_iterator(); ++it) {
        if (it->is_directory()) continue;
        files.emplace_back(stdfs::relative(it->path(), dir).string(), read_file(it->path().string()));
    }
    std::sort(files.begin(), files.end());
    for (const auto& [rel, data] : files) {
        if (rel.ends_with(".partial")) continue;
        out += std::format("file {} {} {}\n", rel, data.size(), fnv(data));
    }
}

std::string replace_all(std::string text, const std::string& from, const std::string& to) {
    for (size_t pos = 0; (pos = text.find(from, pos)) != std::string::npos; pos += to.size())
        text.replace(pos, from.size(), to);
    return text;
}

// Shared by the pooled runs: the engine pool matches environments by identity.
DeterministicEnv& pooled_env() {
    static DeterministicEnv* env = new DeterministicEnv(0, 0);
    return *env;
}

// pooled: -1 fresh engine (AdiMachine::open), 0 pooled expecting a new engine,
// 1 pooled expecting a reused engine.
std::string run_trace(uint64_t seed, int64_t secs, const std::string& steps, const std::string& scenario,
                      int pooled = -1) {
    const std::string root = test::temp_dir();
    const std::string state = root + "/STATE_DIR";
    setup_scenario(state, scenario);
    DeterministicEnv local(seed, secs);
    DeterministicEnv& det = pooled < 0 ? local : pooled_env();
    if (pooled >= 0) det.reset(seed, secs);
    std::string out;
    auto flush = [&](const std::string& label, const std::string& result) {
        out += "== " + label + "\n";
        for (const auto& line : det.trace) out += line + "\n";
        det.trace.clear();
        out += "=> " + result + "\n";
    };
    auto capture = [](auto&& f) -> std::string {
        try {
            return "ok " + f();
        } catch (const Error& error) {
            return "err " + error.full();
        }
    };
    std::unique_ptr<AdiMachine> machine;
    try {
        machine = pooled < 0 ? AdiMachine::open(state, bundle(), det.env)
                             : AdiMachine::open_pooled(state, shared_bundle(), det.env);
        if (pooled >= 0) CHECK_EQ(machine->reused_engine(), pooled == 1);
        flush("open", "ok");
    } catch (const Error& error) {
        flush("open", "err " + error.full());
    }
    if (machine) {
        size_t pos = 0;
        while (pos <= steps.size()) {
            size_t comma = steps.find(',', pos);
            if (comma == std::string::npos) comma = steps.size();
            const std::string step = steps.substr(pos, comma - pos);
            pos = comma + 1;
            std::string r;
            auto start = [&](BytesView spim) {
                return capture([&] {
                    auto [cpim, session] = machine->start_provisioning(spim);
                    return std::format("{} {}", hex_lower(cpim), session);
                });
            };
            if (step == "headers") {
                r = capture([&] {
                    auto h = machine->headers();
                    return h ? std::format("amd={} amd_m={}", h->amd, h->amd_m) : std::string("none");
                });
            } else if (step == "start") {
                r = start(pattern(7, 300));
            } else if (step == "start_small") {
                r = start(pattern(3, 16));
            } else if (step == "start_empty") {
                r = start(BytesView());
            } else if (step == "end") {
                r = capture([&] {
                    machine->end_provisioning(1, pattern(11, 200), pattern(13, 64));
                    return std::string();
                });
            } else if (step == "end_empty") {
                r = capture([&] {
                    machine->end_provisioning(0, BytesView(), BytesView());
                    return std::string();
                });
            } else if (step == "sync") {
                r = capture([&] {
                    auto [mid, srm] = machine->synchronize(pattern(5, 120));
                    return std::format("{} {}", hex_lower(mid), hex_lower(srm));
                });
            } else if (step == "destroy") {
                r = capture([&] {
                    machine->destroy_provisioning(7);
                    return std::string();
                });
            } else if (step == "erase") {
                r = capture([&] {
                    machine->erase_provisioning();
                    return std::string();
                });
            } else {
                throw test::Failure{"unknown step " + step};
            }
            flush(step, r);
        }
    }
    disk_listing(state, out);
    return replace_all(out, root + "/", "");
}

void check_same_text(const std::string& actual, const std::string& expected, const std::string& what) {
    if (actual == expected) return;
    std::istringstream a(actual), e(expected);
    std::string la, le;
    size_t line = 0;
    while (true) {
        ++line;
        const bool ha = bool(std::getline(a, la));
        const bool he = bool(std::getline(e, le));
        if (!ha && !he) break;
        if (!ha || !he || la != le) {
            throw test::Failure{std::format("{} differs from the Rust reference at line {}\n  actual:   {}\n  expected: {}",
                                            what, line, ha ? la : "<eof>", he ? le : "<eof>")};
        }
    }
    throw test::Failure{what + " differs from the Rust reference"};
}

std::string elf_dump(const std::string& name, BytesView data, uint64_t base) {
    const ElfImage image = ElfImage::open(name, data);
    auto exports_map = image.all_exports(base);
    std::vector<std::pair<std::string, uint64_t>> exports(exports_map.begin(), exports_map.end());
    std::sort(exports.begin(), exports.end());
    std::string export_text;
    for (const auto& [n, a] : exports) export_text += std::format("{} {:#x}\n", n, a);
    std::string out = std::format("image {} exports={} digest={}\n", name, exports.size(), fnv(export_text));

    auto engine = emu::Engine::x86_64();
    std::map<std::string, uint64_t> assigned;
    std::string call_text;
    size_t calls = 0;
    image.load(base, *engine, [&](const std::string& sym) {
        auto [it, inserted] = assigned.emplace(sym, 0x2000'0000'0000ull + 16 * assigned.size());
        call_text += std::format("resolve {} {:#x}\n", sym, it->second);
        ++calls;
        return it->second;
    });
    out += std::format("resolves={} unique={} digest={}\n", calls, assigned.size(), fnv(call_text));
    Bytes memory = engine->mem_read(base, size_t(image.span()));
    out += std::format("span={:#x} memory={}\n", image.span(), fnv(memory));
    return out;
}

}  // namespace

// --- pure helpers --------------------------------------------------------------

TEST(adi_utf8_lossy_matches_rust) {
    auto lossy = [](std::initializer_list<uint8_t> bytes) { return detail::utf8_lossy(Bytes(bytes)); };
    const std::string R = "\xEF\xBF\xBD";
    CHECK_EQ(lossy({'a', 'b'}), std::string("ab"));
    CHECK_EQ(lossy({'a', 0xFF, 'b'}), "a" + R + "b");
    CHECK_EQ(lossy({0xC3, 0xA9}), std::string("\xC3\xA9"));
    CHECK_EQ(lossy({0xE0, 0x80}), R + R);
    CHECK_EQ(lossy({0xF0, 0x90, 0x80}), R);
    CHECK_EQ(lossy({0xED, 0xA0, 0x80}), R + R + R);
    CHECK_EQ(lossy({0xE2, 0x82, 'x'}), R + "x");
    CHECK_EQ(lossy({0xF4, 0x90, 0x80, 0x80}), R + R + R + R);
    CHECK_EQ(lossy({0xC0, 0x80}), R + R);
    CHECK_EQ(lossy({0xF0, 0x9F, 0x98, 0x80, 'z'}), std::string("\xF0\x9F\x98\x80z"));
}

TEST(adi_normalizes_paths_cleanly) {
    CHECK_EQ(detail::normalize_path("/adi//adi.pb"), std::string("/adi/adi.pb"));
    CHECK_EQ(detail::normalize_path("/adi/./sub/../adi.pb/"), std::string("/adi/adi.pb"));
    CHECK_EQ(detail::normalize_path("/"), std::string("/"));
    CHECK_EQ(detail::normalize_path("../.."), std::string("/"));
    CHECK_EQ(detail::normalize_path("adi"), std::string("/adi"));
}

TEST(adi_check_adi_messages) {
    detail::check_adi("x", 0);
    try {
        detail::check_adi("request Store OTP", -45032);
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("ADI request Store OTP: malformed provisioning payload (-45032)"));
    }
    try {
        detail::check_adi("erase Store provisioning", -1);
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("ADI erase Store provisioning: unexpected CoreADI error (-1)"));
    }
}

TEST(adi_state_directory_joins) {
    CHECK_EQ(adi_state_directory("/data/state"), std::string("/data/state/adi"));
    CHECK_EQ(adi_state_directory("/data/state/"), std::string("/data/state/adi"));
}

TEST(adi_vfs_flush_persists_files_and_prunes_stale_entries) {
    const std::string dir = test::temp_dir();
    const ShimEnvironment& env = ShimEnvironment::system();
    Vfs vfs = Vfs::load_from_disk(dir, env);
    vfs.insert_file("/adi/adi.pb", to_bytes("provisioned-state"), 0600, 100);

    const std::string disk_vfs = dir + "/vfs";
    stdfs::create_directories(disk_vfs);
    write_file(disk_vfs + "/adi.pb.999999.partial", view(std::string("in-flight")));
    write_file(disk_vfs + "/obsolete.bin", view(std::string("stale")));

    vfs.flush_to_disk(dir);

    CHECK_EQ(read_text(disk_vfs + "/adi.pb"), std::string("provisioned-state"));
    CHECK(stdfs::exists(disk_vfs + "/adi.pb.999999.partial"));
    CHECK(!stdfs::exists(disk_vfs + "/obsolete.bin"));
    struct stat st{};
    CHECK(::stat((disk_vfs + "/adi.pb").c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 0777, mode_t(0600));
    CHECK(::stat(disk_vfs.c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 0777, mode_t(0700));

    Vfs reloaded = Vfs::load_from_disk(dir, env);
    CHECK(reloaded.nodes.count("/adi/adi.pb") == 1);
    CHECK(reloaded.nodes.count("/adi/adi.pb.999999.partial") == 0);
    CHECK(reloaded.nodes.at("/adi/adi.pb").data == to_bytes("provisioned-state"));
    CHECK_EQ(reloaded.nodes.at("/adi/adi.pb").mode, uint32_t(0100600));
    CHECK_EQ(reloaded.nodes.at("/adi").mode, uint32_t(040700));
}

TEST(adi_device_id_create_and_reuse) {
    const std::string dir = test::temp_dir() + "/adi";
    DeterministicEnv det(42, 1);
    const std::string created = detail::load_or_create_device_id(dir, det.env);
    CHECK_EQ(created.size(), size_t(16));
    CHECK(std::all_of(created.begin(), created.end(), [](char c) { return std::isxdigit(c) && !std::isupper(c); }));
    CHECK_EQ(read_text(dir + "/device_id"), created);
    struct stat st{};
    CHECK(::stat((dir + "/device_id").c_str(), &st) == 0);
    CHECK_EQ(st.st_mode & 0777, mode_t(0600));
    CHECK_EQ(detail::load_or_create_device_id(dir, det.env), created);

    // Rust str::trim + to_ascii_lowercase.
    write_file(dir + "/device_id", view(std::string("\xC2\xA0 0123456789ABCDEF\r\n")));
    CHECK_EQ(detail::load_or_create_device_id(dir, det.env), std::string("0123456789abcdef"));

    write_file(dir + "/device_id", view(std::string("0123456789abcde")));
    try {
        detail::load_or_create_device_id(dir, det.env);
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(),
                 std::format("stored ADI device_id in {}/device_id is invalid; refusing to overwrite", dir));
    }

    // fs::read_to_string fails on invalid UTF-8 -> a new identifier replaces it.
    write_file(dir + "/device_id", Bytes{0xFF, 0xFE});
    const std::string replaced = detail::load_or_create_device_id(dir, det.env);
    CHECK_EQ(replaced.size(), size_t(16));
    CHECK_EQ(read_text(dir + "/device_id"), replaced);
    for (const auto& entry : stdfs::directory_iterator(dir)) CHECK(!entry.path().string().ends_with(".partial"));
}

// --- ELF --------------------------------------------------------------------------

TEST(adi_elf_rejects_non_elf_input) {
    CHECK_THROWS(ElfImage::open("bad", view(std::string("not an elf"))));
    try {
        ElfImage::open("bad", view(std::string(64, '\0')));
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("parse x86-64 ELF bad: not an ELF binary"));
    }
}

TEST(adi_elf_matches_rust_reference) {
    std::string actual = elf_dump("libCoreADI.so", bundle().core_adi, CORE_ADI_BASE);
    actual += elf_dump("libstoreservicescore.so", bundle().store_services_core, SSC_BASE);
    check_same_text(actual, read_text(test::data_path("adi/elf_reference.txt")), "ELF load");

    const ElfImage ssc = ElfImage::open("libstoreservicescore.so", bundle().store_services_core);
    try {
        ssc.export_address("nope", SSC_BASE);
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("libstoreservicescore.so does not export nope"));
    }
}

// --- machine (differential) ----------------------------------------------------------

TEST(adi_trace_empty_state_matches_rust) {
    const std::string actual =
        run_trace(42, 1750000000, "headers,start,start_small,start_empty,end,end_empty,sync,destroy,erase,headers",
                  "empty");
    check_same_text(actual, read_text(test::data_path("adi/trace_empty.txt")), "empty-state trace");
}

TEST(adi_trace_stored_state_matches_rust) {
    const std::string actual = run_trace(7, 1760000000, "headers,sync,start,erase,headers", "stored");
    check_same_text(actual, read_text(test::data_path("adi/trace_stored.txt")), "stored-state trace");
}

TEST(adi_trace_invalid_device_id_matches_rust) {
    const std::string actual = run_trace(1, 1750000000, "headers", "badid");
    check_same_text(actual, read_text(test::data_path("adi/trace_badid.txt")), "invalid device_id trace");
}

TEST(adi_pooled_engine_reuse_matches_rust) {
    // A pooled engine must present exactly the state of a new engine: every
    // shim call (arguments, heap/stack addresses, garbage registers), result
    // and on-disk byte must match the Rust reference on each reuse.
    const std::string empty_steps = "headers,start,start_small,start_empty,end,end_empty,sync,destroy,erase,headers";
    const std::string empty = read_text(test::data_path("adi/trace_empty.txt"));
    const std::string stored = read_text(test::data_path("adi/trace_stored.txt"));
    const std::string badid = read_text(test::data_path("adi/trace_badid.txt"));
    release_cached_engines();
    check_same_text(run_trace(42, 1750000000, empty_steps, "empty", 0), empty, "pooled trace #1 (new engine)");
    check_same_text(run_trace(7, 1760000000, "headers,sync,start,erase,headers", "stored", 1), stored,
                    "pooled trace #2 (reused)");
    check_same_text(run_trace(1, 1750000000, "headers", "badid", 1), badid, "pooled trace #3 (open error)");
    // Reuse from another thread (parallel downloads hand engines across workers).
    std::string threaded;
    std::exception_ptr failure;
    std::thread worker([&] {
        try {
            threaded = run_trace(42, 1750000000, empty_steps, "empty", 1);
        } catch (...) {
            failure = std::current_exception();
        }
    });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    check_same_text(threaded, empty, "pooled trace #4 (reused on another thread)");
    check_same_text(run_trace(7, 1760000000, "headers,sync,start,erase,headers", "stored", 1), stored,
                    "pooled trace #5 (reused)");
    release_cached_engines();
    check_same_text(run_trace(7, 1760000000, "headers,sync,start,erase,headers", "stored", 0), stored,
                    "pooled trace #6 (after release)");
    release_cached_engines();
}

// --- machine (system environment) -----------------------------------------------------

TEST(adi_machine_unprovisioned_headers_are_none) {
    const std::string state = test::temp_dir() + "/adi";
    using clock = std::chrono::steady_clock;
    for (int round = 0; round < 3; ++round) {
        const auto t0 = clock::now();
        auto machine = AdiMachine::open(state, bundle());
        const auto t1 = clock::now();
        CHECK(!machine->headers().has_value());
        const auto t2 = clock::now();
        std::printf("     open %.1f ms, headers %.2f ms\n",
                    std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count());
    }
    // Opening and querying never writes VFS state; only device_id exists.
    CHECK(stdfs::exists(state + "/device_id"));
    CHECK(!stdfs::exists(state + "/vfs"));
    // erase on an unprovisioned machine is accepted and flushes an empty VFS.
    auto machine = AdiMachine::open(state, bundle());
    machine->erase_provisioning();
    CHECK(stdfs::is_directory(state + "/vfs"));
    CHECK(stdfs::is_empty(state + "/vfs"));
    try {
        machine->start_provisioning(BytesView());
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("server provisioning challenge is empty"));
    }
}

TEST(adi_pooled_machine_open_and_headers) {
    const std::string state = test::temp_dir() + "/adi";
    using clock = std::chrono::steady_clock;
    release_cached_engines();
    for (int round = 0; round < 5; ++round) {
        const auto t0 = clock::now();
        auto machine = AdiMachine::open_pooled(state, shared_bundle());
        const auto t1 = clock::now();
        CHECK_EQ(machine->reused_engine(), round > 0);
        CHECK(!machine->headers().has_value());
        const auto t2 = clock::now();
        machine.reset();
        const auto t3 = clock::now();
        std::printf("     pooled open %.2f ms, headers %.2f ms, close %.2f ms\n",
                    std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count(),
                    std::chrono::duration<double, std::milli>(t3 - t2).count());
    }
    release_cached_engines();
}

TEST(adi_failed_guest_call_is_not_pooled) {
    // An engine stopped by a shim failure mid-call must never be reused.
    const std::string state = test::temp_dir() + "/adi";
    static DeterministicEnv* det = new DeterministicEnv(5, 1750000000);
    static bool fail_random = false;
    det->env.random = [](uint8_t* out, size_t size) {
        if (fail_random) bail("entropy unavailable");
        std::fill_n(out, size, uint8_t(7));
    };
    release_cached_engines();
    fail_random = true;
    try {
        AdiMachine::open_pooled(state + "-x", shared_bundle(), det->env);
        throw test::Failure{"expected error"};
    } catch (const Error& error) {
        // device_id generation fails before any guest call.
        CHECK_EQ(error.full(), std::string("generate ADI device_id: entropy unavailable"));
    }
    fail_random = false;
    { auto machine = AdiMachine::open_pooled(state, shared_bundle(), det->env); CHECK(!machine->reused_engine()); }
    {
        fail_random = true;  // arc4random inside load_library now fails in the guest hook
        try {
            AdiMachine::open_pooled(state, shared_bundle(), det->env);
            throw test::Failure{"expected error"};
        } catch (const Error& error) {
            CHECK_EQ(error.full(), std::string("read system randomness: entropy unavailable"));
        }
        fail_random = false;
    }
    auto machine = AdiMachine::open_pooled(state, shared_bundle(), det->env);
    CHECK(!machine->reused_engine());
    CHECK(!machine->headers().has_value());
    machine.reset();
    CHECK(AdiMachine::open_pooled(state, shared_bundle(), det->env)->reused_engine());
    release_cached_engines();
}

}  // namespace ipa::adi
