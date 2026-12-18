// Store platforms (platform.rs).
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace ipa::store {

enum class Platform { Unknown, Iphone, Ipad, Appletv, Watchos, Visionos, Macos };

// serde rename_all = "lowercase" names ("iphone", ...).
const char* platform_name(Platform platform);
// Deserialization of the lowercase serde names; nullopt for anything else.
std::optional<Platform> platform_from_name(std::string_view name);
// Platform::parse aliases ("ios", "xros", ...); "" -> nullopt; throws on unknown.
std::optional<Platform> parse_platform(std::string_view value);

const char* search_entity(Platform platform);
const char* lookup_entity(Platform platform);
const char* search_entity_for(std::optional<Platform> platform);
const char* lookup_entity_for(std::optional<Platform> platform);

}  // namespace ipa::store
