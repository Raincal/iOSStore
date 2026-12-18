// Opt-in end-to-end download of the pinned Apple assets (IPA_NETWORK_TESTS=1).
// Uses a fresh temporary cache directory (never build/test-cache).

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

#include "assets/adi_assets.h"
#include "assets/sap_assets.h"
#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/http.h"
#include "core/operation.h"
#include "platform/host/host_platform.h"
#include "tests/test.h"

namespace {

// Current / peak resident memory in MB (diagnostics for the phone budget).
std::pair<double, double> resident_mb() {
#if defined(__APPLE__)
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) ==
        KERN_SUCCESS)
        return {double(info.phys_footprint) / 1e6, double(info.ledger_phys_footprint_peak) / 1e6};
#endif
    return {0, 0};
}

bool network_enabled() {
    const char* value = std::getenv("IPA_NETWORK_TESTS");
    return value && std::string(value) == "1";
}

void use_temp_cache(const std::string& cache) {
    ipa::EngineConfig config;
    config.state_dir = cache + "/state";
    config.cache_dir = cache;
    config.hardware_mac = "AABBCCDDEEFF";
    config.passphrase = "0123456789abcdef0123";
    ipa::fs::create_dir_all(config.state_dir);
    ipa::set_config(config);
    ipa::host::ensure_curl_client();
}

}  // namespace

TEST(network_sap_assets_download_matches_pinned_digests) {
    if (!network_enabled()) {
        std::printf("     (skipped: set IPA_NETWORK_TESTS=1)\n");
        return;
    }
    const std::string cache = ipa::test::temp_dir();
    use_temp_cache(cache);
    CHECK(!ipa::assets::sap_cached_present());

    uint64_t last_completed = 0;
    int progress_events = 0;
    ipa::op::Operation operation([&](const ipa::op::Progress& progress) {
        if (progress.stage == ipa::op::Stage::Preparing) {
            ++progress_events;
            last_completed = progress.completed;
        }
    });
    const uint64_t fetched_before = ipa::assets::restore_fetched_bytes();
    const uint64_t http_before = ipa::http::bytes_received();
    auto started = std::chrono::steady_clock::now();
    std::atomic<bool> done{false};
    std::thread reporter([&] {
        while (!done) {
            std::this_thread::sleep_for(std::chrono::seconds(10));
            if (done) break;
            auto [footprint, peak] = resident_mb();
            std::printf("     ... %.1f MB fetched, footprint %.0f MB (peak %.0f MB)\n",
                        double(ipa::assets::restore_fetched_bytes() - fetched_before) / 1e6,
                        footprint, peak);
            std::fflush(stdout);
        }
    });
    std::shared_ptr<const ipa::assets::SapAssetBundle> bundle;
    try {
        bundle = operation.run([] { return ipa::assets::SapAssetBundle::load_or_download(); });
    } catch (...) {
        done = true;
        reporter.join();
        throw;
    }
    done = true;
    reporter.join();
    double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const uint64_t fetched = ipa::assets::restore_fetched_bytes() - fetched_before;
    std::printf("     SAP download: %.1f s, %.1f MB range traffic (%.1f MB HTTP total), "
                "peak footprint %.0f MB\n",
                seconds, double(fetched) / 1e6,
                double(ipa::http::bytes_received() - http_before) / 1e6, resident_mb().second);
    CHECK_EQ(last_completed, uint64_t(4));
    CHECK(progress_events >= 5);
    bundle->validate();
    CHECK(ipa::assets::sap_cached_present());

    // Files written to the temporary cache are byte-identical to the reference copies.
    const std::string reference =
        ipa::test::repo_path("build/test-cache/ipatool/sap/apple-assets-macos-27-26A434-arm64-v1");
    for (const auto& spec : ipa::assets::kSapAssetSpecs) {
        auto written = ipa::fs::read_file(ipa::assets::sap_cache_directory() + "/" + spec.name);
        CHECK_EQ(ipa::crypto::sha256_hex(written), std::string(spec.sha256));
        if (ipa::fs::exists(reference + "/" + spec.name))
            CHECK(written == ipa::fs::read_file(reference + "/" + spec.name));
    }
    // A second call is served from memory / the cache without network traffic.
    const uint64_t fetched_after = ipa::assets::restore_fetched_bytes();
    auto again = ipa::assets::SapAssetBundle::load_or_download();
    CHECK_EQ(ipa::assets::restore_fetched_bytes(), fetched_after);
    CHECK(again->core_fp == bundle->core_fp);
}

TEST(network_adi_assets_download_matches_pinned_digests) {
    if (!network_enabled()) {
        std::printf("     (skipped: set IPA_NETWORK_TESTS=1)\n");
        return;
    }
    const std::string cache = ipa::test::temp_dir();
    use_temp_cache(cache);
    CHECK(!ipa::assets::adi_cached_present());
    const uint64_t fetched_before = ipa::assets::restore_fetched_bytes();
    auto started = std::chrono::steady_clock::now();
    ipa::op::Operation operation;
    auto bundle =
        operation.run([] { return ipa::assets::AdiAssetBundle::load_or_download(); });
    double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("     ADI download: %.1f s, %.2f MB range traffic\n", seconds,
                double(ipa::assets::restore_fetched_bytes() - fetched_before) / 1e6);
    bundle->validate();
    CHECK(ipa::assets::adi_cached_present());
    auto cached = ipa::assets::AdiAssetBundle::load_cached();
    CHECK(cached.core_adi == bundle->core_adi);
    CHECK(cached.store_services_core == bundle->store_services_core);
}

TEST(network_sap_download_cancels_promptly) {
    if (!network_enabled()) {
        std::printf("     (skipped: set IPA_NETWORK_TESTS=1)\n");
        return;
    }
    const std::string cache = ipa::test::temp_dir();
    use_temp_cache(cache);
    auto operation = std::make_shared<ipa::op::Operation>();
    std::thread canceller([operation] {
        std::this_thread::sleep_for(std::chrono::seconds(8));
        operation->cancel();
    });
    auto started = std::chrono::steady_clock::now();
    bool cancelled = false;
    try {
        operation->run([] { return ipa::assets::SapAssetBundle::load_or_download(); });
    } catch (const ipa::Error& error) {
        cancelled = ipa::op::is_cancellation(error);
        if (!cancelled) std::printf("     unexpected error: %s\n", error.full().c_str());
    }
    canceller.join();
    double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    std::printf("     cancelled after %.1f s\n", seconds);
    CHECK(cancelled);
    CHECK(seconds < 8 + 5);
    CHECK(!ipa::assets::sap_cached_present());
}
