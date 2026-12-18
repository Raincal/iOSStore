// Port of ipatool-rs src/sap_remote.rs (the cancellable reqwest path, which is
// the one the app used: an operation is always bound while assets download).

#include "assets/sap_remote.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include "core/fmt.h"
#include <optional>

#include "core/error.h"
#include "core/http.h"
#include "core/operation.h"

namespace ipa::assets::detail {

const char* const kRestoreUrl =
    "https://updates.cdn-apple.com/2026FallFCS/59241290-5d51-4ca8-9df4-31624b9a4eac/"
    "UniversalMac_27.0.1_26A434_Restore.ipsw";

namespace {

constexpr int kReadAttempts = 3;
std::atomic<uint64_t> g_fetched_bytes{0};
std::atomic<uint64_t> g_range_requests{0};

http::Request range_request(const std::string& url, uint64_t start, uint64_t end) {
    http::Request request = http::Request::get(url);
    request.headers.set("Range", ipa::fmt("bytes={}-{}", start, end));
    request.headers.set("Accept-Encoding", "identity");
    request.decompress = false;
    request.timeout = std::chrono::seconds(120);
    request.connect_timeout = std::chrono::seconds(15);
    request.read_timeout = std::chrono::seconds(30);
    return request;
}

}  // namespace

void record_fetched(uint64_t count) { g_fetched_bytes.fetch_add(count, std::memory_order_relaxed); }
uint64_t fetched_bytes() { return g_fetched_bytes.load(std::memory_order_relaxed); }
uint64_t range_requests() { return g_range_requests.load(std::memory_order_relaxed); }

std::string status_display(int status) {
    const char* reason = nullptr;
    switch (status) {
        case 100: reason = "Continue"; break;
        case 200: reason = "OK"; break;
        case 201: reason = "Created"; break;
        case 202: reason = "Accepted"; break;
        case 204: reason = "No Content"; break;
        case 206: reason = "Partial Content"; break;
        case 301: reason = "Moved Permanently"; break;
        case 302: reason = "Found"; break;
        case 303: reason = "See Other"; break;
        case 304: reason = "Not Modified"; break;
        case 307: reason = "Temporary Redirect"; break;
        case 308: reason = "Permanent Redirect"; break;
        case 400: reason = "Bad Request"; break;
        case 401: reason = "Unauthorized"; break;
        case 403: reason = "Forbidden"; break;
        case 404: reason = "Not Found"; break;
        case 405: reason = "Method Not Allowed"; break;
        case 408: reason = "Request Timeout"; break;
        case 410: reason = "Gone"; break;
        case 416: reason = "Range Not Satisfiable"; break;
        case 429: reason = "Too Many Requests"; break;
        case 500: reason = "Internal Server Error"; break;
        case 501: reason = "Not Implemented"; break;
        case 502: reason = "Bad Gateway"; break;
        case 503: reason = "Service Unavailable"; break;
        case 504: reason = "Gateway Timeout"; break;
        default: break;
    }
    return ipa::fmt("{} {}", status, reason ? reason : "<unknown status code>");
}

std::shared_ptr<RemoteFile> RemoteFile::open_pinned() { return open(kRestoreUrl); }

std::shared_ptr<RemoteFile> RemoteFile::open(std::string url) {
    op::check();
    http::Response response = with_context("open remote image", [&] {
        return http::send(range_request(url, 0, 0), 1 << 16);
    });
    if (response.status != 206)
        bailf("open remote image: server returned HTTP {} without byte-range support",
              status_display(response.status));
    http::ContentRange range =
        http::parse_content_range(response.header("Content-Range").value_or(""));
    if (range.start != 0 || range.end != 0)
        bailf("open remote image: server returned unexpected byte range {}-{}", range.start,
              range.end);
    auto file = std::shared_ptr<RemoteFile>(new RemoteFile(std::move(url), range.total));
    file->requests_ = 1;
    return file;
}

size_t RemoteFile::fetch(uint64_t offset, uint8_t* data, size_t wanted) {
    size_t total = 0;
    std::optional<Error> last_error;
    for (int attempt = 0; attempt < kReadAttempts; ++attempt) {
        op::check();
        if (total == wanted) return total;
        const uint64_t start = offset + total;
        const uint64_t end = offset + wanted - 1;
        std::unique_ptr<http::StreamResponse> response;
        try {
            ++requests_;
            g_range_requests.fetch_add(1, std::memory_order_relaxed);
            response = http::open(range_request(url_, start, end));
        } catch (const Error& error) {
            if (op::is_cancellation(error)) throw;
            last_error = error;
            continue;
        }
        if (response->status != 206)
            bailf("read remote image range: server returned HTTP {}",
                  status_display(response->status));
        http::ContentRange actual =
            http::parse_content_range(response->header("Content-Range").value_or(""));
        if (actual.start != start || actual.end != end || actual.total != size_)
            bailf("read remote image range: server returned bytes {}-{}/{}, expected {}-{}/{}",
                  actual.start, actual.end, actual.total, start, end, size_);
        try {
            while (total < wanted) {
                size_t count = response->read(data + total, wanted - total);
                if (count == 0) bail("short remote image response");
                op::check();
                total += count;
                record_fetched(count);
            }
            return total;
        } catch (const Error& error) {
            if (op::is_cancellation(error)) throw;
            last_error = error;
        }
    }
    Error error = last_error.value_or(Error("short remote image response"));
    error.context(ipa::fmt("read remote image at offset {}", offset + total));
    throw error;
}

size_t RemoteFile::read_at(uint64_t offset, uint8_t* buffer, size_t size) {
    if (size == 0 || offset >= size_) return 0;
    const size_t wanted = size_t(std::min<uint64_t>(size, size_ - offset));
    if (wanted > kSmallReadLimit) return fetch(offset, buffer, wanted);

    // Small reads (ZIP records, AEA prefixes) go through aligned windows.
    std::lock_guard lock(mutex_);
    size_t done = 0;
    while (done < wanted) {
        const uint64_t position = offset + done;
        const uint64_t window_offset = position - position % kWindowSize;
        Window* window = nullptr;
        for (Window& candidate : windows_)
            if (candidate.offset == window_offset) window = &candidate;
        if (!window) {
            const size_t length = size_t(std::min<uint64_t>(kWindowSize, size_ - window_offset));
            Bytes data(length);
            fetch(window_offset, data.data(), length);
            if (windows_.size() < kWindowCount) {
                windows_.push_back(Window{});
                window = &windows_.back();
            } else {
                window = &*std::min_element(windows_.begin(), windows_.end(),
                                            [](const Window& a, const Window& b) {
                                                return a.last_use < b.last_use;
                                            });
            }
            window->offset = window_offset;
            window->data = std::move(data);
        }
        window->last_use = ++use_counter_;
        const size_t inside = size_t(position - window_offset);
        const size_t count = std::min(wanted - done, window->data.size() - inside);
        std::memcpy(buffer + done, window->data.data() + inside, count);
        done += count;
    }
    return done;
}

}  // namespace ipa::assets::detail
