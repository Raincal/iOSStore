// Shared fixtures for store tests: fake HTTP client, memory credential store,
// fake AMD provider, synthetic IPA builders.
#pragma once

#include <unistd.h>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "adi/adi_machine.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/http.h"
#include "core/io.h"
#include "core/plist.h"
#include "core/strings.h"
#include "core/timeutil.h"
#include "core/zip.h"
#include "store/credentials.h"
#include "store/transport.h"
#include "tests/test.h"

// CHECK_EQ binds `const auto&` to its argument; copy values that live inside
// temporaries (e.g. store.load()->email) before the temporary dies.
template <typename T>
std::decay_t<T> copy_value(T&& value) {
    return std::forward<T>(value);
}
#define CHECK_EQ_V(actual, expected) CHECK_EQ(::copy_value(actual), expected)

namespace ipa::store::testing {

inline timeutil::Timestamp at(std::string_view rfc3339) { return *timeutil::parse_rfc3339(rfc3339); }

inline std::string read_text(const std::string& path) { return fs::read_text(path); }

inline void write_text(const std::string& path, std::string_view text) { fs::write_file(path, view(text), 0600); }

// --- fake HTTP client ------------------------------------------------------------

struct RecordedRequest {
    std::string method;
    std::string url;
    http::Headers headers;
    std::optional<Bytes> body;
    bool follow_redirects = true;
    bool decompress = true;
};

struct FakeResponse {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    Bytes body;
};

inline FakeResponse respond(int status, std::string_view body = {},
                            std::vector<std::pair<std::string, std::string>> headers = {}) {
    return FakeResponse{status, std::move(headers), to_bytes(body)};
}

class MemoryStream final : public http::StreamResponse {
public:
    explicit MemoryStream(Bytes body) : body_(std::move(body)) {}
    size_t read(uint8_t* buffer, size_t size) override {
        size_t count = std::min(size, body_.size() - position_);
        std::memcpy(buffer, body_.data() + position_, count);
        position_ += count;
        return count;
    }
    void cancel() override {}

private:
    Bytes body_;
    size_t position_ = 0;
};

// Routes requests to a handler; records every request.
class FakeClient final : public http::Client {
public:
    using Handler = std::function<FakeResponse(const RecordedRequest&)>;
    explicit FakeClient(Handler handler) : handler_(std::move(handler)) {}

    http::Response send(const http::Request& request, size_t max_body) override {
        auto stream = open(request);
        http::Response response;
        response.status = stream->status;
        response.url = stream->url;
        response.headers = stream->headers;
        response.content_length = stream->content_length;
        response.body = stream->read_to_end(max_body);
        return response;
    }

    std::unique_ptr<http::StreamResponse> open(const http::Request& request) override {
        RecordedRequest recorded{request.method, request.url, request.headers, request.body, request.follow_redirects,
                                 request.decompress};
        {
            std::lock_guard lock(mutex_);
            requests_.push_back(recorded);
        }
        FakeResponse fake = handler_(recorded);
        auto stream = std::make_unique<MemoryStream>(fake.body);
        stream->status = fake.status;
        stream->url = request.url;
        bool has_length = false;
        for (const auto& [name, value] : fake.headers) {
            stream->headers.add(name, value);
            if (str_iequals(name, "Content-Length")) {
                has_length = true;
                stream->content_length = std::stoll(value);
            }
        }
        if (!has_length) stream->content_length = int64_t(fake.body.size());
        return stream;
    }

    std::vector<RecordedRequest> requests() const {
        std::lock_guard lock(mutex_);
        return requests_;
    }

private:
    static bool str_iequals(std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (std::tolower(uint8_t(a[i])) != std::tolower(uint8_t(b[i]))) return false;
        return true;
    }
    Handler handler_;
    mutable std::mutex mutex_;
    std::vector<RecordedRequest> requests_;
};

// Installs a fake client for the scope of a test.
struct ScopedClient {
    std::shared_ptr<FakeClient> client;
    explicit ScopedClient(FakeClient::Handler handler) : client(std::make_shared<FakeClient>(std::move(handler))) {
        http::set_client(client);
    }
    ~ScopedClient() { http::set_client(nullptr); }
    FakeClient* operator->() { return client.get(); }
};

// --- credentials ---------------------------------------------------------------------

class MemoryCredentials final : public CredentialStore {
public:
    std::optional<SecretBytes> get(const std::string& key) override {
        std::lock_guard lock(mutex_);
        auto it = items_.find(key);
        if (it == items_.end()) return std::nullopt;
        return SecretBytes(it->second);
    }
    void set(const std::string& key, BytesView data) override {
        std::lock_guard lock(mutex_);
        items_[key] = Bytes(data.begin(), data.end());
    }
    bool remove(const std::string& key) override {
        std::lock_guard lock(mutex_);
        return items_.erase(key) > 0;
    }
    std::map<std::string, Bytes> items() {
        std::lock_guard lock(mutex_);
        return items_;
    }

private:
    std::mutex mutex_;
    std::map<std::string, Bytes> items_;
};

// --- AMD provider -----------------------------------------------------------------------

struct FakeAmdState {
    bool provisioned = true;
    int headers_calls = 0;
    int erase_calls = 0;
    int start_calls = 0;
    int end_calls = 0;
    int destroy_calls = 0;
    Bytes last_spim;
};

class FakeAmdProvider final : public adi::AmdProvider {
public:
    explicit FakeAmdProvider(std::shared_ptr<FakeAmdState> state) : state_(std::move(state)) {}
    std::optional<adi::AmdHeaders> headers() override {
        state_->headers_calls++;
        if (!state_->provisioned) return std::nullopt;
        return adi::AmdHeaders{"AMD", "AMDM"};
    }
    std::pair<Bytes, uint32_t> start_provisioning(BytesView spim) override {
        state_->start_calls++;
        state_->last_spim.assign(spim.begin(), spim.end());
        return {to_bytes("cpim"), 7};
    }
    void end_provisioning(uint32_t session, BytesView ptm, BytesView tk) override {
        state_->end_calls++;
        if (session != 7) bail("wrong session");
        state_->provisioned = true;
    }
    void destroy_provisioning(uint32_t) override { state_->destroy_calls++; }
    std::pair<Bytes, Bytes> synchronize(BytesView) override { return {}; }
    void erase_provisioning() override {
        state_->erase_calls++;
        state_->provisioned = false;
    }

private:
    std::shared_ptr<FakeAmdState> state_;
};

// --- Response builders ---------------------------------------------------------------

inline Response plist_response(int status, const Plist& value,
                               std::vector<std::pair<std::string, std::string>> headers = {}) {
    Response response;
    response.status = status;
    for (auto& [name, text] : headers) {
        std::string key;
        for (char c : name) key += char(std::tolower(uint8_t(c)));
        if (key == "set-cookie") response.set_cookie_headers.push_back(text);
        response.headers[key] = text;
    }
    response.body = value.to_xml();
    return response;
}

inline Response text_response(int status, std::string_view body,
                              std::vector<std::pair<std::string, std::string>> headers = {}) {
    Response response;
    response.status = status;
    for (auto& [name, text] : headers) {
        std::string key;
        for (char c : name) key += char(std::tolower(uint8_t(c)));
        if (key == "set-cookie") response.set_cookie_headers.push_back(text);
        response.headers[key] = text;
    }
    response.body = to_bytes(body);
    return response;
}

inline Plist dict(std::initializer_list<std::pair<std::string, Plist>> items) {
    Plist out = Plist::dictionary();
    for (const auto& [key, value] : items) out.set(key, value);
    return out;
}

// --- ZIP builders ------------------------------------------------------------------------

struct ZipMember {
    std::string name;
    Bytes data;
    uint16_t method = zip::kDeflated;
};

inline void write_zip(const std::string& path, const std::vector<ZipMember>& members) {
    fs::File file = fs::File::create(path, 0644);
    zip::Writer writer(file);
    for (const auto& member : members) {
        zip::FileOptions options;
        options.method = member.method;
        writer.start_file(member.name, options);
        writer.write(member.data);
    }
    writer.finish();
}

inline Bytes plist_xml(const Plist& value) { return value.to_xml(); }

}  // namespace ipa::store::testing
