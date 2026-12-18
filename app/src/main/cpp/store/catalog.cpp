#include "store/catalog.h"

#include <algorithm>
#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

constexpr std::chrono::milliseconds kCatalogTimeout{30000};

bool all_alpha(std::string_view text) {
    return std::all_of(text.begin(), text.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); });
}

// default_on_null Vec<String> / Vec<Platform> decoding.
std::vector<std::string> string_array(const Json& object, std::string_view key) {
    const Json* value = object.get(key);
    if (!value || value->is_null()) return {};
    const Json::Array* items = value->as_array();
    if (!items) serde::invalid_type(serde::type_name(*value), "a sequence");
    std::vector<std::string> out;
    for (const Json& item : *items) {
        const std::string* text = item.as_string();
        if (!text) serde::invalid_type(serde::type_name(item), "a string");
        out.push_back(*text);
    }
    return out;
}

std::string version_value(const Json& value) {
    if (const std::string* text = value.as_string()) return *text;
    if (value.is_number()) return value.dump();
    return {};
}

bool has_version_value(const Json* value) { return value && (value->is_string() || value->is_number()); }

}  // namespace

Json app_json(const App& app) {
    Json out = Json::object({{"id", Json(app.id)},
                             {"bundleID", Json(app.bundle_id)},
                             {"name", Json(app.name)},
                             {"version", Json(app.version)},
                             {"price", Json(app.price)}});
    if (app.purchase_date) out.set("purchaseDate", Json(*app.purchase_date));
    if (app.platforms) {
        Json platforms = Json::array();
        for (Platform platform : *app.platforms) platforms.push(Json(platform_name(platform)));
        out.set("platforms", std::move(platforms));
    }
    return out;
}

void throw_app_not_found() { bail(ErrorKind::AppNotFound, "app not found"); }

Error& add_account_region_unavailable(Error& error, std::string_view country) {
    std::string upper = str::upper(country);
    error.context(ipa::fmt("application unavailable in account region {}", upper));
    error.with(ErrorKind::AccountRegionUnavailable);
    error.set("country", upper);
    return error;
}

void validate_country(std::string_view country) {
    if (country.size() != 2 || !all_alpha(country)) bail("country must be a two-letter country code");
}

Url lookup_url(const std::vector<int64_t>* ids, std::optional<std::string_view> bundle_id, std::string_view country,
               std::optional<Platform> platform) {
    validate_country(country);
    Url url = Url::parse("https://itunes.apple.com/lookup");
    std::vector<std::pair<std::string, std::string>> pairs;
    pairs.emplace_back("entity", lookup_entity_for(platform));
    if (bundle_id && !bundle_id->empty()) {
        pairs.emplace_back("limit", "1");
        pairs.emplace_back("media", "software");
        pairs.emplace_back("bundleId", std::string(*bundle_id));
    } else if (ids && !ids->empty()) {
        std::vector<std::string> parts;
        for (int64_t id : *ids) parts.push_back(std::to_string(id));
        pairs.emplace_back("id", str::join(parts, ","));
    } else {
        bail("an app ID or bundle identifier is required");
    }
    pairs.emplace_back("country", std::string(country));
    url.set_query_pairs(pairs);
    return url;
}

Url mdm_lookup_url(int64_t app_id, std::string_view country, std::string_view catalog) {
    validate_country(country);
    Url url = Url::parse("https://uclient-api.itunes.apple.com/WebObjects/MZStorePlatform.woa/wa/lookup");
    url.set_query_pairs({{"version", "2"},
                         {"id", std::to_string(app_id)},
                         {"p", "mdm-lockup"},
                         {"caller", "MDM"},
                         {"platform", std::string(catalog)},
                         {"cc", str::lower(country)},
                         {"l", "en"}});
    return url;
}

App catalog_app_from_json(const Json& raw) {
    serde::object(raw);
    App app;
    app.artwork_url = serde::json_string(raw, "artworkUrl100");
    app.id = serde::json_i64(raw, "trackId");
    app.bundle_id = serde::json_string(raw, "bundleId");
    app.name = serde::json_string(raw, "trackName");
    app.version = serde::json_string(raw, "version");
    app.price = serde::json_f64(raw, "price");
    std::string kind = serde::json_string(raw, "kind");
    std::vector<std::string> devices = string_array(raw, "supportedDevices");
    std::vector<Platform> platforms;
    for (const std::string& name : string_array(raw, "platforms")) {
        auto platform = platform_from_name(name);
        if (!platform) {
            bail(ipa::fmt("unknown variant `{}`, expected one of `unknown`, `iphone`, `ipad`, `appletv`, "
                             "`watchos`, `visionos`, `macos`",
                             name));
        }
        platforms.push_back(*platform);
    }
    if (const Json* date = raw.get("purchaseDate"); date && !date->is_null()) {
        const std::string* text = date->as_string();
        if (!text) serde::invalid_type(serde::type_name(*date), "a string");
        app.purchase_date = *text;
    }
    constexpr std::pair<const char*, Platform> kFamilies[] = {
        {"iPhone", Platform::Iphone}, {"iPod", Platform::Iphone},     {"iPad", Platform::Ipad},
        {"AppleTV", Platform::Appletv}, {"Watch", Platform::Watchos}, {"RealityDevice", Platform::Visionos},
        {"Mac", Platform::Macos},
    };
    auto contains = [&](Platform platform) {
        return std::find(platforms.begin(), platforms.end(), platform) != platforms.end();
    };
    for (const auto& [prefix, platform] : kFamilies) {
        bool supported = std::any_of(devices.begin(), devices.end(),
                                     [&](const std::string& device) { return device.starts_with(prefix); });
        if (supported && !contains(platform)) platforms.push_back(platform);
    }
    if (kind == "mac-software" && !contains(Platform::Macos)) platforms.push_back(Platform::Macos);
    if (platforms.empty()) platforms.push_back(Platform::Unknown);
    app.platforms = std::move(platforms);
    return app;
}

namespace {

std::vector<App> decode_catalog_results(const Json& response) {
    serde::object(response);
    if (const Json* count = response.get("resultCount"); count && !count->is_null() && !count->as_u64()) {
        serde::invalid_type(serde::type_name(*count), "usize");
    }
    std::vector<App> apps;
    const Json* results = response.get("results");
    if (!results || results->is_null()) return apps;
    const Json::Array* items = results->as_array();
    if (!items) serde::invalid_type(serde::type_name(*results), "a sequence");
    for (const Json& item : *items) apps.push_back(catalog_app_from_json(item));
    return apps;
}

}  // namespace

App select_lookup_app(const Json& response, std::optional<Platform> platform) {
    std::vector<App> apps =
        with_context("failed to decode JSON response", [&] { return decode_catalog_results(response); });
    if (apps.empty()) throw_app_not_found();
    App app = std::move(apps.front());
    if (platform == Platform::Watchos) {
        bool watch = app.platforms && std::find(app.platforms->begin(), app.platforms->end(), Platform::Watchos) !=
                                          app.platforms->end();
        if (!watch) throw_app_not_found();
    }
    return app;
}

CatalogClient::CatalogClient() : http_(Transport::create()) {}

std::optional<Response> CatalogClient::get_allow_not_found(const Url& url) const {
    Request request = Request::get(url);
    request.timeout = kCatalogTimeout;
    Response response = http_->send(request);
    if (response.status == 404) return std::nullopt;
    if (response.status != 200) bail(ipa::fmt("App Store returned HTTP {}", response.status));
    return response;
}

Response CatalogClient::get(const Url& url) const {
    auto response = get_allow_not_found(url);
    if (!response) throw_app_not_found();
    return std::move(*response);
}

App CatalogClient::lookup(std::optional<int64_t> id, std::optional<std::string_view> bundle_id,
                          std::string_view country, std::optional<Platform> platform) const {
    validate_country(country);
    std::vector<int64_t> ids;
    if (id) ids.push_back(*id);
    Url url = lookup_url(id ? &ids : nullptr, bundle_id, country, platform);
    Json response = get(url).json();
    return select_lookup_app(response, platform);
}

App lookup_for_account(const CatalogClient& client, std::optional<int64_t> id, std::optional<std::string_view> bundle,
                       std::string_view country, std::optional<Platform> platform) {
    std::string upper = str::upper(country);
    if (upper.size() != 2 || !all_alpha(upper)) bail("account region must be a two-letter code");
    try {
        return client.lookup(id, bundle, upper, platform);
    } catch (Error& error) {
        if (error.is(ErrorKind::AppNotFound)) add_account_region_unavailable(error, upper);
        throw;
    }
}

// --- version.rs ----------------------------------------------------------------

namespace {

void throw_version_lookup_not_found(const char* reason, const char* message) {
    Error error(message);
    error.set("version_lookup_not_found", reason);
    throw error;
}

const char* mdm_missing_reason(const Json& value, int64_t app_id) {
    const Json* results = value.get("results");
    if (results && results->is_object() && results->get(std::to_string(app_id))) return "platform_offers";
    return "platform_app";
}

Url ios_catalog_url(int64_t app_id, std::string_view country, Platform platform) {
    Url url = Url::parse(ipa::fmt("https://apps.apple.com/api/apps/v1/catalog/{}/apps/{}", str::lower(country), app_id));
    const char* name = nullptr;
    if (platform == Platform::Iphone) {
        name = "iphone";
    } else if (platform == Platform::Ipad) {
        name = "ipad";
    } else {
        bail("invalid iOS catalog platform");
    }
    url.set_query_pairs({{"platform", name}});
    return url;
}

}  // namespace

std::optional<std::string> mdm_version_id(const Json& value, int64_t app_id) {
    const Json* results = value.is_object() ? value.get("results") : nullptr;
    const Json* item = results && results->is_object() ? results->get(std::to_string(app_id)) : nullptr;
    if (!item) return std::nullopt;
    const Json* offers = item->is_object() ? item->get("offers") : nullptr;
    if (!offers || !offers->as_array() || offers->as_array()->empty()) return std::nullopt;
    const Json& offer = offers->as_array()->front();
    if (offer.is_object()) {
        const Json* version = offer.get("version");
        const Json* external = version && version->is_object() ? version->get("externalId") : nullptr;
        if (has_version_value(external)) {
            std::string id = version_value(*external);
            if (!id.empty()) return id;
        }
    }
    std::string buy_params;
    if (offer.is_object()) {
        if (const Json* params = offer.get("buyParams"); params && params->is_string()) buy_params = *params->as_string();
    }
    std::map<std::string, std::string> params;
    try {
        params = parse_buy_params(buy_params);
    } catch (const Error& error) {
        bail(ipa::fmt("failed to parse buy params: {}", error.message()));
    }
    auto it = params.find("appExtVrsId");
    std::string id = it == params.end() ? std::string() : it->second;
    if (id.empty()) bail("platform version lookup returned no external version id");
    return id;
}

std::string ios_catalog_version_id(const Json& value, const App& app, Platform platform) {
    const Json* data = value.is_object() ? value.get("data") : nullptr;
    const Json::Array* items = data ? data->as_array() : nullptr;
    if (!items || items->size() != 1) bail("iOS catalog lookup must return exactly one app");
    const Json& item = items->front();
    auto string_of = [](const Json* json) -> const std::string* { return json ? json->as_string() : nullptr; };
    const std::string* id = item.is_object() ? string_of(item.get("id")) : nullptr;
    const std::string* type = item.is_object() ? string_of(item.get("type")) : nullptr;
    if (!id || *id != std::to_string(app.id) || !type || *type != "apps") {
        bail("iOS catalog lookup returned a different app");
    }
    const Json* attributes = item.get("attributes");
    if (!attributes) bail("iOS catalog lookup returned no metadata");
    const char* family = nullptr;
    if (platform == Platform::Iphone) {
        family = "iphone";
    } else if (platform == Platform::Ipad) {
        family = "ipad";
    } else {
        bail("invalid iOS catalog platform");
    }
    bool has_family = false;
    if (attributes->is_object()) {
        if (const Json* families = attributes->get("deviceFamilies"); families && families->as_array()) {
            for (const Json& entry : *families->as_array()) {
                if (const std::string* text = entry.as_string(); text && *text == family) has_family = true;
            }
        }
    }
    const Json* platform_attributes = attributes->is_object() ? attributes->get("platformAttributes") : nullptr;
    const Json* ios = platform_attributes && platform_attributes->is_object() ? platform_attributes->get("ios") : nullptr;
    if (!has_family || !ios) bail("iOS catalog lookup returned no metadata for the requested platform");
    if (!app.bundle_id.empty()) {
        const std::string* bundle = ios->is_object() ? string_of(ios->get("bundleId")) : nullptr;
        if (!bundle || *bundle != app.bundle_id) bail("iOS catalog lookup returned a different bundle identifier");
    }
    std::string version;
    if (ios->is_object()) {
        if (const Json* external = ios->get("externalVersionId"); has_version_value(external))
            version = version_value(*external);
    }
    std::string_view digits = version;
    if (digits.starts_with('+')) digits.remove_prefix(1);
    auto parsed = str::all_digits(digits) ? str::parse_u64(digits) : std::nullopt;
    if (!parsed || *parsed == 0) bail("iOS catalog lookup returned no valid external version id");
    return version;
}

std::string CatalogClient::latest_external_version_id(const App& app, std::string_view country,
                                                      Platform platform) const {
    if (app.id <= 0) bail("app ID is required for platform version lookup");
    validate_country(country);
    if (platform == Platform::Visionos || platform == Platform::Macos || platform == Platform::Unknown) {
        // visionOS/macOS storefront pages are not used by the Android engine.
        bail("invalid platform");
    }
    std::vector<const char*> catalogs;
    if (platform == Platform::Appletv) {
        catalogs = {"atv9"};
    } else {
        catalogs = {"enterprisestore", "iphone", "ipad"};
    }
    const char* last_missing = "platform_app";
    for (const char* catalog : catalogs) {
        Url url = mdm_lookup_url(app.id, country, catalog);
        Json value = get(url).json();
        if (auto id = mdm_version_id(value, app.id)) return *id;
        last_missing = mdm_missing_reason(value, app.id);
    }
    if (platform == Platform::Iphone || platform == Platform::Ipad) {
        auto response = get_allow_not_found(ios_catalog_url(app.id, country, platform));
        if (!response) throw_version_lookup_not_found("ios_catalog", "iOS catalog lookup returned HTTP 404");
        Json value = response->json();
        return ios_catalog_version_id(value, app, platform);
    }
    std::string joined;
    for (size_t i = 0; i < catalogs.size(); ++i) {
        if (i) joined += ", ";
        joined += catalogs[i];
    }
    Error error(std::string_view(last_missing) == "platform_offers" ? "platform version lookup returned no offers"
                                                                     : "platform version lookup returned no app");
    error.set("version_lookup_not_found", last_missing);
    error.context(ipa::fmt("app {} in storefront {} (catalogs: {})", app.id, country, joined));
    throw error;
}

// --- buy_params.rs -------------------------------------------------------------

namespace {

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

bool has_invalid_escape(std::string_view bytes) {
    for (size_t index = 0; index < bytes.size();) {
        if (bytes[index] == '%') {
            if (index + 1 >= bytes.size() || !is_hex(bytes[index + 1]) || index + 2 >= bytes.size() ||
                !is_hex(bytes[index + 2]))
                return true;
            index += 3;
        } else {
            ++index;
        }
    }
    return false;
}

}  // namespace

std::map<std::string, std::string> parse_buy_params(std::string_view raw) {
    for (const std::string& field : str::split(raw, '&')) {
        if (field.find(';') != std::string::npos || has_invalid_escape(field)) bail("invalid buy params query");
    }
    std::map<std::string, std::string> values;
    for (const std::string& field : str::split(raw, '&')) {
        if (field.empty()) continue;
        size_t equals = field.find('=');
        std::string key = percent_decode(std::string_view(field).substr(0, equals), true);
        std::string value =
            equals == std::string::npos ? std::string() : percent_decode(std::string_view(field).substr(equals + 1), true);
        values.emplace(str::utf8_lossy(key), str::utf8_lossy(value));
    }
    return values;
}

}  // namespace ipa::store
