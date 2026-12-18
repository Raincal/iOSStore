// Pinned asset specs, cache layout, cache validation and the in-process memo.
// Uses copies of the reference assets in build/test-cache (read-only) when present.

#include "assets/adi_assets.h"
#include "assets/asset_cache.h"
#include "assets/sap_assets.h"
#include "assets/sap_remote.h"
#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::assets;

namespace {

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

std::string use_temp_cache() {
    EngineConfig config;
    config.state_dir = ipa::test::temp_dir();
    config.cache_dir = ipa::test::temp_dir();
    config.hardware_mac = "AABBCCDDEEFF";
    config.passphrase = "0123456789abcdef0123";
    set_config(config);
    return config.cache_dir;
}

const std::string kReferenceRoot = "build/test-cache/ipatool";

// Copies <reference>/<sub>/<names> into <cache>/ipatool/<sub>; false when absent.
template <size_t N>
bool copy_reference(const std::string& sub, const std::array<AssetSpec, N>& specs,
                    const std::string& destination) {
    const std::string source = ipa::test::repo_path(kReferenceRoot + "/" + sub);
    for (const AssetSpec& spec : specs)
        if (!fs::exists(source + "/" + spec.name)) return false;
    fs::create_dir_all(destination);
    for (const AssetSpec& spec : specs)
        fs::write_file(destination + "/" + spec.name, fs::read_file(source + "/" + spec.name));
    return true;
}

// Replaces a cached file (new inode, same size) with one corrupted byte.
void corrupt(const std::string& path) {
    Bytes data = fs::read_file(path);
    data[data.size() / 2] ^= 0x01;
    fs::write_file(path + ".new", data);
    fs::rename(path + ".new", path);
}

}  // namespace

TEST(asset_specs_and_cache_paths_match_rust) {
    use_temp_cache();
    CHECK(sap_cache_directory().ends_with("/ipatool/sap/apple-assets-macos-27-26A434-arm64-v1"));
    CHECK(adi_cache_directory().ends_with("/ipatool/adi/apple-adi-android-4.9.6-x86_64-v1"));
    CHECK_EQ(std::string(kSapAssetSpecs[0].name), std::string("AppleMediaServices"));
    CHECK_EQ(kSapAssetSpecs[0].size, uint64_t(14813888));
    CHECK_EQ(std::string(kSapAssetSpecs[2].sha256),
             std::string("2c30fa2b5f695fd66c0360dce72f54757d03ddb7107549715c12cb359a003b46"));
    CHECK_EQ(std::string(kSapAssetSpecs[3].name), std::string("CoreFP.icxs"));
    CHECK_EQ(std::string(kAdiAssetSpecs[0].name), std::string("libCoreADI.so"));
    CHECK_EQ(kAdiAssetSpecs[1].size, uint64_t(2391768));
    CHECK(!sap_cached_present());
    CHECK(!adi_cached_present());
}

TEST(cache_file_reader_rejects_wrong_length) {
    std::string path = ipa::test::temp_dir() + "/asset";
    fs::write_file(path, to_bytes(std::string_view("four")));
    CHECK_EQ(to_string(detail::read_cache_file(path, 4)), std::string("four"));
    CHECK_EQ(error_text([&] { detail::read_cache_file(path, 8); }),
             std::string("cached asset has size 4, expected 8"));
    CHECK(error_text([&] { detail::read_cache_file(path + ".missing", 4); })
              .starts_with("inspect cached asset "));
}

TEST(bundles_reject_wrong_sizes_and_digests) {
    SapAssetBundle sap;
    CHECK_EQ(error_text([&] { sap.validate(); }),
             std::string("apple SAP asset AppleMediaServices has size 0, expected 14813888"));
    AdiAssetBundle adi;
    adi.core_adi = Bytes(kAdiAssetSpecs[0].size, 0);
    CHECK_EQ(error_text([&] { adi.validate(); }),
             std::string("apple ADI asset libCoreADI.so failed integrity verification"));
    use_temp_cache();
    CHECK(error_text([] { SapAssetBundle::load_cached(); })
              .starts_with("read cached Apple SAP asset AppleMediaServices: inspect cached asset"));
    CHECK(error_text([] { AdiAssetBundle::load_cached(); })
              .starts_with("inspect cached ADI asset "));
}

TEST(sap_cache_loads_once_and_detects_replaced_files) {
    use_temp_cache();
    if (!copy_reference("sap/apple-assets-macos-27-26A434-arm64-v1", kSapAssetSpecs,
                        sap_cache_directory())) {
        std::printf("     (skipped: no reference SAP assets in build/test-cache)\n");
        return;
    }
    CHECK(sap_cached_present());
    const uint64_t fetched = restore_fetched_bytes();
    auto first = SapAssetBundle::load_or_download();
    auto second = SapAssetBundle::load_or_download();
    CHECK(first.get() == second.get());  // live bundle reused, no second read/hash
    CHECK_EQ(restore_fetched_bytes(), fetched);
    CHECK_EQ(crypto::sha256_hex(first->core_fp), std::string(kSapAssetSpecs[2].sha256));
    // After release, a trusted re-read of the unchanged files.
    Bytes core_fp = first->core_fp;
    first.reset();
    second.reset();
    auto third = SapAssetBundle::load_or_download();
    CHECK(third->core_fp == core_fp);
    CHECK(SapAssetBundle::load_cached().commerce == third->commerce);
    third.reset();
    // A replaced file is validated again.
    corrupt(sap_cache_directory() + "/CoreFP.icxs");
    CHECK_EQ(error_text([] { SapAssetBundle::load_cached(); }),
             std::string("apple SAP asset CoreFP.icxs failed integrity verification"));
    CHECK(sap_cached_present());  // size-only check, like the Rust engine
}

TEST(adi_cache_loads_once_and_detects_replaced_files) {
    use_temp_cache();
    if (!copy_reference("adi/apple-adi-android-4.9.6-x86_64-v1", kAdiAssetSpecs,
                        adi_cache_directory())) {
        std::printf("     (skipped: no reference ADI assets in build/test-cache)\n");
        return;
    }
    CHECK(adi_cached_present());
    auto first = AdiAssetBundle::load_or_download();
    auto second = AdiAssetBundle::load_or_download();
    CHECK(first.get() == second.get());
    first->validate();
    first.reset();
    second.reset();
    CHECK(AdiAssetBundle::load_cached().store_services_core.size() == kAdiAssetSpecs[1].size);
    corrupt(adi_cache_directory() + "/libCoreADI.so");
    CHECK_EQ(error_text([] { AdiAssetBundle::load_cached(); }),
             std::string("apple ADI asset libCoreADI.so failed integrity verification"));
}
