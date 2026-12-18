#include "store/auth.h"

#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"
#include "sap/sap_signer.h"
#include "store/adi_protocol.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

constexpr std::string_view kAuthPath = "/WebObjects/MZFinance.woa/wa/authenticate";
constexpr std::string_view kNativeAuthHost = "auth.itunes.apple.com";
constexpr std::string_view kNativeAuthPath = "/auth/v1/native";
constexpr std::string_view kNativeFastAuthPath = "/auth/v1/native/fast";
constexpr const char* kFallbackAuthEndpoint = "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate";
constexpr const char* kFallbackSapSetup = "https://fpinit.itunes.apple.com/v1/signSapSetup/legacy";
constexpr const char* kFallbackSapCertificate = "https://s.mzstatic.com/sap/setupCert.plist";

struct UrlBag {
    std::optional<std::string> auth_endpoint, amd_finish_url, setup_url, certificate_url, version;
};

UrlBag decode_bag_fields(const Plist& dict) {
    UrlBag bag;
    bag.auth_endpoint = serde::optional_string_field(dict, "authenticateAccount");
    bag.amd_finish_url = serde::optional_string_field(dict, "amd-finish-provisioning");
    bag.setup_url = serde::optional_string_field(dict, "sign-sap-setup");
    bag.certificate_url = serde::optional_string_field(dict, "sign-sap-setup-cert");
    bag.version = serde::optional_string_field(dict, "sign-sap-version");
    return bag;
}

// BagResponse deserialization + into_url_bag.
UrlBag decode_bag(const Plist& value) {
    serde::map(value);
    UrlBag outer = decode_bag_fields(value);
    const Plist* inner_value = value.get("urlBag");
    if (!inner_value) return outer;
    serde::map(*inner_value);
    UrlBag inner = decode_bag_fields(*inner_value);
    if (!inner.auth_endpoint) inner.auth_endpoint = outer.auth_endpoint;
    if (!inner.amd_finish_url) inner.amd_finish_url = outer.amd_finish_url;
    if (!inner.setup_url) inner.setup_url = outer.setup_url;
    if (!inner.certificate_url) inner.certificate_url = outer.certificate_url;
    if (!inner.version) inner.version = outer.version;
    return inner;
}

uint32_t parse_u32(std::string_view text) {
    std::string_view digits = text;
    if (!digits.empty() && digits[0] == '+') digits.remove_prefix(1);
    if (digits.empty()) bail("cannot parse integer from empty string");
    uint64_t value = 0;
    for (char c : digits) {
        if (c < '0' || c > '9') bail("invalid digit found in string");
        value = value * 10 + uint64_t(c - '0');
        if (value > UINT32_MAX) bail("number too large to fit in target type");
    }
    return uint32_t(value);
}

SapConfig config_from_bag(const UrlBag& bag) {
    SapConfig config;
    config.auth_endpoint = with_context("invalid authentication endpoint in bag",
                                        [&] { return Url::parse(bag.auth_endpoint.value_or(kFallbackAuthEndpoint)); });
    config.amd_finish_url = with_context("invalid AMD finish provisioning endpoint in bag", [&] {
        return Url::parse(bag.amd_finish_url.value_or(kDefaultFinishProvisioningUrl));
    });
    config.setup_url = with_context("invalid SAP setup endpoint in bag",
                                    [&] { return Url::parse(bag.setup_url.value_or(kFallbackSapSetup)); });
    config.certificate_url = with_context("invalid SAP setup certificate endpoint in bag", [&] {
        return Url::parse(bag.certificate_url.value_or(kFallbackSapCertificate));
    });
    config.version = with_context("invalid SAP version in bag", [&] { return parse_u32(bag.version.value_or("200")); });
    sap::validate_sap_config(config);
    if (!is_native_auth_endpoint(config.auth_endpoint)) config.auth_endpoint.set_path(std::string(kAuthPath) + "/");
    return config;
}

bool is_ascii_digits(std::string_view text) {
    for (char c : text) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

}  // namespace

std::string normalize_auth_code(std::string_view code) {
    if (code.empty()) return {};
    std::string_view trimmed = trim_unicode(code);
    if (trimmed.starts_with("\x1b[200~") && trimmed.substr(6).ends_with("\x1b[201~")) {
        trimmed = trimmed.substr(6, trimmed.size() - 12);
    }
    // Remove every Unicode whitespace character.
    std::string normalized;
    std::string pending;
    for (size_t pos = 0; pos < trimmed.size();) {
        size_t start = pos;
        ++pos;
        while (pos < trimmed.size() && (uint8_t(trimmed[pos]) & 0xc0) == 0x80) ++pos;
        std::string_view ch = trimmed.substr(start, pos - start);
        if (trim_unicode(ch).empty()) continue;
        normalized.append(ch);
    }
    if (normalized.size() != 6 || !is_ascii_digits(normalized)) bail("2FA code must contain exactly six digits");
    return normalized;
}

const char* phone_number_storefront(std::string_view apple_id) {
    std::string number;
    for (char c : trim_unicode(apple_id)) {
        if (c != ' ' && c != '-') number += c;
    }
    bool international = false;
    if (number.starts_with("+")) {
        number.erase(0, 1);
        international = true;
    } else if (number.starts_with("00")) {
        number.erase(0, 2);
        international = true;
    }
    if (!is_ascii_digits(number)) return nullptr;
    if (number.size() == 13 && number.starts_with("861")) return "143465";
    if (number.size() == 12 && number.starts_with("91")) {
        number.erase(0, 2);
    } else if (international) {
        return nullptr;
    }
    if (number.size() == 11 && number.starts_with("1")) return "143465";
    if (!international && number.size() == 11 && number.starts_with("0")) number.erase(0, 1);
    if (number.size() == 10 && number[0] >= '6' && number[0] <= '9') return "143467";
    return nullptr;
}

bool is_native_auth_endpoint(const Url& url) { return str::iequals(url.host(), kNativeAuthHost); }

void validate_auth_endpoint(const Url& url) {
    if (url.scheme() != "https" || url.host().empty() || !url.username().empty() || url.password() ||
        url.fragment() || (url.port() && *url.port() != 443) || url.path().find('%') != std::string::npos) {
        bail("invalid authentication endpoint");
    }
    std::string host = str::lower(url.host());
    std::string_view path = url.path();
    while (path.ends_with('/')) path.remove_suffix(1);
    bool valid = false;
    if (host == kNativeAuthHost) {
        valid = path == kNativeAuthPath || path == kNativeFastAuthPath;
    } else if (host == "buy.itunes.apple.com" || host.ends_with("-buy.itunes.apple.com")) {
        valid = path == kAuthPath;
    }
    if (!valid) bail("unsupported authentication endpoint");
}

Url resolve_auth_redirect(const Url& endpoint, std::string_view location) {
    if (str::trim(location).empty()) bail("invalid authentication redirect location");
    Url destination =
        with_context("invalid authentication redirect location", [&] { return endpoint.join(str::trim(location)); });
    with_context("invalid authentication redirect", [&] { validate_auth_endpoint(destination); });
    return destination;
}

SapConfig sap_config_from_bag_response(const Response& response) {
    UrlBag bag = response.plist_as(false, [](const Plist& value) { return decode_bag(value); });
    return config_from_bag(bag);
}

SapConfig sap_config_from_bag_plist(const Plist& value) {
    UrlBag bag = with_context("invalid Store URL bag", [&] { return decode_bag(value); });
    return config_from_bag(bag);
}

}  // namespace ipa::store
