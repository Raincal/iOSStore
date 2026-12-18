#include "sap/sap_images.h"

#include <array>

#include "core/error.h"
#include "sap/sap_prelinked.h"

namespace ipa::sap {
namespace {

constexpr std::array<const char*, 6> kCoreExports = {
    "_WIn9UJ86JKdV4dM", "_X46O5IeS", "_YlCJ3lg", "_dku592fbFAj", "_fdjkDSAFjklaf2s", "_lxpgvVMLd0S7uRl",
};
constexpr std::array<const char*, 5> kAmsExports = {
    "_cp2g1b9ro", "_Mib5yocT", "_Fc3vhtJDvr", "_IPaI1oem5iL", "_jEHf8Xzsv8K",
};

}  // namespace

SapImages SapImages::open(const assets::SapAssetBundle& bundle) {
    Image core_fp = with_context("open CoreFP", [&] { return Image::open("CoreFP", bundle.core_fp); });
    Image apple_media_services = with_context(
        "open AppleMediaServices", [&] { return Image::open("AppleMediaServices", bundle.apple_media_services); });
    SapImages images(std::move(core_fp), std::move(apple_media_services));
    images.exports_.reserve(kCoreExports.size() + kAmsExports.size());
    for (const char* name : kCoreExports)
        images.exports_.emplace_back(name, images.core_fp_.export_address(name, kCoreFpBase));
    for (const char* name : kAmsExports) {
        images.exports_.emplace_back(
            name, images.apple_media_services_.export_address(name, images.apple_media_services_.base()));
    }
    return images;
}

SapImages SapImages::open_store_agent(const assets::SapAssetBundle& bundle) {
    SapImages images = open(bundle);
    images.commerce_.emplace(with_context("open commerce", [&] { return Image::open("commerce", bundle.commerce); }));
    return images;
}

uint64_t SapImages::exported(std::string_view name) const {
    for (const auto& [export_name, address] : exports_) {
        if (export_name == name) return address;
    }
    bail("missing SAP image export");
}

std::vector<std::pair<std::string, uint64_t>> SapImages::core_exports() const {
    std::vector<std::pair<std::string, uint64_t>> result;
    for (const char* name : kCoreExports) result.emplace_back(name, exported(name));
    return result;
}

SapEntrypoints SapImages::entrypoints() const {
    return SapEntrypoints{
        .initialize = exported(kAmsExports[0]),
        .exchange = exported(kAmsExports[1]),
        .sign = exported(kAmsExports[2]),
        .teardown = exported(kAmsExports[3]),
        .dispose = exported(kAmsExports[4]),
    };
}

void SapImages::load(Memory& memory, const SymbolResolver& resolve_shim) {
    SymbolResolver resolve = [&](const std::string& name) -> uint64_t {
        for (const auto& [export_name, address] : exports_) {
            if (export_name == name) return address;
        }
        return resolve_shim(name);
    };
    with_context("install AppleMediaServices shared-cache addresses",
                 [&] { prelinked::install(memory, resolve); });
    with_context("relocate CoreFP", [&] { core_fp_.relocate(kCoreFpBase, resolve); });
    with_context("load CoreFP", [&] { core_fp_.load(memory); });
    std::vector<std::pair<uint64_t, std::string>> external;
    external.reserve(prelinked::kFunctions.size());
    for (const auto& [address, name] : prelinked::kFunctions) external.emplace_back(address, name);
    with_context("prepare AppleMediaServices",
                 [&] { apple_media_services_.prepare_prelinked(external, resolve); });
    with_context("load AppleMediaServices", [&] { apple_media_services_.load(memory); });
    if (commerce_) {
        with_context("relocate commerce", [&] { commerce_->relocate(kStoreAgentBase, resolve); });
        with_context("load commerce", [&] { commerce_->load(memory); });
    }
}

}  // namespace ipa::sap
