// Store SAP configuration resolved from Apple's URL bag (auth.rs SapConfig).
// Produced by the store module (store/auth), consumed by sap::Signer.
#pragma once

#include <cstdint>
#include <string>

#include "core/url.h"

namespace ipa {

struct SapConfig {
    Url auth_endpoint;
    Url amd_finish_url;
    Url setup_url;
    Url certificate_url;
    uint32_t version = 0;
};

}  // namespace ipa
