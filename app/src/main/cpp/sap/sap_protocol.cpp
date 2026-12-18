#include "sap/sap_protocol.h"

#include <chrono>
#include "core/fmt.h"

#include "core/error.h"
#include "core/http.h"
#include "core/plist.h"

namespace ipa::sap {
namespace {

constexpr const char* kCertificateKey = "sign-sap-setup-cert";
constexpr const char* kBufferKey = "sign-sap-setup-buffer";
constexpr size_t kMaxSetupRequestBody = size_t(1) << 20;

}  // namespace

namespace detail {

const char* const kSapUserAgent = "Configurator/2.21 (Macintosh; OS X 27.0.1; 26A434) AppleWebKit/0625.2.5.11.6";

void validate_endpoint(const Url& url) {
    if (url.scheme() != "https" || url.host().empty() || !url.username().empty() || url.password().has_value()) {
        bail("SAP endpoint must be an absolute HTTPS URL");
    }
}

Bytes parse_response(const SapResponse& response, const char* key) {
    if (response.status != 200) bailf("apple returned HTTP {}", response.status);
    if (response.body.size() > kMaxSetupBody) bailf("apple response exceeds {} bytes", kMaxSetupBody);
    return plist_bytes(response.body, key);
}

Bytes encode_plist_bytes(const char* key, BytesView bytes) {
    Plist dictionary = Plist::dictionary();
    dictionary.set(key, Plist(Bytes(bytes.begin(), bytes.end())));
    return dictionary.to_xml();
}

Bytes plist_bytes(BytesView document, const char* key) {
    Plist values = with_context("decode Apple plist", [&] { return Plist::parse(document); });
    const Plist* value = values.as_dictionary() ? values.get(key) : nullptr;
    const Bytes* data = value ? value->as_data() : nullptr;
    if (!data || data->empty()) bailf("Apple plist is missing {}", key);
    return *data;
}

}  // namespace detail

SapResponse HttpSapClient::send(SapRequest request) {
    if (request.body && request.body->size() > kMaxSetupRequestBody)
        bailf("Store request body exceeds {} bytes", kMaxSetupRequestBody);
    http::Request host_request;
    host_request.method = request.method;
    host_request.url = request.url.str();
    host_request.timeout = std::chrono::milliseconds(30'000);
    host_request.headers.set("User-Agent", request.user_agent);
    if (request.content_type) host_request.headers.set("Content-Type", request.content_type);
    host_request.body = std::move(request.body);
    http::Response response = with_context("send SAP request", [&] {
        try {
            return http::send(host_request, detail::kMaxSetupBody);
        } catch (const Error& error) {
            // Keep the Rust transport's SAP body-limit message.
            if (error.root().starts_with("HTTP response body exceeds") && !error.is(ErrorKind::Network) &&
                !error.is(ErrorKind::Cancelled)) {
                bailf("Apple response exceeds {} bytes", detail::kMaxSetupBody);
            }
            throw;
        }
    });
    SapResponse result;
    result.status = response.status;
    // Like the Rust SAP body policy, non-200 bodies are not kept.
    if (response.status == 200) result.body = std::move(response.body);
    return result;
}

Bytes SapProtocol::certificate(const Url& endpoint) const {
    detail::validate_endpoint(endpoint);
    SapResponse response = with_context("fetch SAP certificate", [&] {
        return client_->send(SapRequest{"GET", endpoint, detail::kSapUserAgent, nullptr, std::nullopt});
    });
    return with_context("fetch SAP certificate", [&] { return detail::parse_response(response, kCertificateKey); });
}

Bytes SapProtocol::exchange(const Url& endpoint, BytesView input) const {
    detail::validate_endpoint(endpoint);
    Bytes envelope =
        with_context("encode SAP setup message", [&] { return detail::encode_plist_bytes(kBufferKey, input); });
    SapResponse response = with_context("exchange SAP setup message", [&] {
        return client_->send(
            SapRequest{"POST", endpoint, detail::kSapUserAgent, "application/x-plist", std::move(envelope)});
    });
    return with_context("exchange SAP setup message", [&] { return detail::parse_response(response, kBufferKey); });
}

}  // namespace ipa::sap
