// Pinned Apple macOS 27.0.1 (26A434) framework images used by the SAP and
// StoreAgent guests (port of sap_assets.rs + its extraction pipeline:
// sap_archive, sap_remote, sap_aea, apfs, decmpfs/lzfse, sap_system_os,
// dyld_cache, dyld_export).
//
// Cache layout is shared with the previous Rust engine so existing installs
// keep their ~120 MB download:
//   <config().cache_dir>/ipatool/sap/apple-assets-macos-27-26A434-arm64-v1/
//     AppleMediaServices, commerce, CoreFP, CoreFP.icxs
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include "core/bytes.h"

namespace ipa::assets {

struct AssetSpec {
    const char* name;
    uint64_t size;
    const char* sha256;
};

// AppleMediaServices, commerce, CoreFP, CoreFP.icxs (sizes + SHA-256 pinned).
extern const std::array<AssetSpec, 4> kSapAssetSpecs;

struct SapAssetBundle {
    Bytes apple_media_services;
    Bytes commerce;
    Bytes core_fp;
    Bytes core_fp_icxs;

    // Validated cache, or download from Apple's restore image (HTTP ranges,
    // AEA/HPKE decryption, APFS, dyld shared cache export), verify SHA-256 and
    // atomically populate the cache. Serialized in-process. Honours cancellation.
    static std::shared_ptr<const SapAssetBundle> load_or_download();
    static SapAssetBundle load_cached();
    void validate() const;  // sizes + SHA-256, throws on mismatch
};

std::string sap_cache_directory();
// All four cached files present with the pinned sizes (no hashing; fast).
bool sap_cached_present();

// Bytes received from restore-image range requests in this process (progress).
uint64_t restore_fetched_bytes();

}  // namespace ipa::assets
