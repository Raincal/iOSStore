#include "store/store_purchase.h"

#include "core/fmt.h"

#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/strings.h"
#include "store/adi_protocol.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

constexpr std::string_view kPurchasePath = "/WebObjects/MZFinance.woa/wa/buyProduct";

bool all_digits_nonempty(std::string_view text) { return str::all_digits(text); }

struct PurchaseResponse {
    std::string failure_type;
    std::string customer_message;
    std::string jingle_doc_type;
    int64_t status = 0;
};

PurchaseResponse decode_purchase_response(const Plist& value) {
    serde::map(value);
    PurchaseResponse result;
    result.failure_type = serde::string_field(value, "failureType");
    result.customer_message = serde::string_field(value, "customerMessage");
    result.jingle_doc_type = serde::string_field(value, "jingleDocType");
    result.status = serde::i64_field(value, "status");
    return result;
}

constexpr const char* kTemporarilyUnavailable = "item is temporarily unavailable";

void purchase_with_pricing(const PurchaseBackend& backend, const Account& account, const App& app,
                           const char* pricing) {
    std::string pod;
    if (!account.pod.empty()) {
        if (!all_digits_nonempty(account.pod)) bail("invalid Store pod identifier");
        pod = ipa::fmt("p{}-", account.pod);
    }
    std::string url = ipa::fmt("https://{}buy.itunes.apple.com{}", pod, kPurchasePath);
    http::Headers headers;
    headers.set("Content-Type", "application/x-apple-plist");
    for (const auto& [name, value] : {std::pair<const char*, const std::string*>{"iCloud-DSID", &account.directory_services_id},
                                      {"X-Dsid", &account.directory_services_id},
                                      {"X-Apple-Store-Front", &account.store_front},
                                      {"X-Token", &account.password_token}}) {
        if (!valid_header_value(*value)) {
            Error error("failed to parse header value");
            throw error.context("invalid saved account header");
        }
        headers.set(name, *value);
    }
    std::string guid = guid_for(backend.hardware_id());
    Json parameters = Json::object({
        {"appExtVrsId", Json("0")},
        {"hasAskedToFulfillPreorder", Json("true")},
        {"buyWithoutAuthorization", Json("true")},
        {"hasDoneAgeCheck", Json("true")},
        {"guid", Json(guid)},
        {"needDiv", Json("0")},
        {"origPage", Json(ipa::fmt("Software-{}", app.id))},
        {"origPageLocation", Json("Buy")},
        {"price", Json("0")},
        {"pricingParameters", Json(pricing)},
        {"productType", Json("C")},
        {"salableAdamId", Json(app.id)},
    });
    BackendRequest request;
    request.method = "POST";
    request.url = url;
    request.headers = headers;
    request.parameters = &parameters;
    request.response_format = "plist";
    Response response = backend.send_purchase(request);
    PurchaseResponse result = response.plist_as(false, decode_purchase_response);
    if (result.failure_type == "2059") {
        Error error(kTemporarilyUnavailable);
        error.set("temporarily_unavailable", "1");
        throw error;
    }
    if (result.customer_message == "Subscription Required") bail(ErrorKind::SubscriptionRequired, "subscription required");
    if (result.failure_type == "2034" || result.failure_type == "2042" || result.failure_type == "1008" ||
        result.customer_message == "Your password has changed.") {
        throw_password_token_expired();
    }
    if (result.failure_type == "5002") bail(ErrorKind::LicenseAlreadyExists, "license already exists");
    if (!result.failure_type.empty()) {
        const std::string& reason = result.customer_message.empty() ? result.failure_type : result.customer_message;
        Error error(ErrorKind::StorePurchaseError, ipa::fmt("Apple purchase failed: {}", reason));
        error.set("failure_type", result.failure_type);
        error.set("customer_message", result.customer_message);
        throw error;
    }
    if (response.status == 500) bail(ErrorKind::LicenseAlreadyExists, "license already exists");
    if (result.jingle_doc_type != "purchaseSuccess" || result.status != 0) bail("failed to purchase app");
}

bool is_temporarily_unavailable(const Error& error) { return !error.field("temporarily_unavailable").empty(); }

}  // namespace

HardwareId store_hardware_id() {
    return with_context("read Store hardware identity", [] { return hardware_mac_address(); });
}

void throw_password_token_expired() { bail(ErrorKind::PasswordTokenExpired, "password token is expired"); }

std::string random_correlation_key() {
    uint8_t bytes[16];
    with_context("generate purchase correlation key", [&] { crypto::random_bytes(bytes, sizeof(bytes)); });
    bytes[6] = uint8_t((bytes[6] & 0x0f) | 0x40);
    bytes[8] = uint8_t((bytes[8] & 0x3f) | 0x80);
    std::string hex = hex_upper(BytesView(bytes, 16));
    return ipa::fmt("{}-{}-{}-{}-{}", hex.substr(0, 8), hex.substr(8, 4), hex.substr(12, 4), hex.substr(16, 4),
                       hex.substr(20));
}

NativePurchaseBackend NativePurchaseBackend::open_in(const std::string& state_directory) {
    NativePurchaseBackend backend;
    backend.hardware_id_ = store_hardware_id();
    std::shared_ptr<Transport> transport = Transport::with_cookies(state_directory);
    backend.sender_ = [transport](const Request& request) { return transport->send_store(request); };
    backend.state_directory_ = state_directory;
    return backend;
}

NativePurchaseBackend NativePurchaseBackend::with_sender(HardwareId hardware_id, Sender sender) {
    NativePurchaseBackend backend;
    backend.hardware_id_ = hardware_id;
    backend.sender_ = std::move(sender);
    return backend;
}

Response NativePurchaseBackend::send_purchase(const BackendRequest& request) const {
    if (request.method != "POST" || request.body) bail("invalid native purchase request");
    Url url = with_context("invalid purchase URL", [&] { return Url::parse(request.url); });
    if (url.host().empty()) bail("purchase URL has no host");
    const std::string& host = url.host();
    std::optional<std::string_view> pod;
    constexpr std::string_view kPodSuffix = "-buy.itunes.apple.com";
    if (host.starts_with('p') && host.ends_with(kPodSuffix) && host.size() >= 1 + kPodSuffix.size()) {
        pod = std::string_view(host).substr(1, host.size() - 1 - kPodSuffix.size());
    }
    if (url.scheme() != "https" || url.path() != kPurchasePath || url.query() ||
        !(host == "buy.itunes.apple.com" || (pod && all_digits_nonempty(*pod)))) {
        bail("unsupported native purchase URL");
    }
    if (!request.parameters) bail("native purchase parameters are missing");
    Json parameters = *request.parameters;
    if (!parameters.is_object()) bail("native purchase parameters must be a dictionary");
    parameters.set("hasBeenAuthedForBuy", Json(true));
    parameters.set("clientCorrelationKey", Json(random_correlation_key()));
    Bytes body = with_context("encode native purchase plist", [&] { return encode_store_plist(parameters); });
    http::Headers headers = request.headers;
    headers.set("User-Agent", kPurchaseUserAgent);
    headers.set("Accept-Encoding", "br, gzip, deflate");
    headers.set("Accept-Language", "en");
    headers.set("X-Apple-Client-Application", "me.majd.ipatool");
    headers.set("X-Apple-TZ", "0");
    headers.set("Content-Length", std::to_string(body.size()));
    Request outgoing;
    outgoing.method = "POST";
    outgoing.url = url;
    outgoing.headers = std::move(headers);
    outgoing.body = std::move(body);
    outgoing.no_redirects = request.no_redirects;
    outgoing.timeout = request.timeout;
    return send_store_request_with_amd(state_directory_, hardware_id_, sender_, outgoing);
}

void purchase(const PurchaseBackend& backend, const Account& account, const App& app,
              std::optional<Platform> platform) {
    if (app.id <= 0) bail("an app ID is required to purchase a license");
    if (app.price > 0.0) {
        Error error(ErrorKind::PaidAppUnsupported, "purchasing paid apps is not supported");
        error.set("price", ipa::fmt("{}", app.price));
        throw error;
    }
    try {
        purchase_with_pricing(backend, account, app, "STDQ");
        return;
    } catch (Error& error) {
        if (platform != Platform::Macos && is_temporarily_unavailable(error)) {
            // fall through to GAME pricing
        } else {
            error.context("failed to purchase item with param STDQ");
            throw;
        }
    }
    with_context("failed to purchase item with param GAME",
                 [&] { purchase_with_pricing(backend, account, app, "GAME"); });
}

}  // namespace ipa::store
