// Store cookie jar persisted at "<state>/cookies" (see cookies.cpp).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/timeutil.h"
#include "core/url.h"

namespace ipa::store {

struct CookieEntry {
    std::string name;
    std::string value;
    std::string domain;  // lowercase; the request host for host-only cookies
    std::string path;
    bool secure = false;
    bool http_only = false;
    bool host_only = false;
    bool persistent = false;  // false: session cookie, never written to disk
    timeutil::Timestamp expires;

    CookieEntry() = default;
    CookieEntry(const CookieEntry&) = default;
    CookieEntry(CookieEntry&&) noexcept = default;
    CookieEntry& operator=(const CookieEntry&) = default;
    CookieEntry& operator=(CookieEntry&&) noexcept = default;
    ~CookieEntry();
};

// Cookies in creation order. Not thread-safe: callers share one jar per state
// directory behind a mutex.
class SavedCookies {
public:
    // Loads "<state_directory>/cookies"; a missing or unreadable file is an empty jar.
    static SavedCookies open(const std::string& state_directory);

    // Request Cookie header (RFC 6265 domain/path matching and ordering).
    std::optional<std::string> header_for(const Url& url, timeutil::Timestamp now) const;
    // Apply a Set-Cookie header. Invalid or out-of-scope cookies are ignored;
    // an already-expired cookie deletes the stored one.
    void set_cookie(const Url& url, std::string_view raw, timeutil::Timestamp now);
    // Drop expired cookies and atomically rewrite the file with the persistent ones.
    void save(timeutil::Timestamp now);
    // Same as save(), but skips disk I/O if no persistent cookies changed or expired.
    void save_if_dirty(timeutil::Timestamp now);

    std::string path() const;
    const std::vector<CookieEntry>& entries() const { return entries_; }

private:
    std::vector<CookieEntry> entries_;
    std::string directory_;
    bool dirty_ = false;
};

bool valid_cookie_pair(std::string_view name, std::string_view value);

// Parsed Set-Cookie header (cookie crate 0.18 Cookie::parse semantics).
struct SetCookie {
    std::string name;
    std::string value;  // value_trimmed() (surrounding double quotes removed)
    std::optional<std::string> domain;  // domain() (one leading '.' stripped)
    std::optional<std::string> path;
    std::optional<int64_t> max_age_seconds;
    std::optional<timeutil::Timestamp> expires;
    bool secure = false;
    bool http_only = false;
};
std::optional<SetCookie> parse_set_cookie(std::string_view raw);
// cookie crate expires formats (FMT1..FMT4 with two-digit year adjustment).
std::optional<timeutil::Timestamp> parse_cookie_date(std::string_view text);

// Public-suffix lookup over the built-in rule set (see cookies.cpp). `host` must
// be lowercase without a trailing dot.
std::optional<std::string> public_suffix(std::string_view host);
bool is_ip_address(std::string_view host);

}  // namespace ipa::store
