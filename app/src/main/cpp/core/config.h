// Process-wide engine configuration, installed by engine init from the host's
// JSON ({"stateDir","cacheDir","hardwareMac","passphrase"}).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>

namespace ipa {

struct EngineConfig {
    std::string state_dir;      // private state: account, kbsync-v1, cookies, adi/, fairplay/
    std::string cache_dir;      // durable cache root: <cache>/ipatool/{sap,adi}/...
    std::string hardware_mac;   // "AABBCCDDEEFF" or "aa:bb:cc:dd:ee:ff" (Store GUID source)
    std::string passphrase;     // high-entropy credential secret (>= 16 chars; see store/credentials.h)

    std::string temp_dir() const { return cache_dir + "/tmp"; }
};

// Install/replace the configuration (thread-safe).
void set_config(EngineConfig config);
// Throws "the engine has not been initialized" when unset.
EngineConfig config();
bool has_config();

// host::hardware_mac_address(): the 6-byte Store hardware identity parsed from
// EngineConfig::hardware_mac (hex, optional ':' or '-' separators). Throws when
// missing or malformed ("read Store hardware identity" context added by callers).
std::array<uint8_t, 6> hardware_mac_address();
// Upper-case hex GUID ("AABBCCDDEEFF") used by Store requests.
std::string hardware_guid();

}  // namespace ipa
