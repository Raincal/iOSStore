// Prepare the pinned CoreFP, AppleMediaServices and commerce images for the
// SAP and StoreAgent guests (port of ipatool-rs sap_images.rs).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "assets/sap_assets.h"
#include "sap/machimage.h"

namespace ipa::sap {

constexpr uint64_t kCoreFpBase = 0x0000'1000'0000'0000;
constexpr uint64_t kStoreAgentBase = 0x0000'1000'c000'0000;

struct SapEntrypoints {
    uint64_t initialize = 0;
    uint64_t exchange = 0;
    uint64_t sign = 0;
    uint64_t teardown = 0;
    uint64_t dispose = 0;
};

class SapImages {
public:
    // The images keep views of `bundle`, which must outlive the SapImages.
    static SapImages open(const assets::SapAssetBundle& bundle);
    static SapImages open_store_agent(const assets::SapAssetBundle& bundle);

    // CoreFP exports (name, guest address) in their pinned order.
    std::vector<std::pair<std::string, uint64_t>> core_exports() const;
    SapEntrypoints entrypoints() const;
    // Resolve remaining imports through the guest shim registry, then map all
    // pinned images and shared-cache compatibility addresses.
    void load(Memory& memory, const SymbolResolver& resolve_shim);

private:
    SapImages(Image core_fp, Image apple_media_services)
        : core_fp_(std::move(core_fp)), apple_media_services_(std::move(apple_media_services)) {}
    uint64_t exported(std::string_view name) const;

    Image core_fp_;
    Image apple_media_services_;
    std::optional<Image> commerce_;
    std::vector<std::pair<std::string, uint64_t>> exports_;
};

}  // namespace ipa::sap
