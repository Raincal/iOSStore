// libcurl HTTP client for host builds. Streaming responses run the transfer on
// a worker thread that feeds a bounded queue consumed by read().
#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <deque>
#include "core/fmt.h"
#include <mutex>
#include <thread>

#include "core/operation.h"
#include "core/strings.h"
#include "platform/host/host_platform.h"

namespace ipa::host {
namespace {

std::once_flag g_curl_init;

std::string flavor_for(CURLcode code) {
    switch (code) {
        case CURLE_OPERATION_TIMEDOUT: return "timeout";
        case CURLE_RECV_ERROR:
        case CURLE_PARTIAL_FILE:
        case CURLE_GOT_NOTHING: return "eof";
        case CURLE_SEND_ERROR: return "broken_pipe";
        default: return "other";
    }
}

struct Transfer {
    CURL* curl = nullptr;
    curl_slist* header_list = nullptr;
    std::string body_copy;
    // Response state.
    std::mutex mutex;
    std::condition_variable changed;
    int status = 0;
    http::Headers headers;
    bool headers_done = false;
    std::deque<std::vector<uint8_t>> chunks;
    size_t queued = 0;
    bool finished = false;
    CURLcode result = CURLE_OK;
    std::string error_text;
    std::atomic<bool> cancelled{false};
    std::string effective_url;
    int64_t content_length = -1;
    size_t max_queued = 4 << 20;
    // Header parsing of the final response only.
    http::Headers pending;
    int pending_status = 0;

    ~Transfer() {
        if (header_list) curl_slist_free_all(header_list);
        if (curl) curl_easy_cleanup(curl);
    }
};

size_t on_header(char* data, size_t size, size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    size_t length = size * count;
    std::string_view line(data, length);
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
    if (line.rfind("HTTP/", 0) == 0) {
        t->pending = http::Headers();
        auto parts = str::split(line, ' ');
        t->pending_status = parts.size() > 1 ? int(str::parse_i64(parts[1]).value_or(0)) : 0;
        return length;
    }
    if (line.empty()) {
        // End of a header block; redirects/100-continue produce several.
        long code = 0;
        curl_easy_getinfo(t->curl, CURLINFO_RESPONSE_CODE, &code);
        if (t->pending_status >= 200 || t->pending_status == 0) {
            std::lock_guard<std::mutex> lock(t->mutex);
            t->status = t->pending_status ? t->pending_status : int(code);
            t->headers = t->pending;
        }
        return length;
    }
    auto colon = line.find(':');
    if (colon != std::string_view::npos) {
        t->pending.add(str::trim(line.substr(0, colon)), str::trim(line.substr(colon + 1)));
    }
    return length;
}

size_t on_body(char* data, size_t size, size_t count, void* user) {
    auto* t = static_cast<Transfer*>(user);
    size_t length = size * count;
    char* effective = nullptr;
    curl_easy_getinfo(t->curl, CURLINFO_EFFECTIVE_URL, &effective);
    std::unique_lock<std::mutex> lock(t->mutex);
    if (!t->headers_done) {
        if (effective) t->effective_url = effective;
        t->headers_done = true;
        t->changed.notify_all();
    }
    if (length == 0) return 0;
    t->changed.wait(lock, [&] { return t->queued < t->max_queued || t->cancelled.load(); });
    if (t->cancelled.load()) return CURL_WRITEFUNC_ERROR;
    t->chunks.emplace_back(reinterpret_cast<uint8_t*>(data), reinterpret_cast<uint8_t*>(data) + length);
    t->queued += length;
    http::add_bytes_received(length);
    t->changed.notify_all();
    return length;
}

int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* t = static_cast<Transfer*>(user);
    return t->cancelled.load() ? 1 : 0;
}

std::unique_ptr<Transfer> prepare(const http::Request& request) {
    std::call_once(g_curl_init, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
    auto t = std::make_unique<Transfer>();
    t->curl = curl_easy_init();
    if (!t->curl) bail("create curl handle");
    CURL* c = t->curl;
    curl_easy_setopt(c, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, request.follow_redirects ? 1L : 0L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 10L);
    curl_easy_setopt(c, CURLOPT_PROTOCOLS_STR, "https,http");
    curl_easy_setopt(c, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    if (request.connect_timeout.count() > 0)
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, long(request.connect_timeout.count()));
    if (request.timeout.count() > 0) curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, long(request.timeout.count()));
    if (request.read_timeout.count() > 0) {
        // Abort when slower than 1 byte/s for the read timeout window.
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(c, CURLOPT_LOW_SPEED_TIME, long(std::max<int64_t>(1, request.read_timeout.count() / 1000)));
    }
    bool has_encoding = false;
    for (const auto& [name, value] : request.headers.items()) {
        if (str::iequals(name, "Accept-Encoding")) {
            has_encoding = true;
            if (request.decompress) continue;
        }
        if (str::iequals(name, "Content-Length")) continue;
        std::string line = name + ": " + value;
        t->header_list = curl_slist_append(t->header_list, line.c_str());
    }
    if (request.decompress) {
        curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "gzip, deflate");
    } else if (!has_encoding) {
        t->header_list = curl_slist_append(t->header_list, "Accept-Encoding: identity");
    }
    // Suppress curl's default "Expect: 100-continue" and Accept unless set.
    t->header_list = curl_slist_append(t->header_list, "Expect:");
    if (!request.headers.contains("Accept")) t->header_list = curl_slist_append(t->header_list, "Accept: */*");
    curl_easy_setopt(c, CURLOPT_HTTPHEADER, t->header_list);
    if (request.method == "GET") {
        curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
    } else if (request.method == "HEAD") {
        curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
    } else {
        curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, request.method.c_str());
    }
    if (request.body) {
        t->body_copy.assign(request.body->begin(), request.body->end());
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, t->body_copy.data());
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(t->body_copy.size()));
    }
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, t.get());
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, t.get());
    curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(c, CURLOPT_XFERINFODATA, t.get());
    curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
    return t;
}

class CurlStream final : public http::StreamResponse {
public:
    explicit CurlStream(std::unique_ptr<Transfer> transfer) : t_(std::move(transfer)) {
        if (auto op = op::current()) {
            cancel_guard_.op = std::const_pointer_cast<op::Operation>(op);
            cancel_guard_.hook = cancel_guard_.op->add_cancel_hook([t = t_.get()] {
                t->cancelled.store(true);
                t->changed.notify_all();
            });
        }
        worker_.transfer = t_.get();
        worker_.thread = std::thread([t = t_.get()] {
            CURLcode code = curl_easy_perform(t->curl);
            char* url = nullptr;
            curl_easy_getinfo(t->curl, CURLINFO_EFFECTIVE_URL, &url);
            curl_off_t length = -1;
            curl_easy_getinfo(t->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
            long code_http = 0;
            curl_easy_getinfo(t->curl, CURLINFO_RESPONSE_CODE, &code_http);
            std::lock_guard<std::mutex> lock(t->mutex);
            if (url) t->effective_url = url;
            t->content_length = length;
            if (!t->status) t->status = int(code_http);
            t->result = code;
            if (code != CURLE_OK) t->error_text = curl_easy_strerror(code);
            t->finished = true;
            t->headers_done = true;
            t->changed.notify_all();
        });
        std::unique_lock<std::mutex> lock(t_->mutex);
        t_->changed.wait(lock, [&] { return t_->headers_done || t_->finished; });
        if (t_->finished && t_->result != CURLE_OK && t_->chunks.empty()) {
            lock.unlock();
            fail();
        }
        status = t_->status;
        headers = t_->headers;
        url = t_->effective_url;
        content_length = -1;
        if (auto length = headers.get("Content-Length")) {
            if (auto parsed = str::parse_u64(*length); parsed && *parsed <= uint64_t(INT64_MAX))
                content_length = int64_t(*parsed);
        }
    }

    ~CurlStream() override = default;

    size_t read(uint8_t* buffer, size_t size) override {
        if (size == 0) return 0;
        std::unique_lock<std::mutex> lock(t_->mutex);
        t_->changed.wait(lock, [&] { return !t_->chunks.empty() || t_->finished || t_->cancelled.load(); });
        if (!t_->chunks.empty()) {
            auto& front = t_->chunks.front();
            size_t count = std::min(size, front.size() - offset_);
            std::memcpy(buffer, front.data() + offset_, count);
            offset_ += count;
            if (offset_ == front.size()) {
                t_->queued -= front.size();
                t_->chunks.pop_front();
                offset_ = 0;
                t_->changed.notify_all();
            }
            return count;
        }
        if (t_->cancelled.load() && op::is_cancelled()) {
            lock.unlock();
            op::throw_cancelled();
        }
        if (t_->result != CURLE_OK) {
            lock.unlock();
            fail();
        }
        return 0;
    }

    void cancel() override {
        t_->cancelled.store(true);
        t_->changed.notify_all();
    }

private:
    struct CancelGuard {
        std::shared_ptr<op::Operation> op;
        uint64_t hook = 0;
        ~CancelGuard() {
            if (op) op->remove_cancel_hook(hook);
        }
    };

    struct WorkerGuard {
        Transfer* transfer = nullptr;
        std::thread thread;
        ~WorkerGuard() {
            if (transfer) {
                transfer->cancelled.store(true);
                transfer->changed.notify_all();
            }
            if (thread.joinable()) thread.join();
        }
    };

    [[noreturn]] void fail() {
        if (op::is_cancelled()) op::throw_cancelled();
        throw http::network_error(ipa::fmt("HTTP request failed: {}", t_->error_text), flavor_for(t_->result));
    }

    // Teardown order: worker_ joins -> cancel_guard_ unregisters -> t_ deleted.
    std::unique_ptr<Transfer> t_;
    CancelGuard cancel_guard_;
    WorkerGuard worker_;
    size_t offset_ = 0;
};

class CurlClient final : public http::Client {
public:
    http::Response send(const http::Request& request, size_t max_body) override {
        op::check();
        CurlStream stream(prepare(request));
        http::Response response;
        response.status = stream.status;
        response.headers = stream.headers;
        response.url = stream.url;
        response.content_length = stream.content_length;
        uint8_t buffer[64 * 1024];
        for (;;) {
            size_t count = stream.read(buffer, sizeof buffer);
            if (count == 0) break;
            if (count > max_body - response.body.size())
                bail(ipa::fmt("HTTP response body exceeds {} bytes", max_body));
            response.body.insert(response.body.end(), buffer, buffer + count);
        }
        return response;
    }

    std::unique_ptr<http::StreamResponse> open(const http::Request& request) override {
        op::check();
        return std::make_unique<CurlStream>(prepare(request));
    }
};

}  // namespace

std::shared_ptr<http::Client> make_curl_client() { return std::make_shared<CurlClient>(); }

void ensure_curl_client() {
    if (!http::has_client()) http::set_client(make_curl_client());
}

}  // namespace ipa::host
