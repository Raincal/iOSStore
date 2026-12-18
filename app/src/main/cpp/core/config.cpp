#include "core/config.h"

#include <cctype>
#include <mutex>
#include <optional>

#include "core/bytes.h"
#include "core/error.h"

namespace ipa {
namespace {
std::mutex g_mutex;
std::optional<EngineConfig> g_config;
}  // namespace

void set_config(EngineConfig config) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_config = std::move(config);
}

EngineConfig config() {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_config) bail("the engine has not been initialized");
    return *g_config;
}

bool has_config() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_config.has_value();
}

std::array<uint8_t, 6> hardware_mac_address() {
    std::string value = config().hardware_mac;
    if (value.empty()) bail("the host did not provide a hardware MAC address");
    std::string digits;
    for (char c : value)
        if (c != ':' && c != '-') digits += c;
    bool hex = digits.size() == 12;
    for (char c : digits)
        if (!std::isxdigit(static_cast<unsigned char>(c))) hex = false;
    if (!hex) bail("the hardware MAC address must contain six hexadecimal bytes");
    Bytes bytes = from_hex(digits);
    std::array<uint8_t, 6> mac{};
    for (size_t i = 0; i < 6; ++i) mac[i] = bytes[i];
    if (mac == std::array<uint8_t, 6>{} || (mac[0] & 1) != 0)
        bail("the hardware MAC address must be a nonzero unicast address");
    return mac;
}

std::string hardware_guid() {
    auto mac = hardware_mac_address();
    return hex_upper(mac);
}

}  // namespace ipa
