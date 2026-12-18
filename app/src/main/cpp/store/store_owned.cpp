#include "store/store_owned.h"

#include <fcntl.h>
#include <time.h>

#include <algorithm>
#include <cstdlib>
#include "core/fmt.h"

#include "core/error.h"
#include "core/fs.h"
#include "core/strings.h"
#include "store/auth.h"
#include "store/dmap.h"
#include "store/serde.h"
#include "store/store_purchase.h"

namespace ipa::store {

namespace {

constexpr uint64_t kAppMediaKind = 131072;
constexpr uint64_t kArcadeMediaKind = 262144;
constexpr uint64_t kMacMediaKind = 67108864;
constexpr const char* kPurchaseDaapBase = "https://pd.itunes.apple.com/WebObjects/MZPurchaseDaap.woa/purchase";
constexpr std::string_view kPurchaseDaapPath = "/WebObjects/MZPurchaseDaap.woa/purchase";
constexpr std::string_view kPurchaseQuery =
    "('com.apple.itunes.extended\\-media\\-kind:131072','com.apple.itunes.extended\\-media\\-kind:262144','com."
    "apple.itunes.extended\\-media\\-kind:67108864')";

BackendRequest history_request(const std::string& url, const http::Headers& headers, std::optional<BytesView> body) {
    BackendRequest request;
    request.method = "POST";
    request.url = url;
    request.headers = headers;
    request.body = body;
    request.raw = true;
    request.response_format = "raw";
    return request;
}

uint64_t parse_uint(BytesView payload, const char* tag) {
    switch (payload.size()) {
        case 1: return payload[0];
        case 2: return be16(payload.data());
        case 4: return be32(payload.data());
        case 8: return be64(payload.data());
        default: bail(ipa::fmt("owned app {} has invalid integer length {}", tag, payload.size()));
    }
}

std::string lossy(BytesView payload) {
    return str::utf8_lossy(std::string_view(reinterpret_cast<const char*>(payload.data()), payload.size()));
}

App parse_owned_app(BytesView data) {
    App app;
    uint64_t media_kind = 0;
    uint64_t supported_products = 0;
    dmap::walk(data, [&](std::string_view name, BytesView payload) {
        if (name == "aeMk") {
            media_kind = parse_uint(payload, "aeMk");
        } else if (name == "aeSS") {
            supported_products = parse_uint(payload, "aeSS");
        } else if (name == "aeSI") {
            uint64_t id = parse_uint(payload, "aeSI");
            if (id > uint64_t(INT64_MAX)) {
                Error error("out of range integral type conversion attempted");
                throw error.context("owned app ID exceeds int64");
            }
            app.id = int64_t(id);
            if (payload.size() != 4 && payload.size() != 8) bail("owned app ID has invalid integer length");
        } else if (name == "aeBI") {
            app.bundle_id = lossy(payload);
        } else if (name == "aeLN") {
            app.name = lossy(payload);
        } else if (name == "minm" && app.name.empty()) {
            app.name = lossy(payload);
        } else if (name == "aePd") {
            app.version = lossy(payload);
        } else if (name == "asdp") {
            if (payload.size() != 4) bail(ipa::fmt("owned app purchase date has invalid length {}", payload.size()));
            int64_t seconds = be32(payload.data());
            app.purchase_date = timeutil::format_rfc3339(timeutil::Timestamp{seconds, 0});
        }
    });
    std::vector<Platform> platforms;
    if (media_kind == kMacMediaKind) {
        platforms.push_back(Platform::Macos);
    } else if (media_kind == kAppMediaKind || media_kind == kArcadeMediaKind) {
        for (auto [bit, platform] : {std::pair<uint64_t, Platform>{1, Platform::Iphone},
                                     {2, Platform::Ipad},
                                     {16, Platform::Visionos},
                                     {8, Platform::Macos}}) {
            if (supported_products & bit) platforms.push_back(platform);
        }
    }
    if (platforms.empty()) platforms.push_back(Platform::Unknown);
    app.platforms = std::move(platforms);
    return app;
}

std::pair<size_t, size_t> normalize_selection(size_t page, size_t limit, std::optional<Platform> platform) {
    if (page == 0) page = 1;
    if (limit == 0) limit = kOwnedDefaultLimit;
    if (limit > kOwnedMaxLimit) bail(ipa::fmt("limit must not exceed {}", kOwnedMaxLimit));
    if (platform == Platform::Unknown || platform == Platform::Watchos) bail("invalid platform for purchase history");
    return {page, limit};
}

std::optional<std::string> tz_env() {
    const char* value = std::getenv("TZ");
    if (!value) return std::nullopt;
    return std::string(value);
}

bool valid_tzfile(const std::string& path) {
    constexpr uint64_t kMaxTzfileSize = 10 * 1024 * 1024;
    try {
        auto meta = fs::metadata(path);
        if (!meta) return false;
        if (meta->size > kMaxTzfileSize) return false;
        Bytes bytes = fs::read_file(path, kMaxTzfileSize);
        return valid_tzif_bytes(bytes);
    } catch (const Error&) {
        return false;
    }
}

std::pair<std::string, int64_t> local_timezone(timeutil::Timestamp now) {
    std::string timezone = resolve_timezone_label(tz_env());
    if (timezone == "UTC") return {timezone, 0};
    time_t timestamp = time_t(now.seconds);
    struct tm local {};
    if (localtime_r(&timestamp, &local)) return {timezone, int64_t(local.tm_gmtoff) / 60};
    return {"UTC", 0};
}

}  // namespace

std::string resolve_timezone_label(const std::optional<std::string>& input) {
    if (!input) return "Local";
    std::string_view value = *input;
    if (value.starts_with(':')) value.remove_prefix(1);
    if (value.empty() || value == "UTC") return "UTC";
    std::string path;
    if (value.starts_with('/')) {
        path = std::string(value);
    } else {
        if (value.find("..") != std::string_view::npos) return "UTC";
        path = fs::join("/usr/share/zoneinfo", value);
    }
    if (!valid_tzfile(path)) return "UTC";
    if (value == "/etc/localtime") return "Local";
    return std::string(value);
}

bool valid_tzif_bytes(BytesView bytes) {
    struct Header {
        size_t counts[6];
        uint8_t version;
    };
    auto header = [&](size_t start) -> std::optional<Header> {
        if (start > bytes.size() || bytes.size() - start < 44) return std::nullopt;
        const uint8_t* raw = bytes.data() + start;
        if (std::memcmp(raw, "TZif", 4) != 0 || !(raw[4] == 0 || raw[4] == '2' || raw[4] == '3')) return std::nullopt;
        Header out{};
        for (int i = 0; i < 6; ++i) out.counts[i] = be32(raw + 20 + i * 4);
        out.version = raw[4];
        return out;
    };
    auto block = [&](size_t start, const size_t* counts, size_t width, bool check_entries) -> std::optional<size_t> {
        auto [utc_local, std_wall, leaps, transitions, zones, chars] =
            std::tuple{counts[0], counts[1], counts[2], counts[3], counts[4], counts[5]};
        unsigned __int128 time_end = (unsigned __int128)start + (unsigned __int128)transitions * width;
        unsigned __int128 index_end = time_end + transitions;
        unsigned __int128 zone_end = index_end + (unsigned __int128)zones * 6;
        unsigned __int128 char_end = zone_end + chars;
        unsigned __int128 leap_end = char_end + (unsigned __int128)leaps * (width + 4);
        unsigned __int128 end = leap_end + std_wall + utc_local;
        if (end > bytes.size()) return std::nullopt;
        if (check_entries) {
            if (zones == 0 || chars == 0) return std::nullopt;
            for (size_t offset = size_t(index_end); offset + 6 <= size_t(zone_end); offset += 6) {
                if (bytes[offset + 5] >= chars) return std::nullopt;
            }
            for (size_t offset = size_t(time_end); offset < size_t(index_end); ++offset) {
                if (bytes[offset] >= zones) return std::nullopt;
            }
        }
        return size_t(end);
    };
    auto first = header(0);
    if (!first) return false;
    auto first_end = block(44, first->counts, 4, first->version == 0);
    if (!first_end) return false;
    if (first->version == 0) return true;
    auto second = header(*first_end);
    if (!second) return false;
    return block(*first_end + 44, second->counts, 8, true).has_value();
}

bool valid_history_path(std::string_view path) {
    std::string base(kPurchaseDaapPath);
    if (path == base + "/login" || path == base + "/update") return true;
    std::string prefix = base + "/databases/";
    if (!path.starts_with(prefix)) return false;
    std::string_view remainder = path.substr(prefix.size());
    if (!remainder.ends_with("/items")) return false;
    std::string_view id = remainder.substr(0, remainder.size() - 6);
    return str::all_digits(id);
}

NativeOwnedBackend NativeOwnedBackend::open_in(const std::string& state_directory) {
    HardwareId hardware_id = store_hardware_id();
    std::shared_ptr<Transport> transport = Transport::with_cookies(state_directory);
    return with_sender(hardware_id, [transport](const Request& request) { return transport->send_store(request); });
}

NativeOwnedBackend NativeOwnedBackend::with_sender(HardwareId hardware_id, Sender sender) {
    NativeOwnedBackend backend;
    backend.hardware_id_ = hardware_id;
    backend.sender_ = std::move(sender);
    return backend;
}

SapConfig NativeOwnedBackend::sap_config() const {
    std::string guid = guid_for(hardware_id_);
    Request request = Request::get(Url::parse(ipa::fmt("https://init.itunes.apple.com/bag.xml?guid={}", guid)));
    request.headers.set("Accept", "application/xml");
    request.headers.set("User-Agent", kDefaultUserAgent);
    request.no_redirects = true;
    request.timeout = kDefaultAuthenticationTimeout;
    Response response = with_context("request Apple URL bag", [&] { return sender_(request); });
    response.ensure_success();
    return sap_config_from_bag_response(response);
}

Response NativeOwnedBackend::send_history(const BackendRequest& request, const ActionSigner* signer) const {
    if (request.method != "POST" || request.parameters || !request.raw) bail("invalid native purchase-history request");
    Url url = with_context("invalid purchase-history URL", [&] { return Url::parse(request.url); });
    if (url.scheme() != "https" || url.host() != "pd.itunes.apple.com" || !valid_history_path(url.path()) ||
        url.query() || url.fragment() || !url.username().empty() || url.password()) {
        bail("unsupported native purchase-history URL");
    }
    http::Headers headers = request.headers;
    headers.set("User-Agent", kDefaultUserAgent);
    if (signer) {
        if (!request.body) bail("signed purchase-history request has no body");
        Bytes signature = with_context("sign purchase-history request", [&] { return (*signer)(*request.body); });
        if (signature.empty()) bail("purchase-history signer returned an empty signature");
        headers.set("X-Apple-ActionSignature", base64_encode(signature));
    }
    Request outgoing;
    outgoing.method = "POST";
    outgoing.url = url;
    outgoing.headers = std::move(headers);
    // The DAAP login is a POST without a payload; send an explicit empty body
    // (Content-Length: 0) or the endpoint answers HTTP 411.
    outgoing.body = request.body ? Bytes(request.body->begin(), request.body->end()) : Bytes();
    outgoing.no_redirects = request.no_redirects;
    outgoing.timeout = request.timeout;
    return sender_(outgoing);
}

http::Headers history_headers(const Account& account, const std::string& storefront, const std::string& guid,
                              timeutil::Timestamp now) {
    http::Headers headers;
    std::string date = timeutil::format_http_date(now.seconds);
    auto [timezone, offset_minutes] = local_timezone(now);
    const std::pair<const char*, std::string> fields[] = {
        {"Accept", "*/*"},
        {"Accept-Language", "en-us"},
        {"Client-Cloud-DAAP-Request-Reason", "5"},
        {"Client-Cloud-Purchase-Daap-Version", "1.1/Configurator-2.0"},
        {"Client-DAAP-Version", "3.12"},
        {"Date", date},
        {"iCloud-DSID", account.directory_services_id},
        {"X-Apple-I-Client-Time", timeutil::format_rfc3339(timeutil::Timestamp{now.seconds, 0})},
        {"X-Apple-I-Locale", "en_US"},
        {"X-Apple-I-TimeZone", timezone},
        {"X-Apple-Store-Front", storefront},
        {"X-Apple-TZ", std::to_string(offset_minutes)},
        {"X-Dsid", account.directory_services_id},
        {"X-Guid", guid},
        {"X-Token", account.password_token},
    };
    for (const auto& [name, value] : fields) {
        if (!valid_header_value(value)) {
            Error error("failed to parse header value");
            throw error.context("invalid history request header");
        }
        headers.set(name, value);
    }
    return headers;
}

Bytes items_body(uint32_t session, uint32_t revision, timeutil::Timestamp now) {
    if (now.seconds < 0 || now.seconds > int64_t(UINT32_MAX)) {
        Error error("out of range integral type conversion attempted");
        throw error.context("purchase history timestamp exceeds uint32");
    }
    Bytes payload;
    append(payload, dmap::uint32("mstc", uint32_t(now.seconds)));
    append(payload, dmap::uint32("mlid", session));
    append(payload, dmap::uint8("mikd", 2));
    append(payload, dmap::uint32("musr", revision));
    append(payload, dmap::uint32("mder", 0));
    append(payload, dmap::string("mque", kPurchaseQuery));
    append(payload, dmap::tag("aetl", {}));
    return dmap::tag("adsr", payload);
}

void check_history_response(std::string_view label, const Response& response) {
    if (response.status == 401 || response.status == 403) throw_password_token_expired();
    if (response.status != 200) bail(ipa::fmt("{} request returned HTTP {}", label, response.status));
    if (auto status = dmap::first_uint(response.body, "mstt")) {
        if (*status == 401 || *status == 403) throw_password_token_expired();
        if (*status != 200) bail(ipa::fmt("{} response returned DAAP status {}", label, *status));
    }
}

std::vector<App> parse_owned_apps(BytesView data) {
    std::vector<App> apps;
    dmap::walk(data, [&](std::string_view name, BytesView payload) {
        if (name == "mlit") {
            App app = parse_owned_app(payload);
            if (app.id != 0) apps.push_back(std::move(app));
        }
    });
    return merge_owned_apps(std::move(apps));
}

std::vector<App> merge_owned_apps(std::vector<App> apps) {
    std::vector<App> merged;
    std::map<int64_t, size_t> seen;
    for (App& app : apps) {
        auto it = seen.find(app.id);
        if (it != seen.end()) {
            App& prior = merged[it->second];
            if (app.platforms) {
                for (Platform platform : *app.platforms) {
                    if (!prior.platforms) prior.platforms.emplace();
                    if (std::find(prior.platforms->begin(), prior.platforms->end(), platform) == prior.platforms->end())
                        prior.platforms->push_back(platform);
                }
            }
            if (app.purchase_date > prior.purchase_date) prior.purchase_date = app.purchase_date;
        } else {
            seen.emplace(app.id, merged.size());
            merged.push_back(std::move(app));
        }
    }
    for (App& app : merged) {
        if (app.platforms && app.platforms->size() > 1) std::erase(*app.platforms, Platform::Unknown);
    }
    return merged;
}

OwnedAppsOutput select_page(std::vector<App> apps, size_t page, size_t limit, std::optional<Platform> platform) {
    std::tie(page, limit) = normalize_selection(page, limit, platform);
    if (platform) {
        std::erase_if(apps, [&](const App& app) {
            return !app.platforms ||
                   std::find(app.platforms->begin(), app.platforms->end(), *platform) == app.platforms->end();
        });
    }
    std::stable_sort(apps.begin(), apps.end(),
                     [](const App& left, const App& right) { return right.purchase_date < left.purchase_date; });
    OwnedAppsOutput output;
    output.total_count = apps.size();
    output.page = page;
    size_t start = (page - 1) > SIZE_MAX / limit ? SIZE_MAX : (page - 1) * limit;
    if (start < apps.size()) {
        size_t end = std::min(apps.size(), start + limit);
        output.apps.assign(std::make_move_iterator(apps.begin() + start), std::make_move_iterator(apps.begin() + end));
    }
    output.count = output.apps.size();
    return output;
}

Json owned_apps_json(const OwnedAppsOutput& output) {
    Json apps = Json::array();
    for (const App& app : output.apps) apps.push(app_json(app));
    return Json::object({{"count", Json(uint64_t(output.count))},
                         {"totalCount", Json(uint64_t(output.total_count))},
                         {"page", Json(uint64_t(output.page))},
                         {"apps", std::move(apps)}});
}

namespace {

std::vector<App> fetch_storefront(const OwnedBackend& backend, const Account& account, const std::string& storefront,
                                  const std::string& guid, const ActionSigner& signer) {
    http::Headers headers = history_headers(account, storefront, guid, timeutil::now());
    std::string login_url = ipa::fmt("{}/login", kPurchaseDaapBase);
    Response login = with_context("open purchase history session",
                                  [&] { return backend.send_history(history_request(login_url, headers, std::nullopt), nullptr); });
    check_history_response("purchase history login", login);
    auto session_value = dmap::first_uint(login.body, "mlid");
    if (!session_value) bail("purchase history login response has no session ID");
    if (*session_value > UINT32_MAX) {
        Error error("out of range integral type conversion attempted");
        throw error.context("purchase history session ID exceeds uint32");
    }
    uint32_t session = uint32_t(*session_value);

    std::string update_body = ipa::fmt("session-id={}&revision-number=(null)&query={}", session, kPurchaseQuery);
    http::Headers update_headers = history_headers(account, storefront, guid, timeutil::now());
    update_headers.set("Content-Type", "application/x-www-form-urlencoded");
    std::string update_url = ipa::fmt("{}/update", kPurchaseDaapBase);
    Response update = with_context("update purchase history", [&] {
        return backend.send_history(history_request(update_url, update_headers, view(update_body)), &signer);
    });
    check_history_response("purchase history update", update);
    auto revision_value = dmap::first_uint(update.body, "musr");
    if (!revision_value) bail("purchase history update response has no revision");
    if (*revision_value > UINT32_MAX) {
        Error error("out of range integral type conversion attempted");
        throw error.context("purchase history revision exceeds uint32");
    }
    uint32_t revision = uint32_t(*revision_value);

    timeutil::Timestamp now = timeutil::now();
    Bytes body = items_body(session, revision, now);
    http::Headers items_headers = history_headers(account, storefront, guid, now);
    items_headers.set("Content-Type", "application/x-dmap-tagged");
    std::string items_url = ipa::fmt("{}/databases/{}/items", kPurchaseDaapBase, revision);
    Response items = with_context("retrieve purchase history items", [&] {
        return backend.send_history(history_request(items_url, items_headers, BytesView(body)), &signer);
    });
    check_history_response("purchase history items", items);
    return with_context("parse purchase history items", [&] { return parse_owned_apps(items.body); });
}

}  // namespace

OwnedAppsOutput owned_apps_with_signer(const OwnedBackend& backend, const Account& account, size_t page,
                                       size_t limit, std::optional<Platform> platform, const ActionSigner& signer) {
    std::tie(page, limit) = normalize_selection(page, limit, platform);
    std::string guid = guid_for(backend.hardware_id());
    std::string base_storefront = account.store_front.substr(0, account.store_front.find(','));
    if (base_storefront.empty()) bail("saved account has no Store storefront");
    std::vector<App> apps;
    for (const char* store : {"34", "13"}) {
        std::string storefront = ipa::fmt("{},{}", base_storefront, store);
        std::vector<App> results =
            with_context_lazy([&] { return ipa::fmt("fetch purchase history for storefront {}", store); },
                              [&] { return fetch_storefront(backend, account, storefront, guid, signer); });
        for (App& app : results) apps.push_back(std::move(app));
    }
    return select_page(merge_owned_apps(std::move(apps)), page, limit, platform);
}

OwnedAppsOutput owned_apps(const OwnedBackend& backend, const Account& account, size_t page, size_t limit,
                           std::optional<Platform> platform) {
    std::tie(page, limit) = normalize_selection(page, limit, platform);
    SapConfig config = with_context("load purchase-history SAP configuration", [&] { return backend.sap_config(); });
    return with_sap_signer<OwnedAppsOutput>(
        config, backend.hardware_id(), "initialize purchase-history SAP signer", "close purchase-history SAP signer",
        [&](const ActionSigner& sign) { return owned_apps_with_signer(backend, account, page, limit, platform, sign); });
}

}  // namespace ipa::store
