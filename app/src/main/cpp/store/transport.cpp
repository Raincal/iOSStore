#include "store/transport.h"

#include "core/fmt.h"
#include <mutex>

#include "core/fs.h"
#include "core/log.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/timeutil.h"
#include "store/cookies.h"
#include "store/serde.h"

namespace ipa::store {

// --- Response -----------------------------------------------------------------

const std::string* Response::header(std::string_view key) const {
    auto it = headers.find(str::lower(key));
    return it == headers.end() ? nullptr : &it->second;
}

void Response::ensure_success() const {
    if (status < 200 || status >= 300) bail(ipa::fmt("App Store returned HTTP {}", status));
}

Json Response::json() const {
    try {
        return Json::parse(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()));
    } catch (Error& error) {
        error.context("failed to decode JSON response");
        throw;
    }
}

Error Response::unexpected_authentication(std::string_view reason) const {
    // Auth response bodies can contain tokens and cookies. Never include them in errors.
    const std::string* content_type = header("content-type");
    const std::string* correlation = header("x-apple-jingle-correlation-key");
    return Error(ipa::fmt(
        "unexpected response from Apple (HTTP {}): {} (body length={}, content type={}, correlation ID={})", status,
        reason, body.size(), rust_debug_str(content_type ? *content_type : ""),
        rust_debug_str(correlation ? *correlation : "")));
}

void Response::decode_failure(bool authentication, const Error& error) const {
    if (authentication) throw unexpected_authentication("malformed authentication plist");
    bail(ipa::fmt("failed to decode property list: {}", error.full()));
}

Plist Response::plist(bool authentication) const {
    if (authentication && is_authentication_redirect(status)) {
        const std::string* location = header("location");
        if (!location || location->empty()) throw unexpected_authentication("authentication redirect is missing Location");
    }
    if (status >= 300 && status < 400) bail(ipa::fmt("redirect response (HTTP {})", status));
    if (status == 429 && !authentication) {
        bail(ipa::fmt("rate limited by Apple (HTTP 429): {}", body_snippet(body)));
    }
    Bytes normalized = normalize_plist_body(body);
    if (!looks_like_plist(normalized)) {
        if (authentication) {
            if (status == 429) throw unexpected_authentication("rate limited by Apple");
            throw unexpected_authentication("empty or non-plist authentication response");
        }
        bail(ipa::fmt("unexpected response from Apple (HTTP {}): {}", status, body_snippet(body)));
    }
    try {
        return Plist::parse(normalized);
    } catch (const Error& error) {
        decode_failure(authentication, error);
    }
}

// --- Body normalization ---------------------------------------------------------

namespace {

bool ascii_whitespace(uint8_t byte) {
    return byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r' || byte == '\f';
}

BytesView trim_ascii(BytesView bytes) {
    size_t start = 0, end = bytes.size();
    while (start < end && ascii_whitespace(bytes[start])) ++start;
    while (end > start && ascii_whitespace(bytes[end - 1])) --end;
    return bytes.subspan(start, end - start);
}

size_t find_ci(std::string_view text, std::string_view needle, size_t from) {
    if (needle.size() > text.size()) return std::string_view::npos;
    for (size_t i = from; i + needle.size() <= text.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            char a = text[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
            if (a != b) {
                match = false;
                break;
            }
        }
        if (match) return i;
    }
    return std::string_view::npos;
}

size_t rfind_ci(std::string_view text, std::string_view needle) {
    if (needle.size() > text.size()) return std::string_view::npos;
    for (size_t i = text.size() - needle.size() + 1; i-- > 0;) {
        if (find_ci(text.substr(i, needle.size()), needle, 0) == 0) return i;
    }
    return std::string_view::npos;
}

bool word_byte_at(std::string_view text, size_t pos) {
    if (pos >= text.size()) return false;
    auto byte = uint8_t(text[pos]);
    if ((byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || (byte >= '0' && byte <= '9') || byte == '_')
        return true;
    if (byte >= 0x80) return !text.substr(pos).starts_with("\xEF\xBF\xBD");
    return false;
}

// Start of "<name\b[^>]*>" (case-insensitive) and the index after its '>'.
std::optional<std::pair<size_t, size_t>> find_open_tag(std::string_view text, std::string_view name) {
    std::string open = "<" + std::string(name);
    for (size_t from = 0;;) {
        size_t start = find_ci(text, open, from);
        if (start == std::string_view::npos) return std::nullopt;
        if (word_byte_at(text, start + open.size())) {
            from = start + 1;
            continue;
        }
        size_t close = text.find('>', start + open.size());
        if (close == std::string_view::npos) return std::nullopt;
        return std::pair{start, close + 1};
    }
}

}  // namespace

Bytes normalize_plist_body(BytesView body) {
    BytesView trimmed = trim_ascii(body);
    if (trimmed.size() >= 6 && std::string_view(reinterpret_cast<const char*>(trimmed.data()), 6) == "bplist") {
        return Bytes(trimmed.begin(), trimmed.end());
    }
    std::string text = str::utf8_lossy(std::string_view(reinterpret_cast<const char*>(trimmed.data()), trimmed.size()));
    std::string_view document = text;
    if (auto tag = find_open_tag(text, "document")) {
        size_t close = find_ci(text, "</document>", tag->second);
        if (close != std::string_view::npos) document = std::string_view(text).substr(tag->second, close - tag->second);
    }
    document = trim_unicode(document);
    if (auto tag = find_open_tag(document, "plist")) {
        size_t close = find_ci(document, "</plist>", tag->second);
        if (close != std::string_view::npos) {
            std::string_view match = document.substr(tag->first, close + 8 - tag->first);
            return to_bytes(match);
        }
    }
    if (auto tag = find_open_tag(document, "dict")) {
        size_t close = rfind_ci(document, "</dict>");
        if (close != std::string_view::npos && close >= tag->second) {
            std::string_view match = document.substr(tag->first, close + 7 - tag->first);
            return to_bytes("<plist version=\"1.0\">" + std::string(match) + "</plist>");
        }
    }
    if (document.find("<key>") != std::string_view::npos) {
        return to_bytes("<plist version=\"1.0\"><dict>" + std::string(document) + "</dict></plist>");
    }
    return Bytes(trimmed.begin(), trimmed.end());
}

bool looks_like_plist(BytesView body) {
    if (body.size() >= 6 && std::string_view(reinterpret_cast<const char*>(body.data()), 6) == "bplist") return true;
    std::string text = str::lower(str::utf8_lossy(std::string_view(reinterpret_cast<const char*>(body.data()), body.size())));
    for (const char* marker : {"<?xml", "<plist", "<dict", "<key"}) {
        if (text.find(marker) != std::string::npos) return true;
    }
    return false;
}

std::string body_snippet(BytesView body) {
    std::string decoded = str::utf8_lossy(std::string_view(reinterpret_cast<const char*>(body.data()), body.size()));
    std::string text;
    for (size_t pos = 0; pos < decoded.size();) {
        if (decoded[pos] == '<') {
            size_t close = decoded.find('>', pos);
            if (close != std::string::npos) {
                text += ' ';
                pos = close + 1;
                continue;
            }
            text.append(decoded, pos, std::string::npos);
            break;
        }
        text += decoded[pos++];
    }
    std::string compact = collapse_whitespace(text);
    size_t chars = 0, cut = compact.size();
    for (size_t pos = 0; pos < compact.size(); ++pos) {
        if ((uint8_t(compact[pos]) & 0xc0) == 0x80) continue;
        if (chars == 200) {
            cut = pos;
            break;
        }
        ++chars;
    }
    if (cut < compact.size()) return compact.substr(0, cut) + "\xE2\x80\xA6";
    return compact;
}

bool is_authentication_redirect(int status) { return status == 301 || status == 302 || status == 307 || status == 308; }

bool allowed_store_api_redirect(const Url& url) {
    if (url.scheme() != "https" || !url.username().empty() || url.password() || url.fragment()) return false;
    if (url.host().empty()) return false;
    std::string host = str::lower(url.host());
    return host == "apple.com" || host.ends_with(".apple.com") || host.ends_with(".mzstatic.com") ||
           host.ends_with(".cdn-apple.com");
}

Bytes encode_store_plist(const Json& parameters) {
    return with_context("encode Store request plist", [&] {
        Json canonical = parameters;
        canonical.sort_all_objects();
        return Plist::from_json(canonical).to_xml();
    });
}

// --- Cookie jar registry ------------------------------------------------------------

struct CookieJar {
    std::mutex mutex;
    SavedCookies cookies;
};

namespace {

std::mutex g_registry_mutex;
std::map<std::string, std::weak_ptr<CookieJar>>& jar_registry() {
    static std::map<std::string, std::weak_ptr<CookieJar>> registry;
    return registry;
}

std::shared_ptr<CookieJar> shared_cookies(const std::string& state_directory) {
    std::string key;
    try {
        key = fs::canonicalize(state_directory);
    } catch (const Error&) {
        key = state_directory;
    }
    std::lock_guard lock(g_registry_mutex);
    auto& registry = jar_registry();
    std::erase_if(registry, [](const auto& item) { return item.second.expired(); });
    if (auto it = registry.find(key); it != registry.end()) {
        if (auto existing = it->second.lock()) return existing;
    }
    auto jar = std::make_shared<CookieJar>();
    jar->cookies = SavedCookies::open(state_directory);
    registry[key] = jar;
    return jar;
}

// HeaderValue::to_str(): visible ASCII (and tab) only.
bool header_to_str(std::string_view value) {
    for (char c : value) {
        auto byte = uint8_t(c);
        if (!((byte >= 0x20 && byte < 0x7f) || byte == '\t')) return false;
    }
    return true;
}

bool wants_identity(const http::Headers& headers) {
    if (headers.contains("Range")) return true;
    auto encoding = headers.get("Accept-Encoding");
    return encoding && str::iequals(*encoding, "identity");
}

http::Request http_request(const std::string& method, const Url& url, const http::Headers& headers,
                           const std::optional<Bytes>& body, bool follow_redirects,
                           std::optional<Milliseconds> timeout) {
    http::Request request;
    request.method = method;
    request.url = url.str();
    request.headers = headers;
    request.body = body;
    request.follow_redirects = follow_redirects;
    if (timeout) request.timeout = *timeout;
    request.decompress = !wants_identity(headers);
    return request;
}

void remove_store_account_headers(http::Headers& headers) {
    for (const char* name : {"x-token", "x-dsid", "icloud-dsid"}) headers.remove(name);
}

void strip_cross_origin(http::Headers& headers, const Url& from, const Url& to) {
    if (from.origin() != to.origin()) {
        for (const char* name : {"Authorization", "Proxy-Authorization", "Cookie", "Host"}) headers.remove(name);
    }
    if (from.host() != to.host()) remove_store_account_headers(headers);
}

bool is_followed_redirect(int status) {
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

std::optional<std::string> location_of(const http::Headers& headers) {
    auto location = headers.get("Location");
    if (!location || !header_to_str(*location)) return std::nullopt;
    return location;
}

}  // namespace

std::string verbose_http_line(const std::string& method, const Url& url, const std::string& status,
                              int64_t elapsed) {
    return ipa::fmt("http {} {}://{} status={} elapsed_ms={}", method, url.scheme(),
                       url.host().empty() ? "unknown" : url.host(), status, elapsed);
}

// --- Transport ----------------------------------------------------------------------

std::shared_ptr<Transport> Transport::create() { return std::make_shared<Transport>(); }

std::shared_ptr<Transport> Transport::with_cookies(const std::string& state_directory) {
    auto transport = std::make_shared<Transport>();
    transport->jar_ = shared_cookies(state_directory);
    return transport;
}

Response Transport::send(const Request& request) { return send_with_policy(request, Policy::Unbounded, SIZE_MAX); }

Response Transport::send_store(const Request& request) {
    return send_with_policy(request, Policy::Store, kMaxStoreResponseBody);
}

Response Transport::send_store_with_limit(const Request& request, size_t limit) {
    return send_with_policy(request, Policy::Store, limit);
}

Response Transport::send_bounded(const Request& request, size_t max_body) {
    return send_with_policy(request, Policy::Sap, max_body);
}

std::optional<std::string> Transport::cookie_header(const Url& url) const {
    if (!jar_) return std::nullopt;
    std::lock_guard lock(jar_->mutex);
    return jar_->cookies.header_for(url, timeutil::now());
}

namespace {

Response response_from_http(http::StreamResponse& response, int policy_kind, size_t limit) {
    // policy_kind: 0 unbounded, 1 sap, 2 store
    Response out;
    out.status = response.status;
    out.content_length = response.content_length;
    for (const auto& [name, value] : response.headers.items()) {
        std::string key = str::lower(name);
        if (key == "set-cookie" && header_to_str(value)) out.set_cookie_headers.push_back(value);
        std::string text = header_to_str(value) ? value : std::string();
        auto it = out.headers.find(key);
        if (it == out.headers.end()) {
            out.headers.emplace(key, text);
        } else {
            it->second += ", ";
            it->second += text;
        }
    }
    if (policy_kind == 1 && out.status != 200) return out;
    with_context("failed to read response body", [&] {
        if (policy_kind == 0) {
            out.body = response.read_to_end();
            return;
        }
        Bytes body;
        uint8_t buffer[64 * 1024];
        while (body.size() <= limit) {
            size_t want = std::min(sizeof(buffer), limit + 1 - body.size());
            size_t count = response.read(buffer, want);
            if (count == 0) break;
            body.insert(body.end(), buffer, buffer + count);
        }
        out.body = std::move(body);
    });
    if (out.body.size() > limit) {
        if (policy_kind == 2) bail("Store API response exceeds size limit");
        bail(ipa::fmt("Apple response exceeds {} bytes", limit));
    }
    return out;
}

}  // namespace

Response Transport::send_with_policy(const Request& request, Policy policy, size_t limit) {
    int64_t started = timeutil::monotonic_millis();
    std::string status = "error";
    try {
        Response response;
        if (jar_) {
            response = send_with_cookies(request, policy, limit);
        } else {
            std::unique_ptr<http::StreamResponse> stream =
                with_context("request failed", [&] {
                    return http::open(http_request(request.method, request.url, request.headers, request.body,
                                                   !request.no_redirects, request.timeout));
                });
            response = response_from_http(*stream, int(policy), limit);
        }
        status = std::to_string(response.status);
        if (log::debug_enabled())
            log::debug("{}", verbose_http_line(request.method, request.url, status,
                                               timeutil::monotonic_millis() - started));
        return response;
    } catch (...) {
        if (log::debug_enabled())
            log::debug("{}", verbose_http_line(request.method, request.url, status,
                                               timeutil::monotonic_millis() - started));
        throw;
    }
}

void Transport::save_cookies(const Url& url, const http::Headers& response_headers, const char* context) {
    std::lock_guard lock(jar_->mutex);
    auto now = timeutil::now();
    for (const auto& value : response_headers.get_all("Set-Cookie")) {
        if (header_to_str(value)) jar_->cookies.set_cookie(url, value, now);
    }
    with_context(context, [&] { jar_->cookies.save_if_dirty(now); });
}

Response Transport::send_with_cookies(const Request& request, Policy policy, size_t limit) {
    std::string method = request.method;
    Url url = request.url;
    http::Headers headers = request.headers;
    std::optional<Bytes> body = request.body;
    size_t redirect_limit = policy == Policy::Store ? 4 : 10;
    for (size_t redirects = 0; redirects <= redirect_limit; ++redirects) {
        http::Headers send_headers = headers;
        if (!send_headers.contains("Cookie")) {
            std::optional<std::string> cookie;
            {
                std::lock_guard lock(jar_->mutex);
                cookie = jar_->cookies.header_for(url, timeutil::now());
            }
            if (cookie) {
                if (!valid_header_value(*cookie)) bail("invalid saved cookie header");
                send_headers.set("Cookie", *cookie);
                secure_zero(*cookie);
            }
        }
        std::unique_ptr<http::StreamResponse> response = with_context("request failed", [&] {
            return http::open(http_request(method, url, send_headers, body, false, request.timeout));
        });
        save_cookies(url, response->headers, "failed to save cookies");
        int status = response->status;
        auto location = location_of(response->headers);
        if (!location) return response_from_http(*response, int(policy), limit);
        if (request.no_redirects || !is_followed_redirect(status)) {
            return response_from_http(*response, int(policy), limit);
        }
        if (redirects == redirect_limit) bail("too many HTTP redirects");
        Url next = with_context("invalid redirect Location", [&] { return url.join(*location); });
        if (next.scheme() != "http" && next.scheme() != "https") bail("unsupported redirect scheme");
        if (policy == Policy::Store && !allowed_store_api_redirect(next)) bail("invalid Store redirect destination");
        strip_cross_origin(headers, url, next);
        if (status == 303 || ((status == 301 || status == 302) && method == "POST")) {
            method = "GET";
            body.reset();
            headers.remove("Content-Type");
            headers.remove("Content-Length");
        }
        url = std::move(next);
    }
    bail("too many HTTP redirects");
}

std::unique_ptr<http::StreamResponse> Transport::stream_get(Url url, http::Headers headers,
                                                            std::optional<Milliseconds> timeout, bool cancellable) {
    if (url.scheme() != "http" && url.scheme() != "https") bail("unsupported transfer URL scheme");
    for (int redirects = 0; redirects <= 10; ++redirects) {
        if (cancellable) op::check();
        http::Headers send_headers = headers;
        if (!send_headers.contains("Cookie") && jar_) {
            std::optional<std::string> cookie;
            {
                std::lock_guard lock(jar_->mutex);
                cookie = jar_->cookies.header_for(url, timeutil::now());
            }
            if (cookie) {
                if (!valid_header_value(*cookie)) bail("invalid saved cookie header");
                send_headers.set("Cookie", *cookie);
                secure_zero(*cookie);
            }
        }
        http::Request request = http_request("GET", url, send_headers, std::nullopt, false, timeout);
        if (cancellable) {
            request.connect_timeout = std::chrono::milliseconds(15000);
            request.read_timeout = std::chrono::milliseconds(30000);
        }
        std::unique_ptr<http::StreamResponse> response =
            with_context("Store transfer request failed", [&] { return http::open(request); });
        if (jar_) save_cookies(url, response->headers, "failed to save transfer cookies");
        if (response->status < 300 || response->status >= 400) return response;
        auto location = location_of(response->headers);
        if (!location) return response;
        if (!is_followed_redirect(response->status)) return response;
        if (redirects == 10) bail("too many Store transfer redirects");
        Url next = with_context("invalid Store transfer redirect", [&] { return url.join(*location); });
        if (next.scheme() != "http" && next.scheme() != "https") bail("unsupported Store transfer redirect scheme");
        strip_cross_origin(headers, url, next);
        url = std::move(next);
    }
    bail("too many Store transfer redirects");
}

}  // namespace ipa::store
