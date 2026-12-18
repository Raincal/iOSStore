// Certificate and setup-message exchange for Apple's SAP signer
// (port of ipatool-rs sap_protocol.rs).
#pragma once

#include <memory>
#include <optional>
#include <string>

#include "core/bytes.h"
#include "core/url.h"

namespace ipa::sap {

struct SapRequest {
    std::string method;  // "GET" or "POST"
    Url url;
    const char* user_agent = nullptr;
    const char* content_type = nullptr;  // optional
    std::optional<Bytes> body;
};

struct SapResponse {
    int status = 0;
    Bytes body;
};

class SapHttpClient {
public:
    virtual ~SapHttpClient() = default;
    virtual SapResponse send(SapRequest request) = 0;
};

// ipa::http-backed client (ReqwestSapClient): 30 s timeout, bounded bodies.
class HttpSapClient final : public SapHttpClient {
public:
    SapResponse send(SapRequest request) override;
};

class SapProtocol {
public:
    explicit SapProtocol(std::shared_ptr<SapHttpClient> client) : client_(std::move(client)) {}
    Bytes certificate(const Url& endpoint) const;
    Bytes exchange(const Url& endpoint, BytesView input) const;

private:
    std::shared_ptr<SapHttpClient> client_;
};

namespace detail {
extern const char* const kSapUserAgent;
constexpr size_t kMaxSetupBody = size_t(1) << 20;
void validate_endpoint(const Url& url);
Bytes parse_response(const SapResponse& response, const char* key);
Bytes encode_plist_bytes(const char* key, BytesView bytes);
Bytes plist_bytes(BytesView document, const char* key);
}  // namespace detail

}  // namespace ipa::sap
