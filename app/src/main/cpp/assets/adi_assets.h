// Apple's x86-64 Android CoreADI libraries from the official Apple Music APK
// (port of adi/assets.rs): libCoreADI.so + libstoreservicescore.so, fetched with
// HTTP range reads of only those ZIP members (fallback: full archive), pinned
// by size + SHA-256 and cached at
//   <config().cache_dir>/ipatool/adi/apple-adi-android-4.9.6-x86_64-v1/
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "assets/sap_assets.h"
#include "core/bytes.h"

namespace ipa::assets {

extern const std::array<AssetSpec, 2> kAdiAssetSpecs;  // libCoreADI.so, libstoreservicescore.so

struct AdiAssetBundle {
    Bytes core_adi;
    Bytes store_services_core;

    static std::shared_ptr<const AdiAssetBundle> load_or_download();
    static AdiAssetBundle load_cached();
    void validate() const;
};

std::string adi_cache_directory();
bool adi_cached_present();

}  // namespace ipa::assets
