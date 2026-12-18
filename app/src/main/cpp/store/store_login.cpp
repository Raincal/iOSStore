#include "store/store_login.h"

#include <cerrno>
#include "core/fmt.h"
#include <mutex>

#include "core/error.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/timeutil.h"
#include "sap/sap_signer.h"
#include "store/adi_protocol.h"
#include "store/auth.h"
#include "store/serde.h"
#include "store/sap_scope.inl"
#include "store/store_purchase.h"

namespace ipa::store {

namespace {

constexpr std::string_view kBadLogin = "MZFinance.BadLogin.Configurator_message";
constexpr std::string_view kAccountDisabled = "Your account is disabled.";
constexpr size_t kMaxRedirects = 4;
constexpr size_t kMaxHttpAttempts = 3;

struct LoginDialog {
    std::string message;
    std::string explanation;
};

struct LoginResponse {
    std::string failure_type;
    std::string customer_message;
    std::optional<LoginDialog> dialog;
    std::string account_email;
    std::string first_name;
    std::string last_name;
    std::string directory_services_id;
    std::string password_token;

    ~LoginResponse() { secure_zero(password_token); }

    std::optional<std::string> dialog_message() const {
        if (!dialog) return std::nullopt;
        std::string message(trim_unicode(dialog->message));
        std::string explanation(trim_unicode(dialog->explanation));
        if (!message.empty() && !explanation.empty() && message != explanation)
            return ipa::fmt("{}: {}", message, explanation);
        if (!message.empty()) return message;
        if (!explanation.empty()) return explanation;
        return std::nullopt;
    }
};

LoginResponse decode_login_response(const Plist& value) {
    serde::map(value);
    LoginResponse result;
    result.failure_type = serde::string_or_int_field(value, "failureType");
    result.customer_message = serde::string_field(value, "customerMessage");
    if (const Plist* dialog = value.get("dialog")) {
        serde::map(*dialog);
        result.dialog = LoginDialog{serde::string_field(*dialog, "message"), serde::string_field(*dialog, "explanation")};
    }
    if (const Plist* account = value.get("accountInfo")) {
        serde::map(*account);
        result.account_email = serde::string_field(*account, "appleId");
        if (const Plist* address = account->get("address")) {
            serde::map(*address);
            result.first_name = serde::string_field(*address, "firstName");
            result.last_name = serde::string_field(*address, "lastName");
        }
    }
    result.directory_services_id = serde::string_or_int_field(value, "dsPersonId");
    result.password_token = serde::string_field(value, "passwordToken");
    return result;
}

bool retryable_status(int status) {
    return status == 204 || status == 403 || status == 404 || status == 429 || status >= 500;
}

bool retryable_transport_error(const Error& error) {
    if (error.is(ErrorKind::Network)) {
        std::string flavor = error.field("network");
        if (flavor == "timeout" || flavor == "eof" || flavor == "reset" || flavor == "broken_pipe") return true;
    }
    if (error.is(ErrorKind::Io)) {
        int err = error.os_error();
        if (err == ETIMEDOUT || err == ECONNRESET || err == EPIPE) return true;
    }
    return false;
}

std::chrono::milliseconds retry_delay(const Response& response, size_t retry) {
    return retry_delay_at(response, retry, timeutil::now());
}

Response send_with_retries(const AuthenticationBackend& backend, const BackendRequest& request,
                           const ActionSigner& signer, const SleepFunction& sleep) {
    std::vector<std::string> outcomes;
    for (size_t retry = 0; retry < kMaxHttpAttempts; ++retry) {
        op::check();
        std::optional<Response> response;
        std::optional<Error> failure;
        try {
            response = backend.send_authentication(request, signer);
        } catch (...) {
            failure = current_error();
        }
        if (response) {
            bool accepted = response->header(kAmdActionHeader) != nullptr || !retryable_status(response->status);
            if (!accepted) {
                try {
                    response->plist_as(true, decode_login_response);
                    accepted = true;
                } catch (const Error&) {
                }
            }
            if (accepted) return std::move(*response);
            outcomes.push_back(ipa::fmt("HTTP {}", response->status));
            if (retry + 1 == kMaxHttpAttempts) {
                bail(ipa::fmt("authentication request failed after {} attempts ({})", kMaxHttpAttempts,
                                 str::join(outcomes, ", ")));
            }
            sleep(retry_delay(*response, retry));
            continue;
        }
        if (!retryable_transport_error(*failure)) {
            failure->context("authentication request failed");
            throw *failure;
        }
        outcomes.push_back("transport error");
        if (retry + 1 == kMaxHttpAttempts) {
            failure->context(ipa::fmt("authentication request failed after {} attempts ({})", kMaxHttpAttempts,
                                         str::join(outcomes, ", ")));
            throw *failure;
        }
        sleep(std::chrono::milliseconds(10000ll << retry));
    }
    bail("authentication retries have a fixed positive limit");
}

void throw_auth_code_required() { bail(ErrorKind::AuthCodeRequired, "2FA code is required"); }

}  // namespace

LoginInput::~LoginInput() {
    secure_zero(password);
    secure_zero(auth_code);
}

Response AuthenticationBackend::send_amd_request(const Request&) const {
    bail("authentication backend does not support Store ADI provisioning requests");
}

std::chrono::milliseconds retry_delay_at(const Response& response, size_t retry, timeutil::Timestamp now) {
    std::chrono::milliseconds fallback(std::min<int64_t>(10000ll << retry, 30000));
    const std::string* value = response.header("retry-after");
    if (!value) return fallback;
    std::string_view trimmed = trim_unicode(*value);
    if (auto seconds = parse_rust_u64(trimmed)) {
        if (*seconds > 30) bail("Apple requested a wait longer than 30 seconds; try again later");
        return std::chrono::milliseconds(std::max<uint64_t>(*seconds, 1) * 1000);
    }
    if (auto date = timeutil::parse_http_date(trimmed)) {
        int64_t requested_ms = (*date - now.seconds) * 1000 - now.nanos / 1'000'000;
        if (requested_ms < 0) requested_ms = 0;
        if (requested_ms > 30000) bail("Apple requested a wait longer than 30 seconds; try again later");
        return std::chrono::milliseconds(std::max<int64_t>(requested_ms, 1000));
    }
    return fallback;
}

std::optional<std::string> dsid_from_set_cookies(const std::vector<std::string>& set_cookies) {
    for (const std::string& cookie : set_cookies) {
        size_t equals = cookie.find('=');
        if (equals == std::string::npos) continue;
        std::string_view name = trim_unicode(std::string_view(cookie).substr(0, equals));
        std::string_view dsid;
        if (name.starts_with("mz_at0-")) {
            dsid = name.substr(7);
        } else if (name.starts_with("mz_at_ssl-")) {
            dsid = name.substr(10);
        } else {
            continue;
        }
        if (str::all_digits(dsid)) return std::string(dsid);
    }
    return std::nullopt;
}

NativeAuthenticationBackend NativeAuthenticationBackend::open_in(const std::string& state_directory) {
    NativeAuthenticationBackend backend;
    backend.hardware_id_ = store_hardware_id();
    std::shared_ptr<Transport> transport = Transport::with_cookies(state_directory);
    backend.sender_ = [transport](const Request& request) { return transport->send_store(request); };
    backend.state_directory_ = state_directory;
    return backend;
}

NativeAuthenticationBackend NativeAuthenticationBackend::with_sender(HardwareId hardware_id, Sender sender) {
    NativeAuthenticationBackend backend;
    backend.hardware_id_ = hardware_id;
    backend.sender_ = std::move(sender);
    return backend;
}

SapConfig NativeAuthenticationBackend::sap_config() const {
    std::string guid = guid_for(hardware_id_);
    Request request = Request::get(Url::parse(ipa::fmt("https://init.itunes.apple.com/bag.xml?ix=6&guid={}", guid)));
    request.headers.set("Accept", "application/xml");
    request.headers.set("User-Agent", kDefaultUserAgent);
    request.no_redirects = true;
    request.timeout = kDefaultAuthenticationTimeout;
    Response response = with_context("request Apple URL bag", [&] { return sender_(request); });
    response.ensure_success();
    return sap_config_from_bag_response(response);
}

Response NativeAuthenticationBackend::send_authentication(const BackendRequest& request,
                                                          const ActionSigner& signer) const {
    if (request.method != "POST" || request.body || request.raw || request.response_format != "plist") {
        bail("invalid native authentication request");
    }
    Url url = with_context("invalid authentication URL", [&] { return Url::parse(request.url); });
    validate_auth_endpoint(url);
    if (!request.parameters) bail("authentication parameters are missing");
    Json parameters = *request.parameters;
    if (!parameters.is_object()) bail("authentication parameters must be a dictionary");
    std::string guid = guid_for(hardware_id_);
    const Json* guid_field = parameters.get("guid");
    if (!guid_field || !guid_field->as_string() || *guid_field->as_string() != guid) {
        bail("authentication hardware identity mismatch");
    }
    parameters.set("createSession", Json(true));
    parameters.set("credentialSource", Json(0));
    parameters.set("deviceOffersCheck", Json("true"));
    parameters.set("isSilentAuthentication", Json(false));
    parameters.set("passwordSettings", Json::object({{"free", Json("always")}, {"paid", Json("always")}}));
    Bytes body = with_context("encode authentication plist", [&] { return encode_store_plist(parameters); });
    Bytes signature = with_context("sign authentication request", [&] { return signer(body); });
    if (signature.empty()) {
        secure_zero(body);
        bail("authentication signer returned an empty signature");
    }
    http::Headers headers = request.headers;
    headers.set("User-Agent", kDefaultUserAgent);
    headers.set("Accept-Encoding", "br, gzip, deflate");
    headers.set("Accept-Language", "en");
    headers.set("X-Apple-Client-Application", "me.majd.ipatool");
    headers.set("X-Apple-TZ", "0");
    headers.set("X-Apple-ActionSignature", base64_encode(signature));
    headers.set("Content-Length", std::to_string(body.size()));
    Request outgoing;
    outgoing.method = "POST";
    outgoing.url = std::move(url);
    outgoing.headers = std::move(headers);
    outgoing.body = std::move(body);
    outgoing.no_redirects = request.no_redirects;
    outgoing.timeout = request.timeout;
    try {
        Response response = sender_(outgoing);
        secure_zero(*outgoing.body);
        return response;
    } catch (...) {
        secure_zero(*outgoing.body);
        throw;
    }
}

std::unique_ptr<adi::AmdProvider> NativeAuthenticationBackend::open_amd_provider() const {
    if (!state_directory_) return nullptr;
    return store::open_amd_provider(*state_directory_);
}

Account login(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input) {
    SapConfig config = with_context("load Store SAP configuration", [&] { return backend.sap_config(); });
    return with_sap_signer<Account>(config, backend.hardware_id(), "initialize SAP action signer",
                                    "close SAP action signer", [&](const ActionSigner& sign) {
                                        return login_with_config(backend, accounts, std::move(input), config, sign,
                                                                 [](std::chrono::milliseconds delay) { op::sleep(delay); });
                                    });
}

Account login_with_signer(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input,
                          const ActionSigner& signer) {
    SapConfig config = with_context("load Store SAP configuration", [&] { return backend.sap_config(); });
    return login_with_config(backend, accounts, std::move(input), config, signer,
                             [](std::chrono::milliseconds delay) { op::sleep(delay); });
}

Account login_with_config(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input,
                          const SapConfig& config, const ActionSigner& signer, const SleepFunction& sleep) {
    if (trim_unicode(input.email).empty() || input.password.empty()) bail("Apple ID and password are required");
    std::string auth_code = normalize_auth_code(input.auth_code);
    struct Wipe {
        std::string& text;
        ~Wipe() { secure_zero(text); }
    } wipe_code{auth_code};
    Url endpoint = config.auth_endpoint;
    size_t redirects = 0;
    size_t attempt = 1;
    uint32_t provisioning_steps = 0;
    bool omit_amd_once = false;

    // Deviation from the Rust engine: Store ADI state (adi.pb) is also guarded by
    // the process-wide ADI lock during login, because the Android app refreshes
    // tokens while parallel downloads generate AMD proofs. Lock order is always
    // REFRESH_LOCK -> ADI lock.
    std::unique_lock<std::mutex> adi_guard;
    std::unique_ptr<adi::AmdProvider> amd_provider;
    if (is_store_amd_url(endpoint)) {
        adi_guard = std::unique_lock<std::mutex>(adi_state_lock());
        amd_provider = with_context("initialize Store ADI device proof", [&] { return backend.open_amd_provider(); });
        if (!amd_provider) adi_guard.unlock();
    }
    std::string guid = guid_for(backend.hardware_id());
    Sender amd_sender = [&backend](const Request& request) { return backend.send_amd_request(request); };
    for (;;) {
        http::Headers headers;
        headers.set("Content-Type", is_native_auth_endpoint(endpoint) ? "application/x-apple-plist"
                                                                       : "application/x-www-form-urlencoded");
        if (const char* storefront = phone_number_storefront(input.email)) headers.set("X-Apple-Store-Front", storefront);
        if (!omit_amd_once && is_store_amd_url(endpoint) && amd_provider) {
            auto amd = with_context("generate Store ADI proof", [&] { return amd_provider->headers(); });
            if (amd) {
                if (!valid_header_value(amd->amd) || !valid_header_value(amd->amd_m)) bail("failed to parse header value");
                headers.set(kAmdHeader, amd->amd);
                headers.set(kAmdMHeader, amd->amd_m);
            }
        }
        omit_amd_once = false;
        std::string password = input.password + auth_code;
        Json parameters = Json::object({
            {"appleId", Json(input.email)},
            {"attempt", Json(std::to_string(attempt))},
            {"guid", Json(guid)},
            {"password", Json(password)},
            {"rmp", Json("0")},
            {"why", Json("signIn")},
        });
        secure_zero(password);
        BackendRequest request;
        request.method = "POST";
        request.url = endpoint.str();
        request.headers = headers;
        request.parameters = &parameters;
        request.response_format = "plist";
        request.no_redirects = true;
        request.timeout = kDefaultAuthenticationTimeout;
        Response response = send_with_retries(backend, request, signer, sleep);
        if (response.status >= 300 && response.status < 400) {
            if (!is_authentication_redirect(response.status)) {
                bail(ipa::fmt("unsupported authentication redirect status {}", response.status));
            }
            const std::string* location = response.header("location");
            if (!location) bail("authentication redirect is missing Location");
            if (redirects == kMaxRedirects) bail("too many authentication redirects");
            endpoint = resolve_auth_redirect(endpoint, *location);
            redirects += 1;
            continue;
        }
        std::optional<std::string_view> challenge;
        if (const std::string* value = response.header(kAmdDataHeader)) {
            std::string_view trimmed = trim_unicode(*value);
            if (!trimmed.empty()) challenge = trimmed;
        }
        if (const std::string* value = response.header(kAmdActionHeader); value && amd_provider) {
            std::string_view action = trim_unicode(*value);
            if (!action.empty()) {
                AmdActionOutcome outcome = handle_amd_action(amd_sender, guid, *amd_provider, config.amd_finish_url,
                                                             action, challenge, provisioning_steps);
                if (outcome.retry) {
                    omit_amd_once = outcome.omit_amd_once;
                    continue;
                }
            }
        }
        LoginResponse result = response.plist_as(true, decode_login_response);
        if (auto action = amd_action_from_customer_message(result.customer_message); action && amd_provider) {
            AmdActionOutcome outcome = handle_amd_action(amd_sender, guid, *amd_provider, config.amd_finish_url,
                                                         *action, challenge, provisioning_steps);
            if (outcome.retry) {
                omit_amd_once = outcome.omit_amd_once;
                continue;
            }
        }
        if (attempt == 1 && result.failure_type == "-5000") {
            attempt += 1;
            continue;
        }
        if (result.failure_type.empty() &&
            (result.customer_message == kBadLogin || result.customer_message.find("MZFinance.BadLogin") != std::string::npos)) {
            if (auth_code.empty()) throw_auth_code_required();
            bail("Apple did not complete verification; try a fresh 2FA code");
        }
        if (result.failure_type.empty() &&
            (result.customer_message == kAccountDisabled || result.customer_message.find("disabled") != std::string::npos)) {
            bail("account is disabled");
        }
        std::optional<std::string> dialog_message = result.dialog_message();
        if (!result.failure_type.empty()) {
            std::string detail;
            if (dialog_message && !dialog_message->empty()) {
                detail = *dialog_message;
            } else if (!result.customer_message.empty()) {
                detail = result.customer_message;
            } else {
                detail = result.failure_type;
            }
            bail(ipa::fmt("Apple authentication failed: {}", detail));
        }
        if (result.password_token.empty() && dialog_message) {
            bail(ipa::fmt("Apple authentication failed: {}", *dialog_message));
        }
        std::string directory_services_id = result.directory_services_id;
        if (directory_services_id.empty()) {
            if (const std::string* dsid = response.header("x-dsid"); dsid && !trim_unicode(*dsid).empty()) {
                directory_services_id = std::string(trim_unicode(*dsid));
            } else if (auto from_cookie = dsid_from_set_cookies(response.set_cookie_headers)) {
                directory_services_id = *from_cookie;
            }
        }
        if (response.status != 200 || result.password_token.empty() || directory_services_id.empty()) {
            bail(ipa::fmt("Apple returned no usable authentication response (HTTP {}): missing account credentials "
                             "or unexpected status",
                             response.status));
        }
        const std::string* storefront = response.header("x-set-apple-store-front");
        if (!storefront) storefront = response.header("x-apple-request-store-front");
        if (!storefront) bail("authentication response has no storefront header");
        Account account;
        account.email = result.account_email.empty() ? input.email : result.account_email;
        account.password_token = result.password_token;
        account.directory_services_id = directory_services_id;
        std::string name = ipa::fmt("{} {}", trim_unicode(result.first_name), trim_unicode(result.last_name));
        account.name = std::string(trim_unicode(name));
        account.store_front = *storefront;
        account.password = input.password;
        const std::string* pod = response.header("pod");
        account.pod = pod ? *pod : std::string();
        op::check();
        try {
            accounts.save(account);
        } catch (Error& error) {
            wipe(account);
            error.context("save App Store account");
            throw;
        }
        return account;
    }
}

}  // namespace ipa::store
