// HTTP client interface. The platform installs the implementation:
//  - Android: JNI bridge to OkHttp (platform/android/http_jni.cpp, Kotlin NativeHttp).
//  - Host tests: libcurl (platform/host/http_curl.cpp).
//
// Clients keep no cookies (the Store transport owns its cookie jar), honour the
// current operation's cancellation (op::check before sending, cancel hooks to
// abort blocking reads) and report transport failures as ErrorKind::Network
// with field "network" = "timeout" | "eof" | "reset" | "broken_pipe" | "other".
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "core/bytes.h"
#include "core/error.h"
#include "core/io.h"

namespace ipa::http {

// Ordered, case-insensitive multi-map of header fields.
class Headers {
public:
    using Item = std::pair<std::string, std::string>;
    // Replaces all fields named `name`.
    void set(std::string_view name, std::string_view value);
    void add(std::string_view name, std::string_view value);
    void remove(std::string_view name);
    bool contains(std::string_view name) const;
    std::optional<std::string> get(std::string_view name) const;  // first value
    std::vector<std::string> get_all(std::string_view name) const;
    const std::vector<Item>& items() const { return items_; }
    bool empty() const { return items_.empty(); }

private:
    std::vector<Item> items_;
};

struct Request {
    std::string method = "GET";
    std::string url;
    Headers headers;
    std::optional<Bytes> body;
    // Follow up to 10 redirects (reqwest default policy). HTTPS->HTTP downgrades are refused.
    bool follow_redirects = true;
    // Total call timeout; 0 = no overall limit (connect/read timeouts still apply).
    std::chrono::milliseconds timeout{0};
    std::chrono::milliseconds connect_timeout{15000};
    std::chrono::milliseconds read_timeout{60000};
    // Transparent gzip/deflate decoding. When true the client chooses Accept-Encoding
    // itself (caller's Accept-Encoding is replaced). Set false for Range requests:
    // the client then sends "Accept-Encoding: identity" unless the caller set one.
    bool decompress = true;

    static Request get(std::string url) { Request r; r.url = std::move(url); return r; }
};

struct Response {
    int status = 0;
    std::string url;  // final URL after redirects
    Headers headers;
    Bytes body;
    // Wire Content-Length or -1 when unknown (Go's ContentLength).
    int64_t content_length = -1;

    std::optional<std::string> header(std::string_view name) const { return headers.get(name); }
    std::vector<std::string> header_all(std::string_view name) const { return headers.get_all(name); }
    bool success() const { return status >= 200 && status < 300; }
};

// A response whose body is read incrementally.
class StreamResponse : public Reader {
public:
    int status = 0;
    std::string url;
    Headers headers;
    int64_t content_length = -1;
    std::optional<std::string> header(std::string_view name) const { return headers.get(name); }
    // read() throws ErrorKind::Network on transport failure, Cancelled on cancellation.
    // Abort the call early (safe from any thread).
    virtual void cancel() = 0;
};

class Client {
public:
    virtual ~Client() = default;
    // Buffered request. Throws when the body exceeds `max_body` bytes.
    virtual Response send(const Request& request, size_t max_body = SIZE_MAX) = 0;
    // Streaming request; the body is consumed through the returned reader.
    virtual std::unique_ptr<StreamResponse> open(const Request& request) = 0;
};

// Process-wide client installed by the platform layer.
void set_client(std::shared_ptr<Client> client);
Client& client();
bool has_client();

// Convenience wrappers around client().
inline Response send(const Request& request, size_t max_body = SIZE_MAX) {
    return client().send(request, max_body);
}
inline std::unique_ptr<StreamResponse> open(const Request& request) { return client().open(request); }

// Total body bytes received by all clients in this process (progress display).
uint64_t bytes_received();
void add_bytes_received(uint64_t count);

// Parses "bytes START-END/TOTAL" (sap_remote::parse_content_range).
struct ContentRange { uint64_t start, end, total; };
ContentRange parse_content_range(std::string_view value);

// Builds a Network error: kind Network with field network=<flavor>.
Error network_error(std::string message, std::string_view flavor = "other");

}  // namespace ipa::http
