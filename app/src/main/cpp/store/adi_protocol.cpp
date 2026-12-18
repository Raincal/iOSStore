#include "store/adi_protocol.h"

#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"
#include "store/auth.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

constexpr size_t kMaxChallengeLen = 64 << 10;
constexpr uint32_t kMaxProvisioningSteps = 2;

std::mutex g_factory_mutex;
AmdProviderFactory& factory_slot() {
    static AmdProviderFactory factory;
    return factory;
}

Bytes decode_plist_field(const Plist& dict, const char* key) {
    const Plist* value = dict.get(key);
    if (value) {
        if (const std::string* text = value->as_string()) {
            Bytes bytes = with_context_lazy([&] { return ipa::fmt("decode {}", key); },
                                            [&] { return base64_decode(str::trim(*text)); });
            if (bytes.empty()) bail(ipa::fmt("{} decoded to empty bytes", key));
            return bytes;
        }
        if (const Bytes* data = value->as_data(); data && !data->empty()) return *data;
    }
    bail(ipa::fmt("Store provisioning response missing {}", key));
}

std::string_view trim_view(std::string_view text) { return trim_unicode(text); }

}  // namespace

std::mutex& adi_state_lock() {
    static std::mutex lock;
    return lock;
}

void set_amd_provider_factory(AmdProviderFactory factory) {
    std::lock_guard lock(g_factory_mutex);
    factory_slot() = std::move(factory);
}

std::unique_ptr<adi::AmdProvider> open_amd_provider(const std::string& state_dir) {
    AmdProviderFactory factory;
    {
        std::lock_guard lock(g_factory_mutex);
        factory = factory_slot();
    }
    if (factory) return factory(state_dir);
    return adi::open_default_machine(state_dir);
}

void throw_device_provisioning_required(std::string_view action) {
    Error error(ErrorKind::DeviceProvisioningRequired,
                ipa::fmt("Apple requested an unhandled or repeated Store AMD action (X-Apple-AMD-Action: {})",
                            action));
    error.set("action", std::string(action));
    throw error;
}

void validate_finish_url(const Url& url) {
    if (url.scheme() != "https" || !url.username().empty() || url.password() || url.fragment() ||
        (url.port() && *url.port() != 443)) {
        bail("unsupported ADI provisioning endpoint: invalid HTTPS URL");
    }
    if (!str::iequals(url.host(), "auth.itunes.apple.com")) {
        bail(ipa::fmt("unsupported ADI provisioning host {}", url.host()));
    }
}

bool is_store_amd_url(const Url& url) {
    if (url.scheme() != "https") return false;
    std::string host = str::lower(url.host());
    if (host == "auth.itunes.apple.com" || host == "buy.itunes.apple.com" ||
        host == "downloaddispatch.itunes.apple.com")
        return true;
    constexpr std::string_view kPodSuffix = "-buy.itunes.apple.com";
    if (host.ends_with(kPodSuffix)) {
        std::string_view pod = std::string_view(host).substr(0, host.size() - kPodSuffix.size());
        if (pod.size() < 2 || pod[0] != 'p') return false;
        for (char c : pod.substr(1)) {
            if (c < '0' || c > '9') return false;
        }
        return true;
    }
    return false;
}

std::optional<std::string_view> amd_action_from_customer_message(std::string_view message) {
    std::string_view rest = trim_view(message);
    if (!rest.starts_with("AMD-Action:")) return std::nullopt;
    rest.remove_prefix(11);
    size_t colon = rest.rfind(':');
    std::string_view action = trim_view(colon == std::string_view::npos ? rest : rest.substr(colon + 1));
    if (action.empty()) return std::nullopt;
    return action;
}

adi::AmdHeaders provision_store(const Sender& sender, const std::string& guid, adi::AmdProvider& provider,
                                const Url& finish_url, std::string_view challenge_b64) {
    validate_finish_url(finish_url);
    std::string_view trimmed = trim_view(challenge_b64);
    if (trimmed.empty() || trimmed.size() > kMaxChallengeLen) bail("invalid Store provisioning challenge length");
    Bytes spim = with_context("decode X-Apple-AMD-Data provisioning challenge", [&] { return base64_decode(trimmed); });
    auto [cpim, session] = provider.start_provisioning(spim);
    try {
        Plist body = Plist::dictionary();
        body.set("clientData", Plist(base64_encode(cpim)));
        body.set("guid", Plist(guid));
        Bytes body_bytes = with_context("serialize otp/1.5/finish plist", [&] { return body.to_xml(); });
        Request request;
        request.method = "POST";
        request.url = finish_url;
        request.headers.set("Accept", "*/*");
        request.headers.set("Content-Type", "application/x-apple-plist");
        request.headers.set("User-Agent", kDefaultUserAgent);
        request.body = std::move(body_bytes);
        request.no_redirects = true;
        request.timeout = kDefaultAuthenticationTimeout;
        Response response =
            with_context("send Store ADI finish provisioning request", [&] { return sender(request); });
        if (response.status < 200 || response.status >= 300) {
            bail(ipa::fmt("Store ADI provisioning endpoint returned HTTP {}", response.status));
        }
        Plist dict = with_context("parse Store ADI finish provisioning plist", [&] {
            return response.plist_as(false, [](const Plist& value) {
                serde::map(value);
                return value;
            });
        });
        Bytes ptm = decode_plist_field(dict, "settingInfo");
        Bytes tk = decode_plist_field(dict, "transportKey");
        provider.end_provisioning(session, ptm, tk);
    } catch (...) {
        try {
            provider.destroy_provisioning(session);
        } catch (...) {
        }
        throw;
    }
    auto headers = provider.headers();
    if (!headers) bail("Store ADI remained unprovisioned after finish handshake");
    return *headers;
}

AmdActionOutcome handle_amd_action(const Sender& sender, const std::string& guid, adi::AmdProvider& provider,
                                   const Url& finish_url, std::string_view action,
                                   std::optional<std::string_view> challenge, uint32_t& steps) {
    std::string_view normalized = trim_view(action);
    while (normalized.starts_with(':')) normalized.remove_prefix(1);
    size_t colon = normalized.rfind(':');
    if (colon != std::string_view::npos) normalized = normalized.substr(colon + 1);
    normalized = trim_view(normalized);
    if (normalized.empty()) return {};

    steps += 1;
    if (steps > kMaxProvisioningSteps) throw_device_provisioning_required(normalized);

    auto usable_challenge = [&]() -> std::optional<std::string_view> {
        if (challenge && !trim_view(*challenge).empty()) return challenge;
        return std::nullopt;
    };
    if (str::iequals(normalized, "RP")) {
        provider.erase_provisioning();
        if (auto spim = usable_challenge()) {
            provision_store(sender, guid, provider, finish_url, *spim);
            return {true, false};
        }
        return {true, true};
    }
    if (str::iequals(normalized, "SP")) {
        auto spim = usable_challenge();
        if (!spim) throw_device_provisioning_required(normalized);
        provision_store(sender, guid, provider, finish_url, *spim);
        return {true, false};
    }
    throw_device_provisioning_required(normalized);
}

Response send_store_request_with_amd(const std::optional<std::string>& state_directory,
                                     const std::array<uint8_t, 6>& hardware_id, const Sender& sender,
                                     const Request& request, const std::optional<Url>& finish_url_override) {
    if (!state_directory) return sender(request);
    if (!is_store_amd_url(request.url)) return sender(request);
    std::string guid = guid_for(hardware_id);
    Url finish_url = finish_url_override ? *finish_url_override : Url::parse(kDefaultFinishProvisioningUrl);
    if (finish_url_override) validate_finish_url(finish_url);

    std::lock_guard guard(adi_state_lock());
    std::unique_ptr<adi::AmdProvider> provider =
        with_context("initialize Store ADI device proof", [&] { return open_amd_provider(*state_directory); });
    uint32_t provisioning_steps = 0;
    bool omit_amd_once = false;
    for (;;) {
        Request attempt = request;
        attempt.headers.remove(kAmdHeader);
        attempt.headers.remove(kAmdMHeader);
        bool omit = std::exchange(omit_amd_once, false);
        if (!omit) {
            auto amd = with_context("generate Store ADI proof", [&] { return provider->headers(); });
            if (amd) {
                if (!valid_header_value(amd->amd) || !valid_header_value(amd->amd_m))
                    bail("failed to parse header value");
                attempt.headers.set(kAmdHeader, amd->amd);
                attempt.headers.set(kAmdMHeader, amd->amd_m);
            }
        }
        Response response = sender(attempt);

        std::optional<std::string_view> challenge;
        if (const std::string* value = response.header(kAmdDataHeader)) {
            std::string_view trimmed = trim_view(*value);
            if (!trimmed.empty()) challenge = trimmed;
        }
        if (const std::string* value = response.header(kAmdActionHeader)) {
            std::string_view action = trim_view(*value);
            if (!action.empty()) {
                AmdActionOutcome outcome =
                    handle_amd_action(sender, guid, *provider, finish_url, action, challenge, provisioning_steps);
                if (outcome.retry) {
                    omit_amd_once = outcome.omit_amd_once;
                    continue;
                }
            }
        }
        std::optional<std::string> message_action;
        try {
            Plist dict = response.plist_as(false, [](const Plist& value) {
                serde::map(value);
                return value;
            });
            if (const Plist* message = dict.get("customerMessage")) {
                if (const std::string* text = message->as_string()) {
                    if (auto action = amd_action_from_customer_message(*text)) message_action = std::string(*action);
                }
            }
        } catch (const Error&) {
        }
        if (message_action) {
            AmdActionOutcome outcome =
                handle_amd_action(sender, guid, *provider, finish_url, *message_action, challenge, provisioning_steps);
            if (outcome.retry) {
                omit_amd_once = outcome.omit_amd_once;
                continue;
            }
        }
        return response;
    }
}

}  // namespace ipa::store
