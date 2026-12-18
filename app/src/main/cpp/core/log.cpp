#include "core/log.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

namespace ipa::log {

bool debug_enabled() {
    static const bool enabled = [] {
        const char* value = std::getenv("IPA_ENGINE_DEBUG");
        return value && *value && *value != '0';
    }();
    return enabled;
}

void write(Level level, std::string_view message) {
#if defined(__ANDROID__)
    int priority = level == Level::Debug  ? ANDROID_LOG_DEBUG
                   : level == Level::Info ? ANDROID_LOG_INFO
                   : level == Level::Warn ? ANDROID_LOG_WARN
                                          : ANDROID_LOG_ERROR;
    std::string text(message);
    __android_log_write(priority, "IpaEngine", text.c_str());
#else
    const char* name = level == Level::Debug  ? "debug"
                       : level == Level::Info ? "info"
                       : level == Level::Warn ? "warn"
                                              : "error";
    std::fprintf(stderr, "[ipaengine %s] %.*s\n", name, int(message.size()), message.data());
#endif
}

}  // namespace ipa::log
