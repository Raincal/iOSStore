// URL parsing / resolution (subset of the url crate used by the engine).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ipa {

class Url {
public:
    // Parses an absolute URL (special schemes http/https/ftp/file normalised like
    // the WHATWG/url crate: lowercase scheme+host, default port dropped, empty
    // path -> "/", dot segments removed). Throws ipa::Error("invalid URL: ...").
    static Url parse(std::string_view text);
    static std::optional<Url> try_parse(std::string_view text);

    const std::string& scheme() const { return scheme_; }
    const std::string& username() const { return username_; }
    const std::optional<std::string>& password() const { return password_; }
    const std::string& host() const { return host_; }  // "" for none
    std::optional<uint16_t> port() const { return port_; }
    uint16_t port_or_default() const;  // 443 https, 80 http, else port or 0
    const std::string& path() const { return path_; }
    const std::optional<std::string>& query() const { return query_; }
    const std::optional<std::string>& fragment() const { return fragment_; }

    void set_path(std::string path);
    void set_query(std::optional<std::string> query);
    void set_fragment(std::optional<std::string> fragment);

    // application/x-www-form-urlencoded decoding of the query.
    std::vector<std::pair<std::string, std::string>> query_pairs() const;
    // Replaces the query with encoded pairs.
    void set_query_pairs(const std::vector<std::pair<std::string, std::string>>& pairs);
    void append_query_pair(std::string_view key, std::string_view value);

    // RFC 3986 reference resolution (Url::join).
    Url join(std::string_view reference) const;
    // "scheme://host[:port]" (tuple origin).
    std::string origin() const;
    // Full serialization (Url::as_str / to_string).
    std::string str() const;

    bool operator==(const Url& other) const { return str() == other.str(); }

private:
    std::string scheme_;
    std::string username_;
    std::optional<std::string> password_;
    std::string host_;
    std::optional<uint16_t> port_;
    std::string path_;
    std::optional<std::string> query_;
    std::optional<std::string> fragment_;
};

// Percent-encodes everything except unreserved characters (A-Z a-z 0-9 - . _ ~).
std::string percent_encode(std::string_view text);
// Decodes %XX sequences (and '+' -> ' ' when `plus_as_space`).
std::string percent_decode(std::string_view text, bool plus_as_space = false);
// application/x-www-form-urlencoded serialization (url::form_urlencoded::Serializer):
// space -> '+', unreserved = A-Z a-z 0-9 * - . _
std::string form_urlencode(const std::vector<std::pair<std::string, std::string>>& pairs);
// url::form_urlencoded::parse on a raw string (same decoding as Url::query_pairs()).
std::vector<std::pair<std::string, std::string>> form_urldecode(std::string_view input);

}  // namespace ipa
