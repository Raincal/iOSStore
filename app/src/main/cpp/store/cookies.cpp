// Store cookie jar: RFC 6265 matching for the Apple hosts the engine talks to,
// Set-Cookie parsing, and "<state>/cookies" persistence (persistent cookies only;
// session cookies stay in memory). One jar per state directory is shared by the
// whole process (see transport.cpp), so the file has a single writer.
//
// Public suffixes: a small built-in rule set instead of the full Mozilla list,
// used only to reject Domain= attributes that name a public suffix: the implicit
// "*" rule (every TLD is a public suffix) plus the multi-label ICANN registry
// suffixes of the most common country TLDs (co.uk, com.cn, co.jp, com.au, ...).
#include "store/cookies.h"

#include <arpa/inet.h>

#include <algorithm>
#include "core/fmt.h"

#include "core/bytes.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/strings.h"
#include "store/state.h"

namespace ipa::store {

CookieEntry::~CookieEntry() { secure_zero(value); }

// --- Public suffix rules -----------------------------------------------------

namespace {

constexpr std::string_view kSuffixRules[] = {
    // United Kingdom
    "ac.uk", "co.uk", "gov.uk", "ltd.uk", "me.uk", "net.uk", "nhs.uk", "org.uk", "plc.uk",
    "police.uk", "sch.uk",
    // Japan
    "ac.jp", "ad.jp", "co.jp", "ed.jp", "go.jp", "gr.jp", "lg.jp", "ne.jp", "or.jp",
    // China, Hong Kong, Taiwan, Macao
    "ac.cn", "com.cn", "edu.cn", "gov.cn", "mil.cn", "net.cn", "org.cn",
    "com.hk", "edu.hk", "gov.hk", "idv.hk", "net.hk", "org.hk",
    "com.tw", "edu.tw", "gov.tw", "idv.tw", "net.tw", "org.tw",
    "com.mo", "edu.mo", "gov.mo", "net.mo", "org.mo",
    // Korea, Singapore, Malaysia, Thailand, Vietnam, Philippines, Indonesia, India, Pakistan
    "ac.kr", "co.kr", "go.kr", "ne.kr", "or.kr", "pe.kr", "re.kr",
    "com.sg", "edu.sg", "gov.sg", "net.sg", "org.sg",
    "com.my", "edu.my", "gov.my", "net.my", "org.my",
    "ac.th", "co.th", "go.th", "in.th", "or.th",
    "com.vn", "edu.vn", "gov.vn", "net.vn", "org.vn",
    "com.ph", "edu.ph", "gov.ph", "net.ph", "org.ph",
    "ac.id", "co.id", "go.id", "or.id", "web.id",
    "ac.in", "co.in", "edu.in", "firm.in", "gen.in", "gov.in", "ind.in", "net.in", "org.in",
    "com.pk", "edu.pk", "gov.pk", "net.pk", "org.pk",
    // Oceania
    "asn.au", "com.au", "edu.au", "gov.au", "id.au", "net.au", "org.au",
    "ac.nz", "co.nz", "geek.nz", "govt.nz", "net.nz", "org.nz", "school.nz",
    // Americas
    "com.br", "edu.br", "gov.br", "net.br", "org.br",
    "com.mx", "edu.mx", "gob.mx", "net.mx", "org.mx",
    "com.ar", "edu.ar", "gob.ar", "net.ar", "org.ar",
    "com.co", "edu.co", "gov.co", "net.co", "org.co",
    "com.pe", "edu.pe", "gob.pe", "net.pe", "org.pe",
    "cl", "gob.cl",
    // Europe / Middle East / Africa
    "com.tr", "edu.tr", "gov.tr", "net.tr", "org.tr",
    "com.ua", "edu.ua", "gov.ua", "net.ua", "org.ua",
    "ac.il", "co.il", "gov.il", "org.il",
    "ac.ae", "co.ae", "gov.ae", "net.ae", "org.ae",
    "com.sa", "edu.sa", "gov.sa", "net.sa", "org.sa",
    "com.eg", "edu.eg", "gov.eg", "net.eg", "org.eg",
    "ac.za", "co.za", "gov.za", "net.za", "org.za",
    "com.pl", "net.pl", "org.pl",
    // The ".apple" brand TLD rules.
    "int.apple",
};

bool is_rule(std::string_view suffix) {
    return std::find(std::begin(kSuffixRules), std::end(kSuffixRules), suffix) != std::end(kSuffixRules);
}

}  // namespace

std::optional<std::string> public_suffix(std::string_view host) {
    if (host.empty() || host.back() == '.') {
        if (host.empty()) return std::nullopt;
    }
    // Longest matching rule, else the implicit "*" rule (last label).
    std::optional<std::string_view> best;
    size_t position = host.size();
    for (;;) {
        size_t dot = position == 0 ? std::string_view::npos : host.rfind('.', position - 1);
        std::string_view candidate = dot == std::string_view::npos ? host : host.substr(dot + 1);
        if (!best) {
            best = candidate;  // default rule: one label
        } else if (is_rule(candidate)) {
            best = candidate;
        }
        if (dot == std::string_view::npos) break;
        position = dot;
    }
    if (!best || best->empty()) return std::nullopt;
    return std::string(*best);
}

bool is_ip_address(std::string_view host) {
    // Rust Ipv4Addr: four decimal octets without leading zeros.
    auto parts = str::split(host, '.');
    if (parts.size() == 4) {
        bool valid = true;
        for (const auto& part : parts) {
            if (part.empty() || part.size() > 3 || !str::all_digits(part) || (part.size() > 1 && part[0] == '0') ||
                std::stoi(part) > 255) {
                valid = false;
                break;
            }
        }
        if (valid) return true;
    }
    if (host.find(':') != std::string_view::npos) {
        in6_addr address{};
        return inet_pton(AF_INET6, std::string(host).c_str(), &address) == 1;
    }
    return false;
}

// --- Set-Cookie parsing (cookie crate) ----------------------------------------

namespace {

constexpr const char* kShortWeekdays[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};
constexpr const char* kLongWeekdays[] = {"Monday", "Tuesday", "Wednesday", "Thursday",
                                         "Friday", "Saturday", "Sunday"};
constexpr const char* kShortMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

struct DateParts {
    int day = 0, month = 0, year = 0, hour = 0, minute = 0, second = 0;
};

// A tiny time-crate format_description interpreter for the four cookie formats.
class DateCursor {
public:
    explicit DateCursor(std::string_view text) : text_(text) {}
    size_t position() const { return pos_; }
    void reset(size_t position) { pos_ = position; }
    bool done() const { return pos_ == text_.size(); }

    bool literal(std::string_view expected) {
        if (text_.substr(pos_, expected.size()) != expected) return false;
        pos_ += expected.size();
        return true;
    }
    bool word(const char* const* table, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            if (literal(table[i])) {
                last_index_ = int(i);
                return true;
            }
        }
        return false;
    }
    bool digits(size_t min, size_t max, int& out) {
        size_t start = pos_;
        int value = 0;
        while (pos_ < text_.size() && pos_ - start < max && text_[pos_] >= '0' && text_[pos_] <= '9') {
            value = value * 10 + (text_[pos_] - '0');
            ++pos_;
        }
        if (pos_ - start < min) {
            pos_ = start;
            return false;
        }
        out = value;
        return true;
    }
    // [day] (zero padding: exactly two digits)
    bool day_zero(int& out) { return digits(2, 2, out) && out >= 1 && out <= 31; }
    // [day padding:space]
    bool day_space(int& out) {
        size_t start = pos_;
        size_t pad = literal(" ") ? 1 : 0;
        if (!digits(2 - pad, 2 - pad, out) || out < 1 || out > 31) {
            pos_ = start;
            return false;
        }
        return true;
    }
    // [year padding:none]: optional sign, 1-4 digits.
    bool year_none(int& out) {
        size_t start = pos_;
        int sign = 1;
        if (literal("+")) {
        } else if (literal("-")) {
            sign = -1;
        }
        if (!digits(1, 4, out)) {
            pos_ = start;
            return false;
        }
        out *= sign;
        return true;
    }
    bool month_short(int& out) {
        if (!word(kShortMonths, 12)) return false;
        out = last_index_ + 1;
        return true;
    }
    bool clock(DateParts& parts) {
        return digits(2, 2, parts.hour) && parts.hour <= 23 && literal(":") && digits(2, 2, parts.minute) &&
               parts.minute <= 59 && literal(":") && digits(2, 2, parts.second) && parts.second <= 59;
    }
    // Optional prefix: weekday (short or long) followed by `separator`.
    void optional_weekday(bool long_form, std::string_view separator) {
        size_t start = pos_;
        bool ok = long_form ? word(kLongWeekdays, 7) : word(kShortWeekdays, 7);
        if (!ok || !literal(separator)) pos_ = start;
    }

private:
    std::string_view text_;
    size_t pos_ = 0;
    int last_index_ = 0;
};

std::optional<timeutil::Timestamp> finish_date(DateParts parts) {
    if (parts.year >= 0 && parts.year <= 69) {
        parts.year += 2000;
    } else if (parts.year >= 70 && parts.year <= 99) {
        parts.year += 1900;
    }
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    bool leap = (parts.year % 4 == 0 && parts.year % 100 != 0) || parts.year % 400 == 0;
    int limit = kDays[parts.month - 1] + (parts.month == 2 && leap ? 1 : 0);
    if (parts.day > limit) return std::nullopt;
    timeutil::Civil civil{parts.year, parts.month, parts.day, parts.hour, parts.minute, parts.second};
    return timeutil::Timestamp{timeutil::from_civil(civil), 0};
}

std::optional<timeutil::Timestamp> parse_fmt1_or_4(std::string_view text, bool dashes) {
    DateCursor cursor(text);
    DateParts parts;
    cursor.optional_weekday(false, ", ");
    std::string_view separator = dashes ? "-" : " ";
    if (!cursor.day_zero(parts.day) || !cursor.literal(separator) || !cursor.month_short(parts.month) ||
        !cursor.literal(separator) || !cursor.year_none(parts.year) || !cursor.literal(" ") || !cursor.clock(parts) ||
        !cursor.literal(" GMT") || !cursor.done())
        return std::nullopt;
    return finish_date(parts);
}

std::optional<timeutil::Timestamp> parse_fmt2(std::string_view text) {
    constexpr size_t kTrailing = std::string_view("00:00:00 GMT").size();
    if (text.size() < kTrailing + 4) return std::nullopt;
    size_t year_end = text.size() - kTrailing;
    size_t year_start = year_end - 4;
    std::string_view year = text.substr(year_start, 4);
    if (!(year[0] == '-' && year[1] >= '0' && year[1] <= '9' && year[2] >= '0' && year[2] <= '9' && year[3] == ' '))
        return std::nullopt;
    if (year_start == 0 || text[year_start - 1] == '-') return std::nullopt;
    DateCursor cursor(text);
    DateParts parts;
    cursor.optional_weekday(true, ", ");
    if (!cursor.day_zero(parts.day) || !cursor.literal("-") || !cursor.month_short(parts.month) ||
        !cursor.literal("-") || !cursor.year_none(parts.year) || !cursor.literal(" ") || !cursor.clock(parts) ||
        !cursor.literal(" GMT") || !cursor.done())
        return std::nullopt;
    return finish_date(parts);
}

std::optional<timeutil::Timestamp> parse_fmt3(std::string_view text) {
    DateCursor cursor(text);
    DateParts parts;
    cursor.optional_weekday(false, " ");
    if (!cursor.month_short(parts.month) || !cursor.literal(" ") || !cursor.day_space(parts.day) ||
        !cursor.literal(" ") || !cursor.clock(parts) || !cursor.literal(" ") || !cursor.year_none(parts.year) ||
        !cursor.done())
        return std::nullopt;
    return finish_date(parts);
}

std::string_view trim_ascii_view(std::string_view text) { return str::trim(text); }

}  // namespace

std::optional<timeutil::Timestamp> parse_cookie_date(std::string_view text) {
    if (auto date = parse_fmt1_or_4(text, false)) return date;
    if (auto date = parse_fmt2(text)) return date;
    if (auto date = parse_fmt3(text)) return date;
    return parse_fmt1_or_4(text, true);
}

std::optional<SetCookie> parse_set_cookie(std::string_view raw) {
    auto attributes = str::split(raw, ';');
    const std::string& pair = attributes.front();
    size_t equals = pair.find('=');
    if (equals == std::string::npos) return std::nullopt;
    SetCookie cookie;
    cookie.name = std::string(trim_ascii_view(std::string_view(pair).substr(0, equals)));
    std::string value(trim_ascii_view(std::string_view(pair).substr(equals + 1)));
    if (cookie.name.empty()) return std::nullopt;
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
    cookie.value = std::move(value);
    std::optional<std::string> domain;
    for (size_t index = 1; index < attributes.size(); ++index) {
        std::string_view attribute = attributes[index];
        size_t eq = attribute.find('=');
        std::string key = str::lower(trim_ascii_view(attribute.substr(0, eq)));
        std::optional<std::string_view> argument;
        if (eq != std::string_view::npos) argument = trim_ascii_view(attribute.substr(eq + 1));
        if (key == "secure") {
            cookie.secure = true;
        } else if (key == "httponly") {
            cookie.http_only = true;
        } else if (key == "max-age" && argument) {
            std::string_view v = *argument;
            bool negative = !v.empty() && v[0] == '-';
            if (negative) v.remove_prefix(1);
            bool digits = std::all_of(v.begin(), v.end(), [](char c) { return c >= '0' && c <= '9'; });
            if (!digits) continue;
            if (negative) {
                cookie.max_age_seconds = 0;
            } else {
                auto parsed = str::parse_i64(v);
                cookie.max_age_seconds = parsed ? *parsed : INT64_MAX;
            }
        } else if (key == "domain" && argument && !argument->empty()) {
            domain = std::string(*argument);
        } else if (key == "path" && argument) {
            cookie.path = std::string(*argument);
        } else if (key == "expires" && argument) {
            if (auto date = parse_cookie_date(*argument)) cookie.expires = date;
        }
    }
    if (domain) {
        std::string_view d = *domain;
        if (!d.empty() && d.front() == '.') d.remove_prefix(1);
        cookie.domain = std::string(d);
    }
    secure_zero(value);
    return cookie;
}

// --- Jar -------------------------------------------------------------------------

namespace {

constexpr int64_t kMaxUnixSeconds = 253402300799;  // 9999-12-31T23:59:59Z
constexpr timeutil::Timestamp kSessionExpiry{kMaxUnixSeconds, 0};

bool same_cookie(const CookieEntry& left, const CookieEntry& right) {
    return left.domain == right.domain && left.path == right.path && left.name == right.name;
}

std::string default_path(std::string_view path) {
    size_t slash = path.rfind('/');
    if (slash == std::string_view::npos || slash == 0) return "/";
    return std::string(path.substr(0, slash));
}

bool domain_matches(const CookieEntry& entry, const std::string& host) {
    return entry.domain == host || (!entry.host_only && host.ends_with("." + entry.domain));
}

bool path_matches(std::string_view cookie_path, std::string_view request_path) {
    return request_path == cookie_path ||
           (request_path.starts_with(cookie_path) &&
            (cookie_path.back() == '/' || request_path[cookie_path.size()] == '/'));
}

std::string cookie_header_pair(const CookieEntry& entry) {
    if (entry.value.find_first_of(" ,") != std::string::npos) return entry.name + "=\"" + entry.value + "\"";
    return entry.name + "=" + entry.value;
}

std::string lower_host(const Url& url) {
    std::string host = url.host();
    while (!host.empty() && host.back() == '.') host.pop_back();
    return str::lower(host);
}

// One saved entry; nullopt when a field is missing or mistyped.
std::optional<CookieEntry> decode_entry(const Json& value) {
    auto text = [&](const char* key) -> const std::string* {
        const Json* field = value.get(key);
        return field ? field->as_string() : nullptr;
    };
    auto flag = [&](const char* key) {
        const Json* field = value.get(key);
        return field && field->as_bool().value_or(false);
    };
    const std::string *name = text("name"), *cookie_value = text("value"), *domain = text("domain"),
                      *path = text("path");
    const Json* expires = value.get("expires");
    if (!name || !cookie_value || !domain || !path || path->empty() || path->front() != '/' || !expires ||
        !expires->as_i64() || !valid_cookie_pair(*name, *cookie_value))
        return std::nullopt;
    CookieEntry entry;
    entry.name = *name;
    entry.value = *cookie_value;
    entry.domain = *domain;
    entry.path = *path;
    entry.secure = flag("secure");
    entry.http_only = flag("httpOnly");
    entry.host_only = flag("hostOnly");
    entry.persistent = true;
    entry.expires = timeutil::Timestamp{*expires->as_i64(), 0};
    return entry;
}

// A missing, unreadable or malformed jar is an empty jar: cookies are only a
// convenience and Apple sets them again on the next authenticated request.
std::vector<CookieEntry> read_entries(const std::string& path) {
    std::vector<CookieEntry> entries;
    try {
        SecretBytes data(fs::read_file(path));
        Json document = Json::parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
        const Json::Array* array = document.as_array();
        if (!array) return {};
        for (const Json& item : *array) {
            if (auto entry = decode_entry(item)) entries.push_back(std::move(*entry));
        }
    } catch (const Error&) {
        return {};
    }
    return entries;
}

std::string encode_entries(const std::vector<CookieEntry>& entries) {
    std::string out = "[";
    for (const CookieEntry& entry : entries) {
        if (!entry.persistent) continue;
        if (out.size() > 1) out += ',';
        auto boolean = [](bool value) { return value ? "true" : "false"; };
        out += ipa::fmt(
            "{{\"name\":{},\"value\":{},\"domain\":{},\"path\":{},\"secure\":{},\"httpOnly\":{},\"hostOnly\":{},"
            "\"expires\":{}}}",
            json_quote(entry.name), json_quote(entry.value), json_quote(entry.domain), json_quote(entry.path),
            boolean(entry.secure), boolean(entry.http_only), boolean(entry.host_only), entry.expires.seconds);
    }
    out += "]\n";
    return out;
}

}  // namespace

bool valid_cookie_pair(std::string_view name, std::string_view value) {
    if (name.empty()) return false;
    for (char c : name) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
        if (!ok) return false;
    }
    for (char c : value) {
        auto byte = uint8_t(c);
        if (byte < 0x20 || byte > 0x7e || c == '"' || c == ';' || c == '\\') return false;
    }
    return true;
}

SavedCookies SavedCookies::open(const std::string& state_directory) {
    SavedCookies cookies;
    cookies.directory_ = state_directory;
    cookies.entries_ = read_entries(cookies.path());
    return cookies;
}

std::string SavedCookies::path() const { return fs::join(directory_, kCookieJarFileName); }

std::optional<std::string> SavedCookies::header_for(const Url& url, timeutil::Timestamp now) const {
    if (url.scheme() != "http" && url.scheme() != "https") return std::nullopt;
    if (url.host().empty()) return std::nullopt;
    std::string host = lower_host(url);
    std::string request_path = url.path().empty() ? "/" : url.path();
    std::vector<const CookieEntry*> selected;
    for (const auto& entry : entries_) {
        if (now < entry.expires && (!entry.secure || url.scheme() == "https") && domain_matches(entry, host) &&
            path_matches(entry.path, request_path))
            selected.push_back(&entry);
    }
    if (selected.empty()) return std::nullopt;
    // RFC 6265 5.4: longer paths first, then earlier-created (entries_ is in creation order).
    std::stable_sort(selected.begin(), selected.end(), [](const CookieEntry* left, const CookieEntry* right) {
        return left->path.size() > right->path.size();
    });
    std::string header;
    for (size_t i = 0; i < selected.size(); ++i) {
        if (i) header += "; ";
        header += cookie_header_pair(*selected[i]);
    }
    return header;
}

void SavedCookies::set_cookie(const Url& url, std::string_view raw, timeutil::Timestamp now) {
    if (url.scheme() != "http" && url.scheme() != "https") return;
    if (url.host().empty()) return;
    std::string host = lower_host(url);
    auto cookie = parse_set_cookie(raw);
    if (!cookie) return;
    struct Wipe {
        std::string& value;
        ~Wipe() { secure_zero(value); }
    } wipe{cookie->value};
    if (!valid_cookie_pair(cookie->name, cookie->value)) return;

    CookieEntry entry;
    entry.host_only = true;
    entry.domain = host;
    if (cookie->domain && !cookie->domain->empty()) {
        std::string domain = str::lower(*cookie->domain);
        if (domain.front() == '.' || domain.back() == '.' || is_ip_address(host) ||
            (host != domain && !host.ends_with("." + domain)))
            return;
        // A Domain= naming a public suffix only stays as a host-only cookie of that exact host.
        if (public_suffix(domain) == domain && host != domain) return;
        entry.host_only = public_suffix(domain) == domain;
        entry.domain = std::move(domain);
    }
    entry.path = cookie->path && !cookie->path->empty() && cookie->path->front() == '/' ? *cookie->path
                                                                                         : default_path(url.path());
    entry.name = cookie->name;
    entry.secure = cookie->secure;
    entry.http_only = cookie->http_only;
    entry.expires = kSessionExpiry;
    if (cookie->max_age_seconds) {
        entry.persistent = true;
        int64_t age = *cookie->max_age_seconds;
        if (age <= 0) {
            entry.expires = {0, 0};
        } else {
            entry.expires = {age >= kMaxUnixSeconds - now.seconds ? kMaxUnixSeconds : now.seconds + age, now.nanos};
        }
    } else if (cookie->expires) {
        entry.persistent = true;
        entry.expires = std::min(*cookie->expires, kSessionExpiry);
    }

    auto previous = std::find_if(entries_.begin(), entries_.end(),
                                 [&](const CookieEntry& existing) { return same_cookie(existing, entry); });
    if (!(now < entry.expires)) {  // already expired: this deletes the cookie
        if (previous != entries_.end()) {
            if (previous->persistent) dirty_ = true;
            entries_.erase(previous);
        }
        return;
    }
    entry.value = cookie->value;
    if (previous != entries_.end()) {
        if (previous->persistent || entry.persistent) dirty_ = true;
        *previous = std::move(entry);  // keeps its creation-order position
    } else {
        if (entry.persistent) dirty_ = true;
        entries_.push_back(std::move(entry));
    }
}

void SavedCookies::save(timeutil::Timestamp now) {
    std::erase_if(entries_, [&](const CookieEntry& entry) { return !(now < entry.expires); });
    std::string encoded = encode_entries(entries_);
    struct Wipe {
        std::string& value;
        ~Wipe() { secure_zero(value); }
    } wipe{encoded};
    fs::TempFile temporary = fs::TempFile::create_in(directory_, ".cookies-");
    temporary.file().set_permissions(0600);
    temporary.file().write_all(reinterpret_cast<const uint8_t*>(encoded.data()), encoded.size());
    temporary.file().sync();
    temporary.persist(path());
    dirty_ = false;
}

void SavedCookies::save_if_dirty(timeutil::Timestamp now) {
    size_t expired_persistent = 0;
    std::erase_if(entries_, [&](const CookieEntry& entry) {
        if (!(now < entry.expires)) {
            if (entry.persistent) ++expired_persistent;
            return true;
        }
        return false;
    });
    if (expired_persistent > 0) dirty_ = true;
    if (!dirty_) return;
    save(now);
}

}  // namespace ipa::store
