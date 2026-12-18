// Storefront id -> country code (storefront.rs).
#pragma once

#include <string_view>

namespace ipa::store {

// country_code_from_storefront: throws "country code mapping for store front (<id>) was not found".
const char* storefront_country(std::string_view storefront);

}  // namespace ipa::store
