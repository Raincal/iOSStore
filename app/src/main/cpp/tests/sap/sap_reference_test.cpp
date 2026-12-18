// Differential tests against dumps of the Rust implementation (ipatool-rs) on
// the pinned Apple assets, plus guest runs on the real CoreFP/commerce images.
//
// tests/data/sap/rust_*.txt were produced by a scratch crate linked to
// ipatool-rs v0.3.6 (Image::open/segments/fixups/exports and
// SapImages::load into a recording memory with the real SapShims resolver).
#include <chrono>
#include <cstdio>
#include <map>
#include <thread>
#include <sstream>

#include "core/config.h"
#include "core/error.h"
#include "core/http.h"
#include "core/url.h"
#include "emu/unicorn_engine.h"
#include "platform/host/host_platform.h"
#include "sap/machimage.h"
#include "sap/sap_images.h"
#include "sap/sap_machine.h"
#include "sap/sap_protocol.h"
#include "sap/sap_shims.h"
#include "sap/sap_signer.h"
#include "sap/store_agent.h"
#include "sap/store_agent_runtime.h"
#include "tests/sap/sap_test_support.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::sap;
using namespace ipa::test::sap_support;

namespace {

constexpr const char* kCoreExports[] = {"_WIn9UJ86JKdV4dM", "_X46O5IeS",        "_YlCJ3lg",
                                        "_dku592fbFAj",     "_fdjkDSAFjklaf2s", "_lxpgvVMLd0S7uRl"};
constexpr const char* kAmsExports[] = {"_cp2g1b9ro", "_Mib5yocT", "_Fc3vhtJDvr", "_IPaI1oem5iL", "_jEHf8Xzsv8K"};
constexpr const char* kStoreAgentZeroAliases[] = {
    "_pthread_rwlock_rdlock", "_pthread_rwlock_rdlock$UNIX2003", "_pthread_mutex_init", "_pthread_mutex_destroy",
    "_pthread_rwlock_destroy",
};
const uint8_t kHardware[6] = {0x02, 0, 0, 0, 0, 1};

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream input(text);
    for (std::string line; std::getline(input, line);) lines.push_back(line);
    return lines;
}

void compare_with_fixture(const std::string& actual, const std::string& fixture) {
    Bytes expected_bytes = read_file(test::data_path(fixture));
    auto expected = lines_of(to_string(expected_bytes));
    auto got = lines_of(actual);
    size_t count = std::max(expected.size(), got.size());
    for (size_t i = 0; i < count; ++i) {
        std::string e = i < expected.size() ? expected[i] : "<missing>";
        std::string g = i < got.size() ? got[i] : "<missing>";
        if (e != g) {
            throw test::Failure{std::format("{} line {} differs\n  rust: {}\n  c++:  {}", fixture, i + 1, e, g)};
        }
    }
}

std::string describe(const char* name, BytesView bytes, std::span<const char* const> exports) {
    auto started = std::chrono::steady_clock::now();
    Image image = Image::open(name, bytes);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    std::fprintf(stderr, "  [timing] Image::open(%s) %lld ms\n", name, (long long)elapsed.count());
    std::string out = std::format("image {} base={:#x}\n", name, image.base());
    for (const auto& segment : image.segments()) {
        out += std::format("  segment {} addr={:#x} size={:#x} fileoff={:#x} filesize={:#x}\n", segment.name,
                           segment.address, segment.size, segment.file_offset, segment.file_size);
    }
    for (const auto& [start, end] : image.code_ranges()) out += std::format("  code {:#x}-{:#x}\n", start, end);
    out += std::format("  fixups {}\n", image.fixup_count());
    std::string digest;
    if (image.fixup_count() != 0) {
        Sha256 hasher;
        const auto& fixups = image.fixups();
        for (const auto& fixup : fixups.fixups) {
            uint8_t word[8];
            store_le64(word, fixup.file_offset);
            hasher.update(word, 8);
            if (!fixup.bind) {
                uint8_t tag = 0;
                hasher.update(&tag, 1);
                store_le64(word, fixup.target);
                hasher.update(word, 8);
            } else {
                uint8_t tag = 1;
                hasher.update(&tag, 1);
                const std::string& symbol = fixups.name(fixup);
                hasher.update(symbol.data(), symbol.size());
                uint8_t zero = 0;
                hasher.update(&zero, 1);
                store_le64(word, uint64_t(fixup.addend));
                hasher.update(word, 8);
            }
        }
        digest = hasher.hex();
    }
    out += std::format("  fixup_digest {} {}\n", image.fixup_count(), digest);
    for (const auto& region : image.mapped_regions())
        out += std::format("  region {:#x} {:#x}\n", region.address, region.size);
    for (const char* name_export : exports) {
        out += std::format("  export {} {:#x}\n", name_export, image.export_address(name_export, image.base()));
    }
    return out;
}

// Records maps and writes into host buffers (the scratch crate's Recorder).
struct RecordingMemory : Memory {
    std::vector<std::pair<uint64_t, Bytes>> maps;
    void map(uint64_t address, uint64_t size) override {
        for (const auto& [start, data] : maps) {
            if (address < start + data.size() && start < address + size) bailf("overlap at {:#x}", address);
        }
        maps.emplace_back(address, Bytes(size_t(size), 0));
    }
    void write(uint64_t address, BytesView bytes) override {
        for (auto& [start, data] : maps) {
            if (address >= start && address + bytes.size() <= start + data.size()) {
                std::memcpy(data.data() + (address - start), bytes.data(), bytes.size());
                return;
            }
        }
        bailf("write outside map at {:#x}", address);
    }
};

std::string load_dump(bool store_agent) {
    auto bundle = pinned_bundle();
    auto started = std::chrono::steady_clock::now();
    SapImages images = store_agent ? SapImages::open_store_agent(*bundle) : SapImages::open(*bundle);
    std::string out;
    SapEntrypoints entries = images.entrypoints();
    out += std::format("entries init={:#x} exchange={:#x} sign={:#x} teardown={:#x} dispose={:#x}\n",
                       entries.initialize, entries.exchange, entries.sign, entries.teardown, entries.dispose);
    for (const auto& [name, address] : images.core_exports()) out += std::format("core_export {} {:#x}\n", name, address);
    SapShims shims;
    shims.set_core_exports(images.core_exports());
    if (store_agent) shims.add_zero_aliases(kStoreAgentZeroAliases);
    RecordingMemory memory;
    std::vector<std::pair<std::string, uint64_t>> resolved;
    images.load(memory, [&](const std::string& name) {
        uint64_t address = shims.resolve(name);
        resolved.emplace_back(name, address);
        return address;
    });
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    std::fprintf(stderr, "  [timing] SapImages open+load (recording, %s) %lld ms\n",
                 store_agent ? "store agent" : "sap", (long long)elapsed.count());
    out += std::format("resolve_calls {}\n", resolved.size());
    Sha256 order;
    std::map<uint64_t, std::string> unique;
    for (const auto& [name, address] : resolved) {
        order.update(name.data(), name.size());
        uint8_t zero = 0;
        order.update(&zero, 1);
        uint8_t word[8];
        store_le64(word, address);
        order.update(word, 8);
        unique.emplace(address, name);
    }
    out += std::format("resolve_digest {}\n", order.hex());
    for (const auto& [address, name] : unique) out += std::format("shim {:#x} {}\n", address, name);
    for (const auto& [address, data] : memory.maps)
        out += std::format("map {:#x} {:#x} {}\n", address, data.size(), sha256_hex(data));
    return out;
}

#define REQUIRE_ASSETS()                                                                   \
    do {                                                                                   \
        if (!pinned_bundle()) {                                                            \
            std::fprintf(stderr, "  [skip] pinned SAP assets missing under build/test-cache\n"); \
            return;                                                                        \
        }                                                                                  \
    } while (0)

long long millis_since(std::chrono::steady_clock::time_point start) {
    return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
        .count();
}

}  // namespace

TEST(reference_image_parsing_matches_rust) {
    REQUIRE_ASSETS();
    auto bundle = pinned_bundle();
    std::string out;
    out += describe("CoreFP", bundle->core_fp, kCoreExports);
    out += describe("AppleMediaServices", bundle->apple_media_services, kAmsExports);
    out += describe("commerce", bundle->commerce, {});
    compare_with_fixture(out, "sap/rust_images.txt");
}

TEST(reference_sap_image_load_matches_rust_memory) {
    REQUIRE_ASSETS();
    compare_with_fixture(load_dump(false), "sap/rust_load_sap.txt");
}

TEST(reference_store_agent_image_load_matches_rust_memory) {
    REQUIRE_ASSETS();
    compare_with_fixture(load_dump(true), "sap/rust_load_store_agent.txt");
}

TEST(reference_sap_guest_initialize_and_setup_exchange) {
    REQUIRE_ASSETS();
    auto bundle = pinned_bundle();
    Bytes certificate =
        detail::parse_response(SapResponse{200, read_file(test::data_path("sap/setupCert.plist"))}, "sign-sap-setup-cert");
    for (int round = 0; round < 2; ++round) {
        auto started = std::chrono::steady_clock::now();
        auto guest = SapRuntimeGuest::open(*bundle);
        long long opened = millis_since(started);
        uint64_t context = guest->initialize(BytesView(kHardware, 6));
        long long initialized = millis_since(started);
        auto [request, state] = guest->exchange(200, BytesView(kHardware, 6), context, certificate);
        long long exchanged = millis_since(started);
        std::fprintf(stderr, "  [timing] round %d open %lld ms, initialize %lld ms, exchange %lld ms\n", round, opened,
                     initialized - opened, exchanged - initialized);
        // Rust: context=0xc00000000260 state=1 len=354 (output bytes depend on
        // arc4random/gettimeofday; the 10-byte header is fixed).
        CHECK_EQ(context, uint64_t(0xc00000000260ULL));
        CHECK_EQ(state, uint32_t(1));
        CHECK_EQ(request.size(), size_t(354));
        CHECK_EQ(hex_lower(BytesView(request.data(), 10)), std::string("01084a743fd1933b6390"));
        // Signing before setup completes is refused by the guest, not by us.
        guest->teardown(context);
        guest->close();
    }
}

TEST(reference_store_agent_global_context_and_kbsync) {
    REQUIRE_ASSETS();
    auto bundle = pinned_bundle();
    const uint64_t dsids[] = {1, 1, 0x123456789aULL};
    for (int round = 0; round < 3; ++round) {
        auto started = std::chrono::steady_clock::now();
        Bytes blob = create_kbsync(*bundle, BytesView(kHardware, 6), dsids[round]);
        std::fprintf(stderr, "  [timing] create_kbsync round %d: %lld ms\n", round, millis_since(started));
        // Rust: 212 bytes starting 00 04 00 03 (remaining bytes are randomized).
        CHECK_EQ(blob.size(), size_t(212));
        CHECK_EQ(hex_lower(BytesView(blob.data(), 4)), std::string("00040003"));
    }
}

TEST(reference_store_agent_rejects_zero_dsid_and_contexts) {
    REQUIRE_ASSETS();
    auto bundle = pinned_bundle();
    try {
        create_kbsync(*bundle, BytesView(kHardware, 6), 0);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("KBSync requires a nonzero account DSID"));
    }
    auto started = std::chrono::steady_clock::now();
    auto guest = SapRuntimeGuest::open_store_agent_runtime(*bundle);
    long long opened = millis_since(started);
    uint32_t context = initialize_global(*guest, BytesView(kHardware, 6));
    long long initialized = millis_since(started);
    CHECK(context != 0);
    CHECK_THROWS(generate_kbsync(*guest, 0, 1));
    Bytes blob = generate_kbsync(*guest, context, 7);
    long long generated = millis_since(started);
    CHECK_EQ(blob.size(), size_t(212));
    close_global(*guest, context);
    std::fprintf(stderr, "  [timing] store agent open %lld ms, global init %lld ms, kbsync %lld ms, close %lld ms\n",
                 opened, initialized - opened, generated - initialized, millis_since(started) - generated);
    close_global(*guest, 0);
    guest->close();
}

// Each guest owns its Unicorn engine: parallel downloads run several at once.
TEST(reference_parallel_guests_are_independent) {
    REQUIRE_ASSETS();
    auto bundle = pinned_bundle();
    Bytes certificate =
        detail::parse_response(SapResponse{200, read_file(test::data_path("sap/setupCert.plist"))}, "sign-sap-setup-cert");
    constexpr int kThreads = 4;
    std::vector<std::string> failures(kThreads);
    std::vector<size_t> sizes(kThreads);
    auto started = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (int index = 0; index < kThreads; ++index) {
        threads.emplace_back([&, index] {
            try {
                if (index % 2 == 0) {
                    sizes[size_t(index)] = create_kbsync(*bundle, BytesView(kHardware, 6), uint64_t(index + 1)).size();
                } else {
                    auto guest = SapRuntimeGuest::open(*bundle);
                    uint64_t context = guest->initialize(BytesView(kHardware, 6));
                    auto [request, state] = guest->exchange(200, BytesView(kHardware, 6), context, certificate);
                    sizes[size_t(index)] = state == 1 ? request.size() : 0;
                    guest->teardown(context);
                    guest->close();
                }
            } catch (const Error& error) {
                failures[size_t(index)] = error.full();
            }
        });
    }
    for (auto& thread : threads) thread.join();
    std::fprintf(stderr, "  [timing] %d parallel guests %lld ms\n", kThreads, millis_since(started));
    for (int index = 0; index < kThreads; ++index) {
        CHECK_EQ(failures[size_t(index)], std::string());
        CHECK_EQ(sizes[size_t(index)], size_t(index % 2 == 0 ? 212 : 354));
    }
}

TEST(network_signer_opens_against_apple_and_signs) {
    if (!env_enabled("IPA_NETWORK_TESTS")) {
        std::fprintf(stderr, "  [skip] set IPA_NETWORK_TESTS=1\n");
        return;
    }
    ipa::host::ensure_curl_client();
    set_config(EngineConfig{.state_dir = test::temp_dir(), .cache_dir = test_cache_root()});
    // Values from GET https://init.itunes.apple.com/bag.xml?ix=6&guid=<hex>
    // (store_login.rs sap_config + auth.rs config_from_bag).
    SapConfig config;
    config.auth_endpoint = Url::parse("https://auth.itunes.apple.com/auth/v1/native");
    config.amd_finish_url = Url::parse("https://auth.itunes.apple.com/auth/v1/otp/1.5/finish");
    config.setup_url = Url::parse("https://fpinit.itunes.apple.com/v1/signSapSetup/legacy");
    config.certificate_url = Url::parse("https://s.mzstatic.com/sap/setupCert.plist");
    config.version = 200;
    Bytes hardware(6);
    arc4random_buf(hardware.data(), hardware.size());
    hardware[0] = uint8_t((hardware[0] & 0xfe) | 0x02);  // locally administered unicast MAC
    for (int round = 0; round < 2; ++round) {
        auto started = std::chrono::steady_clock::now();
        auto signer = Signer::open(config, hardware);
        long long opened = millis_since(started);
        Bytes signature = signer->sign(view(std::string("ipadownload-environment-check")));
        long long signed_ms = millis_since(started) - opened;
        std::fprintf(stderr, "  [timing] Signer::open %lld ms, sign %lld ms, signature %zu bytes\n", opened, signed_ms,
                     signature.size());
        CHECK(!signature.empty());
        Bytes second = signer->sign(view(std::string("another message")));
        CHECK(!second.empty());
        signer->close();
        signer->close();
        CHECK_THROWS(signer->sign(view(std::string("closed"))));
    }
}
