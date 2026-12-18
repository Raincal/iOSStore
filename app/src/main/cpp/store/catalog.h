// Public iTunes catalog lookup (catalog.rs lookup path), platform version
// lookup (version.rs) and buy-parameter decoding (buy_params.rs).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/json.h"
#include "core/url.h"
#include "store/platform.h"
#include "store/transport.h"

namespace ipa::store {

struct App {
    int64_t id = 0;
    std::string bundle_id;
    std::string name;
    std::string version;
    double price = 0;
    std::optional<std::string> purchase_date;
    std::optional<std::vector<Platform>> platforms;
    std::string artwork_url;  // serde(skip)
};

// serde App serialization: {"id","bundleID","name","version","price"[,"purchaseDate"][,"platforms"]}.
Json app_json(const App& app);

// catalog::AppNotFound ("app not found").
[[noreturn]] void throw_app_not_found();
// application::catalog::AccountRegionUnavailable as an outer context.
Error& add_account_region_unavailable(Error& error, std::string_view country);

void validate_country(std::string_view country);
Url lookup_url(const std::vector<int64_t>* ids, std::optional<std::string_view> bundle_id, std::string_view country,
               std::optional<Platform> platform);
Url mdm_lookup_url(int64_t app_id, std::string_view country, std::string_view catalog);

// CatalogResponse -> first App (lookup selection rules).
App select_lookup_app(const Json& response, std::optional<Platform> platform);
App catalog_app_from_json(const Json& value);

class CatalogClient {
public:
    CatalogClient();
    explicit CatalogClient(std::shared_ptr<Transport> transport) : http_(std::move(transport)) {}

    App lookup(std::optional<int64_t> id, std::optional<std::string_view> bundle_id, std::string_view country,
               std::optional<Platform> platform) const;
    std::string latest_external_version_id(const App& app, std::string_view country, Platform platform) const;

    // Throws AppNotFound for HTTP 404, "App Store returned HTTP n" otherwise.
    Response get(const Url& url) const;
    std::optional<Response> get_allow_not_found(const Url& url) const;

private:
    std::shared_ptr<Transport> http_;
};

// application::catalog::lookup_for_account.
App lookup_for_account(const CatalogClient& client, std::optional<int64_t> id, std::optional<std::string_view> bundle,
                       std::string_view country, std::optional<Platform> platform);

// version.rs helpers (exposed for tests).
std::optional<std::string> mdm_version_id(const Json& value, int64_t app_id);
std::string ios_catalog_version_id(const Json& value, const App& app, Platform platform);

// Go url.ParseQuery-compatible buy params (first value wins).
std::map<std::string, std::string> parse_buy_params(std::string_view raw);

}  // namespace ipa::store
