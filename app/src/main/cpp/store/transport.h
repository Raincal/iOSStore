// Shared Store HTTP transport and typed response decoding (transport.rs).
//
// All traffic goes through ipa::http (the platform client keeps no cookies and
// does not follow redirects when asked not to); this layer owns the per-state-
// directory cookie jar, manual redirects with header stripping, Store response
// body bounds and the Apple plist envelope normalization.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/bytes.h"
#include "core/error.h"
#include "core/http.h"
#include "core/json.h"
#include "core/plist.h"
#include "core/url.h"

namespace ipa::store {

using Milliseconds = std::chrono::milliseconds;
inline constexpr Milliseconds kDefaultAuthenticationTimeout{30000};
inline constexpr size_t kMaxStoreResponseBody = size_t(32) << 20;

struct Request {
    std::string method = "GET";
    Url url;
    http::Headers headers;
    std::optional<Bytes> body;
    bool no_redirects = false;
    std::optional<Milliseconds> timeout;

    static Request get(Url url) {
        Request request;
        request.url = std::move(url);
        return request;
    }
};

struct Response {
    int status = 0;
    // Lower-case names; repeated fields joined with ", ".
    std::map<std::string, std::string> headers;
    std::vector<std::string> set_cookie_headers;
    // Go's http.Response.ContentLength: -1 when the wire length is unknown.
    int64_t content_length = -1;
    Bytes body;

    const std::string* header(std::string_view key) const;
    // "App Store returned HTTP <status>" outside 2xx.
    void ensure_success() const;
    // serde_json::from_slice (context "failed to decode JSON response").
    Json json() const;
    // Untyped plist::Value decode with the Store envelope/status rules.
    Plist plist(bool authentication) const;
    // Typed decode: `decode` throws on serde type mismatches, which are reported
    // like the Rust deserializer errors.
    template <typename F>
    auto plist_as(bool authentication, F&& decode) const -> decltype(decode(std::declval<const Plist&>()));
    template <typename F>
    auto json_as(F&& decode) const -> decltype(decode(std::declval<const Json&>()));

    Error unexpected_authentication(std::string_view reason) const;
    [[noreturn]] void decode_failure(bool authentication, const Error& error) const;
};

using Sender = std::function<Response(const Request&)>;

// Store request bodies are recursively key-sorted XML plists (matches the guest).
Bytes encode_store_plist(const Json& parameters);
Bytes normalize_plist_body(BytesView body);
bool looks_like_plist(BytesView body);
std::string body_snippet(BytesView body);
// Debug log line: method, scheme and host only (no credentials, path or query).
std::string verbose_http_line(const std::string& method, const Url& url, const std::string& status, int64_t elapsed_ms);
bool is_authentication_redirect(int status);
bool allowed_store_api_redirect(const Url& url);

struct CookieJar;

class Transport {
public:
    // Transport::new(): no cookies, follows redirects unless no_redirects.
    static std::shared_ptr<Transport> create();
    // Shares one in-memory jar per (canonical) state directory.
    static std::shared_ptr<Transport> with_cookies(const std::string& state_directory);

    Response send(const Request& request);
    // Bounded Store API responses (32 MiB), Store-only redirect destinations.
    Response send_store(const Request& request);
    // send_store with an explicit body limit (tests).
    Response send_store_with_limit(const Request& request, size_t limit);
    // Setup endpoints: bodies only for HTTP 200, at most `max_body` bytes.
    Response send_bounded(const Request& request, size_t max_body);

    // Streaming GET with manual redirects and the shared cookie jar.
    // `cancellable` adds the operation checks and 15 s connect / 30 s read
    // timeouts of stream_get_async.
    std::unique_ptr<http::StreamResponse> stream_get(Url url, http::Headers headers,
                                                     std::optional<Milliseconds> timeout,
                                                     bool cancellable = false);

    // Test helpers.
    std::optional<std::string> cookie_header(const Url& url) const;
    bool shares_jar_with(const Transport& other) const { return jar_ && jar_ == other.jar_; }

private:
    enum class Policy { Unbounded, Sap, Store };
    Response send_with_policy(const Request& request, Policy policy, size_t limit);
    Response send_with_cookies(const Request& request, Policy policy, size_t limit);
    void save_cookies(const Url& url, const http::Headers& response_headers, const char* context);

    std::shared_ptr<CookieJar> jar_;
};

// --- template implementations ------------------------------------------------

template <typename F>
auto Response::plist_as(bool authentication, F&& decode) const -> decltype(decode(std::declval<const Plist&>())) {
    Plist value = plist(authentication);
    try {
        return decode(value);
    } catch (const Error& error) {
        decode_failure(authentication, error);
    }
}

template <typename F>
auto Response::json_as(F&& decode) const -> decltype(decode(std::declval<const Json&>())) {
    Json value = json();
    try {
        return decode(value);
    } catch (Error& error) {
        error.context("failed to decode JSON response");
        throw;
    }
}

}  // namespace ipa::store
