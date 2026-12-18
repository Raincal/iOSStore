// Authentication protocol preparation and Apple URL bag handling (auth.rs).
#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "core/plist.h"
#include "core/sap_config.h"
#include "core/url.h"
#include "store/backend.h"
#include "store/transport.h"

namespace ipa::store {

// "" stays ""; otherwise exactly six ASCII digits after trimming/bracketed paste.
std::string normalize_auth_code(std::string_view code);
// Storefront for phone-number Apple IDs (CN "143465", IN "143467") or nullopt.
const char* phone_number_storefront(std::string_view apple_id);
bool is_native_auth_endpoint(const Url& url);
void validate_auth_endpoint(const Url& url);
Url resolve_auth_redirect(const Url& endpoint, std::string_view location);

// sap_config_from_bag_response / sap_config_from_bag_plist.
SapConfig sap_config_from_bag_response(const Response& response);
SapConfig sap_config_from_bag_plist(const Plist& value);

}  // namespace ipa::store
