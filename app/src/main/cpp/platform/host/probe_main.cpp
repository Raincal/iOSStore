// ipaengine-probe: drive the engine's JSON API from the command line on a host.
//
//   ipaengine-probe --state DIR --cache DIR [--mac 02:..] [--passphrase P] METHOD [ARGS_JSON]
//
// Progress events go to stderr, the result envelope to stdout. SIGINT cancels.
// The Android build (-DIPA_ANDROID_PROBE=ON) has no HTTP client: offline
// methods only (environmentStatus, inspectIpa, decrypt, authorization*).
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "core/json.h"
#include "engine/engine.h"
#if !defined(__ANDROID__)
#include "platform/host/host_platform.h"
#endif

namespace {
volatile std::sig_atomic_t g_interrupted = 0;
void on_signal(int) { g_interrupted = 1; }
}  // namespace

int main(int argc, char** argv) {
    std::string state, cache, mac = "02:11:22:33:44:55", passphrase = "ipaengine-probe-passphrase";
    std::string method, args = "{}";
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::fprintf(stderr, "missing value for %s\n", arg.c_str());
                std::exit(2);
            }
            return argv[++i];
        };
        if (arg == "--state") state = value();
        else if (arg == "--cache") cache = value();
        else if (arg == "--mac") mac = value();
        else if (arg == "--passphrase") passphrase = value();
        else if (method.empty()) method = arg;
        else args = arg;
    }
    if (state.empty() || cache.empty() || method.empty()) {
        std::fprintf(stderr, "usage: %s --state DIR --cache DIR [--mac MAC] [--passphrase P] METHOD [ARGS_JSON]\n",
                     argv[0]);
        return 2;
    }
#if !defined(__ANDROID__)
    ipa::host::ensure_curl_client();
#endif
    ipa::Json config = ipa::Json::object(
        {{"stateDir", state}, {"cacheDir", cache}, {"hardwareMac", mac}, {"passphrase", passphrase}});
    std::string init = ipa::engine::init(config.dump());
    if (init.find("\"ok\":true") == std::string::npos) {
        std::printf("%s\n", init.c_str());
        return 1;
    }
    std::signal(SIGINT, on_signal);
    constexpr int64_t kOperation = 1;
    std::thread watcher([] {
        while (true) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (g_interrupted) {
                ipa::engine::cancel(kOperation);
                return;
            }
        }
    });
    watcher.detach();
    std::string result = ipa::engine::call(method, args, kOperation, [](const ipa::Json& event) {
        std::fprintf(stderr, "%s\n", event.dump().c_str());
    });
    std::printf("%s\n", result.c_str());
    return result.find("\"ok\":true") == std::string::npos ? 1 : 0;
}
