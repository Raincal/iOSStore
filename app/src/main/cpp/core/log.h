// Logging to logcat (tag "IpaEngine") on Android, stderr on hosts.
// Never log secrets (passwords, tokens, cookies, keys, signed URLs).
#pragma once

#include <string>
#include <string_view>

#include "core/fmt.h"

namespace ipa::log {

enum class Level { Debug, Info, Warn, Error };
void write(Level level, std::string_view message);
bool debug_enabled();

template <typename... Args>
void debug(FormatStr<Args...> pattern, const Args&... args) {
    if (debug_enabled()) write(Level::Debug, fmt(pattern, args...));
}
template <typename... Args>
void info(FormatStr<Args...> pattern, const Args&... args) {
    write(Level::Info, fmt(pattern, args...));
}
template <typename... Args>
void warn(FormatStr<Args...> pattern, const Args&... args) {
    write(Level::Warn, fmt(pattern, args...));
}
template <typename... Args>
void error(FormatStr<Args...> pattern, const Args&... args) {
    write(Level::Error, fmt(pattern, args...));
}

}  // namespace ipa::log
