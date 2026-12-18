// Shared Store backend request shape (store_backend.rs StoreBackendRequest) and
// constants used by the native backends.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "core/bytes.h"
#include "core/http.h"
#include "core/json.h"
#include "store/transport.h"

namespace ipa::store {

inline constexpr const char* kDefaultUserAgent =
    "Configurator/2.21 (Macintosh; OS X 27.0.1; 26A434) AppleWebKit/0625.2.5.11.6";
inline constexpr const char* kPurchaseUserAgent =
    "Configurator/2.21 (Macintosh; OS X 27.0.1; 26A434) AppleWebKit/0625.2.5.11.6";

struct BackendRequest {
    std::string method;
    std::string url;
    http::Headers headers;
    const Json* parameters = nullptr;
    std::optional<BytesView> body;
    bool raw = false;
    std::string response_format;
    bool no_redirects = false;
    std::optional<Milliseconds> timeout;
};

// SAP action signer: X-Apple-ActionSignature bytes for a request body.
using ActionSigner = std::function<Bytes(BytesView)>;

using HardwareId = std::array<uint8_t, 6>;

// hardware_mac_address() with the "read Store hardware identity" context.
HardwareId store_hardware_id();

}  // namespace ipa::store
