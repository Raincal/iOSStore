#include "core/http.h"

#include <atomic>
#include "core/fmt.h"
#include <mutex>

#include "core/strings.h"

namespace ipa::http {

void Headers::set(std::string_view name, std::string_view value) {
    remove(name);
    items_.emplace_back(std::string(name), std::string(value));
}

void Headers::add(std::string_view name, std::string_view value) {
    items_.emplace_back(std::string(name), std::string(value));
}

void Headers::remove(std::string_view name) {
    std::erase_if(items_, [&](const Item& item) { return str::iequals(item.first, name); });
}

bool Headers::contains(std::string_view name) const {
    for (const auto& item : items_)
        if (str::iequals(item.first, name)) return true;
    return false;
}

std::optional<std::string> Headers::get(std::string_view name) const {
    for (const auto& item : items_)
        if (str::iequals(item.first, name)) return item.second;
    return std::nullopt;
}

std::vector<std::string> Headers::get_all(std::string_view name) const {
    std::vector<std::string> values;
    for (const auto& item : items_)
        if (str::iequals(item.first, name)) values.push_back(item.second);
    return values;
}

namespace {
std::mutex g_client_mutex;
std::shared_ptr<Client> g_client;
std::atomic<uint64_t> g_bytes_received{0};
}  // namespace

void set_client(std::shared_ptr<Client> client) {
    std::lock_guard<std::mutex> lock(g_client_mutex);
    g_client = std::move(client);
}

Client& client() {
    std::lock_guard<std::mutex> lock(g_client_mutex);
    if (!g_client) bail("no HTTP client is installed");
    // The installed client lives for the process; callers hold a reference only
    // for the duration of a call.
    return *g_client;
}

bool has_client() {
    std::lock_guard<std::mutex> lock(g_client_mutex);
    return g_client != nullptr;
}

uint64_t bytes_received() { return g_bytes_received.load(std::memory_order_relaxed); }

void add_bytes_received(uint64_t count) { g_bytes_received.fetch_add(count, std::memory_order_relaxed); }

ContentRange parse_content_range(std::string_view value) {
    auto slash = value.find('/');
    if (slash == std::string_view::npos) bail("invalid Content-Range");
    auto total = str::parse_u64(value.substr(slash + 1));
    if (!total) bail("invalid Content-Range total");
    std::string_view range = value.substr(0, slash);
    if (range.substr(0, 6) != "bytes ") bail("invalid Content-Range unit");
    std::string_view span = range.substr(6);
    auto dash = span.find('-');
    if (dash == std::string_view::npos) bail("invalid Content-Range span");
    auto start = str::parse_u64(span.substr(0, dash));
    if (!start) bail("invalid Content-Range start");
    auto end = str::parse_u64(span.substr(dash + 1));
    if (!end) bail("invalid Content-Range end");
    if (*total == 0 || *end < *start || *end >= *total)
        bail(ipa::fmt("invalid Content-Range \"{}\"", value));
    return {*start, *end, *total};
}

Error network_error(std::string message, std::string_view flavor) {
    Error error(ErrorKind::Network, std::move(message));
    error.set("network", std::string(flavor));
    return error;
}

}  // namespace ipa::http
