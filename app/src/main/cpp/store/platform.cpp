#include "store/platform.h"

#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"

namespace ipa::store {

const char* platform_name(Platform platform) {
    switch (platform) {
        case Platform::Unknown: return "unknown";
        case Platform::Iphone: return "iphone";
        case Platform::Ipad: return "ipad";
        case Platform::Appletv: return "appletv";
        case Platform::Watchos: return "watchos";
        case Platform::Visionos: return "visionos";
        case Platform::Macos: return "macos";
    }
    return "unknown";
}

std::optional<Platform> platform_from_name(std::string_view name) {
    for (Platform platform : {Platform::Unknown, Platform::Iphone, Platform::Ipad, Platform::Appletv,
                              Platform::Watchos, Platform::Visionos, Platform::Macos}) {
        if (name == platform_name(platform)) return platform;
    }
    return std::nullopt;
}

std::optional<Platform> parse_platform(std::string_view value) {
    std::string lower = str::lower(value);
    if (lower.empty()) return std::nullopt;
    if (lower == "iphone" || lower == "ios") return Platform::Iphone;
    if (lower == "ipad" || lower == "ipados") return Platform::Ipad;
    if (lower == "appletv" || lower == "apple-tv" || lower == "tvos") return Platform::Appletv;
    if (lower == "watch" || lower == "watchos" || lower == "applewatch" || lower == "apple-watch")
        return Platform::Watchos;
    if (lower == "vision" || lower == "visionos" || lower == "visionpro" || lower == "xros" ||
        lower == "realitydevice")
        return Platform::Visionos;
    if (lower == "mac" || lower == "macos" || lower == "osx") return Platform::Macos;
    bail(ipa::fmt("invalid platform \"{}\"", value));
}

const char* search_entity(Platform platform) {
    switch (platform) {
        case Platform::Unknown:
        case Platform::Iphone: return "software";
        case Platform::Ipad: return "iPadSoftware";
        case Platform::Appletv: return "software,tvSoftware";
        case Platform::Watchos: return "software,watchSoftware";
        case Platform::Visionos: return "xrosSoftware";
        case Platform::Macos: return "macSoftware";
    }
    return "software";
}

const char* lookup_entity(Platform platform) {
    switch (platform) {
        case Platform::Unknown:
        case Platform::Iphone: return "software";
        case Platform::Ipad: return "iPadSoftware";
        case Platform::Appletv: return "tvSoftware";
        case Platform::Watchos: return "watchSoftware";
        case Platform::Visionos: return "xrosSoftware";
        case Platform::Macos: return "macSoftware";
    }
    return "software";
}

const char* search_entity_for(std::optional<Platform> platform) {
    return platform ? search_entity(*platform) : "software,iPadSoftware";
}

const char* lookup_entity_for(std::optional<Platform> platform) {
    return platform ? lookup_entity(*platform) : "software,iPadSoftware";
}

}  // namespace ipa::store
