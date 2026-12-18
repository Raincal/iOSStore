// URL parsing / resolution: a port of the url crate 2.5.8 parser (WHATWG URL
// Standard) plus form_urlencoded 1.2.2 and percent-encoding 2.3.2.
//
// The parser works exactly like the crate: it builds the URL serialization while
// recording component offsets (scheme_end, username_end, host_start, host_end,
// path_start, query_start, fragment_start). ipa::Url stores the components; the
// serialization and offsets are rebuilt on demand for join() and the setters.
//
// Deviations from the crate (documented, not needed by the engine):
// - IDNA: hosts of special URLs must be ASCII after percent-decoding (non-ASCII
//   domains fail with "invalid international domain name"); ASCII hosts are
//   lowercased and checked against the URL forbidden-domain code points like
//   idna's ASCII fast path. "xn--" labels only get a Punycode decodability check
//   (no UTS 46 mapping/NFC validation of the decoded label).
// - Non-special URLs with an empty authority ("foo://", "foo:///x") lose the "//"
//   when re-serialized, because ipa::Url has no field recording an empty authority.
// - Opaque origins serialize as "null" (the crate's opaque origins are unique and
//   never compare equal).
// - Input that is not valid UTF-8 is decoded lossily (U+FFFD) before parsing.
#include "core/url.h"

#include <array>
#include <charconv>
#include <cstring>
#include <string>

#include "core/error.h"

namespace ipa {
namespace {

// ---------------------------------------------------------------------------
// Percent-encoding sets (percent-encoding AsciiSet)

struct AsciiSet {
    std::array<uint32_t, 4> mask{};
    constexpr AsciiSet add(uint8_t byte) const {
        AsciiSet result = *this;
        result.mask[byte / 32] |= uint32_t(1) << (byte % 32);
        return result;
    }
    constexpr AsciiSet add_all(const char* bytes) const {
        AsciiSet result = *this;
        for (const char* p = bytes; *p; ++p) result = result.add(uint8_t(*p));
        return result;
    }
    constexpr bool contains(uint8_t byte) const {
        return byte < 128 && (mask[byte / 32] & (uint32_t(1) << (byte % 32))) != 0;
    }
};

constexpr AsciiSet make_controls() {
    AsciiSet set;
    set.mask[0] = ~uint32_t(0);
    set.mask[3] = uint32_t(1) << (0x7F % 32);
    return set;
}

constexpr AsciiSet CONTROLS = make_controls();
constexpr AsciiSet FRAGMENT = CONTROLS.add_all(" \"<>`");
constexpr AsciiSet PATH = FRAGMENT.add_all("#?{}");
constexpr AsciiSet USERINFO = PATH.add_all("/:;=@[\\]^|");
constexpr AsciiSet QUERY = CONTROLS.add_all(" \"#<>");
constexpr AsciiSet SPECIAL_QUERY = QUERY.add('\'');

constexpr char kHexUpper[] = "0123456789ABCDEF";

void push_percent_byte(std::string& out, uint8_t byte) {
    out.push_back('%');
    out.push_back(kHexUpper[byte >> 4]);
    out.push_back(kHexUpper[byte & 15]);
}

// percent_encode(bytes, set): non-ASCII bytes and bytes in `set` become %XX.
void percent_encode_bytes(std::string& out, std::string_view bytes, const AsciiSet& set) {
    for (char ch : bytes) {
        uint8_t byte = uint8_t(ch);
        if (byte >= 0x80 || set.contains(byte)) {
            push_percent_byte(out, byte);
        } else {
            out.push_back(ch);
        }
    }
}

void append_utf8(std::string& out, char32_t c) {
    if (c < 0x80) {
        out.push_back(char(c));
    } else if (c < 0x800) {
        out.push_back(char(0xC0 | (c >> 6)));
        out.push_back(char(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
        out.push_back(char(0xE0 | (c >> 12)));
        out.push_back(char(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(char(0x80 | (c & 0x3F)));
    } else {
        out.push_back(char(0xF0 | (c >> 18)));
        out.push_back(char(0x80 | ((c >> 12) & 0x3F)));
        out.push_back(char(0x80 | ((c >> 6) & 0x3F)));
        out.push_back(char(0x80 | (c & 0x3F)));
    }
}

// utf8_percent_encode for one code point.
void percent_encode_char(std::string& out, char32_t c, const AsciiSet& set) {
    if (c < 0x80) {
        uint8_t byte = uint8_t(c);
        if (set.contains(byte)) {
            push_percent_byte(out, byte);
        } else {
            out.push_back(char(byte));
        }
        return;
    }
    std::string utf8;
    append_utf8(utf8, c);
    for (char ch : utf8) push_percent_byte(out, uint8_t(ch));
}

// Decodes UTF-8 like String::from_utf8_lossy (maximal subparts -> U+FFFD).
std::u32string decode_utf8_lossy(std::string_view text) {
    std::u32string out;
    out.reserve(text.size());
    const auto* p = reinterpret_cast<const uint8_t*>(text.data());
    size_t n = text.size();
    size_t i = 0;
    while (i < n) {
        uint8_t b0 = p[i];
        if (b0 < 0x80) {
            out.push_back(b0);
            ++i;
            continue;
        }
        size_t need = 0;
        uint8_t lo = 0x80, hi = 0xBF;
        char32_t cp = 0;
        if (b0 >= 0xC2 && b0 <= 0xDF) {
            need = 1;
            cp = b0 & 0x1F;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            need = 2;
            cp = b0 & 0x0F;
            if (b0 == 0xE0) lo = 0xA0;
            if (b0 == 0xED) hi = 0x9F;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            need = 3;
            cp = b0 & 0x07;
            if (b0 == 0xF0) lo = 0x90;
            if (b0 == 0xF4) hi = 0x8F;
        } else {
            out.push_back(0xFFFD);
            ++i;
            continue;
        }
        size_t j = i + 1;
        bool ok = true;
        for (size_t k = 0; k < need; ++k, ++j) {
            uint8_t lower = k == 0 ? lo : 0x80;
            uint8_t upper = k == 0 ? hi : 0xBF;
            if (j >= n || p[j] < lower || p[j] > upper) {
                ok = false;
                break;
            }
            cp = (cp << 6) | (p[j] & 0x3F);
        }
        if (ok) {
            out.push_back(cp);
            i = j;
        } else {
            out.push_back(0xFFFD);
            i = j;  // consumed the valid prefix of the sequence
        }
    }
    return out;
}

std::string lossy_utf8_string(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size());
    for (char32_t c : decode_utf8_lossy(bytes)) append_utf8(out, c);
    return out;
}

int hex_value(uint32_t c) {
    if (c >= '0' && c <= '9') return int(c - '0');
    if (c >= 'a' && c <= 'f') return int(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return int(c - 'A' + 10);
    return -1;
}

std::string percent_decode_bytes(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (size_t i = 0; i < input.size(); ++i) {
        char ch = input[i];
        if (ch == '%' && i + 2 < input.size()) {
            int h = hex_value(uint8_t(input[i + 1]));
            int l = hex_value(uint8_t(input[i + 2]));
            if (h >= 0 && l >= 0) {
                out.push_back(char(h * 16 + l));
                i += 2;
                continue;
            }
        }
        out.push_back(ch);
    }
    return out;
}

[[noreturn]] void fail(const char* message) { bail(std::string("invalid URL: ") + message); }

constexpr const char* kEmptyHost = "empty host";
constexpr const char* kIdnaError = "invalid international domain name";
constexpr const char* kInvalidPort = "invalid port number";
constexpr const char* kInvalidIpv4 = "invalid IPv4 address";
constexpr const char* kInvalidIpv6 = "invalid IPv6 address";
constexpr const char* kInvalidDomainCharacter = "invalid domain character";
constexpr const char* kRelativeWithoutBase = "relative URL without a base";
constexpr const char* kRelativeWithCannotBeABaseBase = "relative URL with a cannot-be-a-base base";
constexpr const char* kOverflow = "URLs more than 4 GB are not supported";

// ---------------------------------------------------------------------------
// Scheme helpers

enum class SchemeType { File, SpecialNotFile, NotSpecial };

SchemeType scheme_type_of(std::string_view scheme) {
    if (scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" || scheme == "ftp")
        return SchemeType::SpecialNotFile;
    if (scheme == "file") return SchemeType::File;
    return SchemeType::NotSpecial;
}

bool is_special(SchemeType type) { return type != SchemeType::NotSpecial; }
bool is_file(SchemeType type) { return type == SchemeType::File; }

std::optional<uint16_t> default_port(std::string_view scheme) {
    if (scheme == "http" || scheme == "ws") return 80;
    if (scheme == "https" || scheme == "wss") return 443;
    if (scheme == "ftp") return 21;
    return std::nullopt;
}

bool is_ascii_alpha(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
bool is_tab_or_newline(char32_t c) { return c == '\t' || c == '\n' || c == '\r'; }

uint32_t to_u32(size_t value) {
    if (value > UINT32_MAX) fail(kOverflow);
    return uint32_t(value);
}

// ---------------------------------------------------------------------------
// Hosts

enum class HostKind { None, Domain, Ipv4, Ipv6 };

struct Host {
    HostKind kind = HostKind::Domain;  // Domain with empty text == "no host"
    std::string text;                   // serialized form (Display)
};

std::optional<std::optional<uint32_t>> parse_ipv4_number(std::string_view input) {
    // Err(()) -> nullopt; Ok(None) (overflow) -> optional(nullopt); Ok(Some(n)).
    if (input.empty()) return std::nullopt;
    int radix = 10;
    if (input.size() >= 2 && input[0] == '0' && (input[1] == 'x' || input[1] == 'X')) {
        input.remove_prefix(2);
        radix = 16;
    } else if (input.size() >= 2 && input[0] == '0') {
        input.remove_prefix(1);
        radix = 8;
    }
    if (input.empty()) return std::optional<uint32_t>(0);
    for (char c : input) {
        bool valid = radix == 8    ? (c >= '0' && c <= '7')
                     : radix == 10 ? (c >= '0' && c <= '9')
                                   : hex_value(uint8_t(c)) >= 0;
        if (!valid) return std::nullopt;
    }
    uint64_t value = 0;
    for (char c : input) {
        value = value * uint64_t(radix) + uint64_t(hex_value(uint8_t(c)));
        if (value > UINT32_MAX) return std::optional<uint32_t>(std::nullopt);
    }
    return std::optional<uint32_t>(uint32_t(value));
}

bool ends_in_a_number(std::string_view input) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        size_t dot = input.find('.', start);
        if (dot == std::string_view::npos) {
            parts.push_back(input.substr(start));
            break;
        }
        parts.push_back(input.substr(start, dot - start));
        start = dot + 1;
    }
    std::string_view last = parts.back();
    if (last.empty()) {
        if (parts.size() < 2) return false;
        last = parts[parts.size() - 2];
    }
    if (!last.empty()) {
        bool all_digits = true;
        for (char c : last) all_digits = all_digits && c >= '0' && c <= '9';
        if (all_digits) return true;
    }
    return parse_ipv4_number(last).has_value();
}

uint32_t parse_ipv4_addr(std::string_view input) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (true) {
        size_t dot = input.find('.', start);
        if (dot == std::string_view::npos) {
            parts.push_back(input.substr(start));
            break;
        }
        parts.push_back(input.substr(start, dot - start));
        start = dot + 1;
    }
    if (!parts.empty() && parts.back().empty()) parts.pop_back();
    if (parts.size() > 4) fail(kInvalidIpv4);
    std::vector<uint32_t> numbers;
    for (auto part : parts) {
        auto parsed = parse_ipv4_number(part);
        if (!parsed || !*parsed) fail(kInvalidIpv4);
        numbers.push_back(**parsed);
    }
    if (numbers.empty()) fail(kInvalidIpv4);
    uint32_t ipv4 = numbers.back();
    numbers.pop_back();
    if (ipv4 > (UINT32_MAX >> (8 * numbers.size()))) fail(kInvalidIpv4);
    for (uint32_t n : numbers)
        if (n > 255) fail(kInvalidIpv4);
    for (size_t counter = 0; counter < numbers.size(); ++counter)
        ipv4 += numbers[counter] << (8 * (3 - counter));
    return ipv4;
}

std::string format_ipv4(uint32_t address) {
    return std::to_string(address >> 24) + "." + std::to_string((address >> 16) & 0xFF) + "." +
           std::to_string((address >> 8) & 0xFF) + "." + std::to_string(address & 0xFF);
}

std::array<uint16_t, 8> parse_ipv6_addr(std::string_view text) {
    const auto* input = reinterpret_cast<const uint8_t*>(text.data());
    size_t len = text.size();
    bool is_ipv4 = false;
    std::array<uint16_t, 8> pieces{};
    size_t piece_pointer = 0;
    std::optional<size_t> compress_pointer;
    size_t i = 0;
    if (len < 2) fail(kInvalidIpv6);
    if (input[0] == ':') {
        if (input[1] != ':') fail(kInvalidIpv6);
        i = 2;
        piece_pointer = 1;
        compress_pointer = 1;
    }
    while (i < len) {
        if (piece_pointer == 8) fail(kInvalidIpv6);
        if (input[i] == ':') {
            if (compress_pointer) fail(kInvalidIpv6);
            ++i;
            ++piece_pointer;
            compress_pointer = piece_pointer;
            continue;
        }
        size_t start = i;
        size_t end = std::min(len, start + 4);
        uint16_t value = 0;
        while (i < end) {
            int digit = hex_value(input[i]);
            if (digit < 0) break;
            value = uint16_t(value * 0x10 + digit);
            ++i;
        }
        if (i < len) {
            if (input[i] == '.') {
                if (i == start) fail(kInvalidIpv6);
                i = start;
                if (piece_pointer > 6) fail(kInvalidIpv6);
                is_ipv4 = true;
            } else if (input[i] == ':') {
                ++i;
                if (i == len) fail(kInvalidIpv6);
            } else {
                fail(kInvalidIpv6);
            }
        }
        if (is_ipv4) break;
        pieces[piece_pointer] = value;
        ++piece_pointer;
    }
    if (is_ipv4) {
        if (piece_pointer > 6) fail(kInvalidIpv6);
        int numbers_seen = 0;
        while (i < len) {
            if (numbers_seen > 0) {
                if (numbers_seen < 4 && i < len && input[i] == '.') {
                    ++i;
                } else {
                    fail(kInvalidIpv6);
                }
            }
            std::optional<uint16_t> ipv4_piece;
            while (i < len) {
                if (input[i] < '0' || input[i] > '9') break;
                uint16_t digit = uint16_t(input[i] - '0');
                if (!ipv4_piece) {
                    ipv4_piece = digit;
                } else if (*ipv4_piece == 0) {
                    fail(kInvalidIpv6);
                } else {
                    *ipv4_piece = uint16_t(*ipv4_piece * 10 + digit);
                    if (*ipv4_piece > 255) fail(kInvalidIpv6);
                }
                ++i;
            }
            if (!ipv4_piece) fail(kInvalidIpv6);
            pieces[piece_pointer] = uint16_t(pieces[piece_pointer] * 0x100 + *ipv4_piece);
            ++numbers_seen;
            if (numbers_seen == 2 || numbers_seen == 4) ++piece_pointer;
        }
        if (numbers_seen != 4) fail(kInvalidIpv6);
    }
    if (i < len) fail(kInvalidIpv6);
    if (compress_pointer) {
        size_t swaps = piece_pointer - *compress_pointer;
        piece_pointer = 7;
        while (swaps > 0) {
            std::swap(pieces[piece_pointer], pieces[*compress_pointer + swaps - 1]);
            --swaps;
            --piece_pointer;
        }
    } else if (piece_pointer != 8) {
        fail(kInvalidIpv6);
    }
    return pieces;
}

std::string format_ipv6(const std::array<uint16_t, 8>& segments) {
    // longest_zero_sequence
    int longest = -1, longest_length = -1, start = -1;
    auto finish = [&](int end) {
        if (start >= 0) {
            int length = end - start;
            if (length > longest_length) {
                longest = start;
                longest_length = length;
            }
        }
    };
    for (int i = 0; i < 8; ++i) {
        if (segments[size_t(i)] == 0) {
            if (start < 0) start = i;
        } else {
            finish(i);
            start = -1;
        }
    }
    finish(8);
    int compress_start = -1, compress_end = -2;
    if (longest_length >= 2) {
        compress_start = longest;
        compress_end = longest + longest_length;
    }
    std::string out = "[";
    int i = 0;
    char buffer[8];
    while (i < 8) {
        if (i == compress_start) {
            out.push_back(':');
            if (i == 0) out.push_back(':');
            if (compress_end < 8) {
                i = compress_end;
            } else {
                break;
            }
        }
        auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), segments[size_t(i)], 16);
        (void)ec;
        out.append(buffer, end);
        if (i < 7) out.push_back(':');
        ++i;
    }
    out.push_back(']');
    return out;
}

// RFC 3492 Punycode decoding (only used to validate "xn--" labels).
bool punycode_decodable(std::string_view input) {
    constexpr uint32_t base = 36, tmin = 1, tmax = 26, skew = 38, damp = 700;
    uint32_t n = 128, bias = 72;
    size_t output_length = 0;
    size_t basic_end = input.rfind('-');
    size_t position = 0;
    if (basic_end != std::string_view::npos) {
        for (size_t k = 0; k < basic_end; ++k)
            if (uint8_t(input[k]) >= 0x80) return false;
        output_length = basic_end;
        position = basic_end + 1;
        if (basic_end == 0) return false;
    }
    uint64_t i = 0;
    while (position < input.size()) {
        uint64_t old_i = i, w = 1;
        for (uint32_t k = base;; k += base) {
            if (position >= input.size()) return false;
            char c = input[position++];
            uint32_t digit;
            if (c >= '0' && c <= '9') digit = uint32_t(c - '0' + 26);
            else if (c >= 'a' && c <= 'z') digit = uint32_t(c - 'a');
            else if (c >= 'A' && c <= 'Z') digit = uint32_t(c - 'A');
            else return false;
            i += digit * w;
            if (i > UINT32_MAX) return false;
            uint32_t t = k <= bias ? tmin : (k >= bias + tmax ? tmax : k - bias);
            if (digit < t) break;
            w *= (base - t);
            if (w > UINT32_MAX) return false;
        }
        ++output_length;
        uint64_t delta = i - old_i;
        delta = old_i == 0 ? delta / damp : delta / 2;
        delta += delta / output_length;
        uint32_t k = 0;
        while (delta > ((base - tmin) * tmax) / 2) {
            delta /= base - tmin;
            k += base;
        }
        bias = uint32_t(k + ((base - tmin + 1) * delta) / (delta + skew));
        uint64_t next = n + i / output_length;
        if (next > 0x10FFFF) return false;
        n = uint32_t(next);
        if (n >= 0xD800 && n <= 0xDFFF) return false;
        i %= output_length;
        ++i;
    }
    return output_length > 0;
}

bool denied_domain_byte(uint8_t byte) {
    return byte <= 0x20 || byte == 0x7F || std::strchr("%#/:<>?@[\\]^|", byte) != nullptr;
}

// idna::domain_to_ascii_from_cow(domain, AsciiDenyList::URL), ASCII subset.
std::string domain_to_ascii(std::string_view domain) {
    std::string out;
    out.reserve(domain.size());
    size_t start = 0;
    while (true) {
        size_t dot = domain.find('.', start);
        std::string_view label =
            domain.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (start > 0) out.push_back('.');
        for (char ch : label) {
            uint8_t byte = uint8_t(ch);
            if (byte >= 0x80) fail(kIdnaError);
            if (byte >= 'A' && byte <= 'Z') {
                out.push_back(char(byte + 0x20));
            } else if (denied_domain_byte(byte)) {
                fail(kIdnaError);
            } else {
                out.push_back(ch);
            }
        }
        if (label.size() >= 4 && (label[0] | 0x20) == 'x' && (label[1] | 0x20) == 'n' && label[2] == '-' &&
            label[3] == '-') {
            if (label.back() == '-' || !punycode_decodable(label.substr(4))) fail(kIdnaError);
        }
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return out;
}

// Host::parse_cow (special schemes).
Host parse_special_host(std::string_view input) {
    Host host;
    if (!input.empty() && input.front() == '[') {
        if (input.back() != ']' || input.size() < 2) fail(kInvalidIpv6);
        host.kind = HostKind::Ipv6;
        host.text = format_ipv6(parse_ipv6_addr(input.substr(1, input.size() - 2)));
        return host;
    }
    std::string decoded = percent_decode_bytes(input);
    std::string domain = domain_to_ascii(decoded);
    if (domain.empty()) fail(kEmptyHost);
    if (ends_in_a_number(domain)) {
        host.kind = HostKind::Ipv4;
        host.text = format_ipv4(parse_ipv4_addr(domain));
        return host;
    }
    host.kind = HostKind::Domain;
    host.text = std::move(domain);
    return host;
}

// Host::parse_opaque_cow (non-special schemes).
Host parse_opaque_host(std::string_view input) {
    Host host;
    if (!input.empty() && input.front() == '[') {
        if (input.back() != ']' || input.size() < 2) fail(kInvalidIpv6);
        host.kind = HostKind::Ipv6;
        host.text = format_ipv6(parse_ipv6_addr(input.substr(1, input.size() - 2)));
        return host;
    }
    for (char ch : input) {
        if (std::strchr("\t\n\r #/:<>?@[\\]^|", ch) != nullptr || ch == '\0') fail(kInvalidDomainCharacter);
    }
    host.kind = HostKind::Domain;
    percent_encode_bytes(host.text, input, CONTROLS);
    return host;
}

HostKind host_internal(const Host& host) {
    if (host.kind == HostKind::Domain && host.text.empty()) return HostKind::None;
    return host.kind;
}

// ---------------------------------------------------------------------------
// Parsed URL: serialization + offsets, exactly like url::Url.

struct Parsed {
    std::string s;
    uint32_t scheme_end = 0;
    uint32_t username_end = 0;
    uint32_t host_start = 0;
    uint32_t host_end = 0;
    HostKind host = HostKind::None;
    std::optional<uint16_t> port;
    uint32_t path_start = 0;
    std::optional<uint32_t> query_start;
    std::optional<uint32_t> fragment_start;

    std::string_view view() const { return s; }
    std::string_view slice(size_t from, size_t to) const { return view().substr(from, to - from); }
    std::string_view slice_from(size_t from) const { return view().substr(from); }
    std::string_view scheme() const { return view().substr(0, scheme_end); }
    bool has_authority() const { return view().substr(scheme_end).starts_with("://"); }
    bool has_host() const { return host != HostKind::None; }
    bool cannot_be_a_base() const { return !view().substr(scheme_end + 1).starts_with('/'); }

    std::string_view username() const {
        if (has_authority() && username_end > scheme_end + 3) return slice(scheme_end + 3, username_end);
        return {};
    }
    std::optional<std::string_view> password() const {
        if (has_authority() && username_end != s.size() && s[username_end] == ':')
            return slice(username_end + 1, host_start - 1);
        return std::nullopt;
    }
    std::string_view host_str() const { return has_host() ? slice(host_start, host_end) : std::string_view(); }
    std::string_view path() const {
        if (query_start) return slice(path_start, *query_start);
        if (fragment_start) return slice(path_start, *fragment_start);
        return slice_from(path_start);
    }
    std::optional<std::string_view> query() const {
        if (!query_start) return std::nullopt;
        if (fragment_start) return slice(*query_start + 1, *fragment_start);
        return slice_from(*query_start + 1);
    }
    std::optional<std::string_view> fragment() const {
        if (!fragment_start) return std::nullopt;
        return slice_from(*fragment_start + 1);
    }
    // Everything before the query (or fragment).
    std::string_view before_query() const {
        if (query_start) return slice(0, *query_start);
        if (fragment_start) return slice(0, *fragment_start);
        return view();
    }
    std::string_view before_fragment() const {
        if (fragment_start) return slice(0, *fragment_start);
        return view();
    }
    std::string_view first_path_segment() const {
        std::string_view path_text = path();
        if (path_text.starts_with('/')) path_text.remove_prefix(1);
        return path_text.substr(0, path_text.find('/'));
    }
};

// ---------------------------------------------------------------------------
// Input: code points with ASCII tab/newline skipping.

struct Input {
    const std::u32string* text = nullptr;
    size_t pos = 0;
    size_t end = 0;

    std::optional<char32_t> next() {
        while (pos < end) {
            char32_t c = (*text)[pos++];
            if (!is_tab_or_newline(c)) return c;
        }
        return std::nullopt;
    }
    std::optional<char32_t> raw_next() {
        if (pos < end) return (*text)[pos++];
        return std::nullopt;
    }
    bool is_empty() const {
        Input copy = *this;
        return !copy.next();
    }
    bool starts_with(char32_t c) const {
        Input copy = *this;
        auto first = copy.next();
        return first && *first == c;
    }
    bool starts_with(std::u32string_view prefix) const {
        Input copy = *this;
        for (char32_t c : prefix) {
            auto got = copy.next();
            if (!got || *got != c) return false;
        }
        return true;
    }
    std::optional<Input> split_prefix(char32_t c) const {
        Input copy = *this;
        auto first = copy.next();
        if (first && *first == c) return copy;
        return std::nullopt;
    }
    std::optional<Input> split_prefix(std::u32string_view prefix) const {
        Input copy = *this;
        for (char32_t c : prefix) {
            auto got = copy.next();
            if (!got || *got != c) return std::nullopt;
        }
        return copy;
    }
    std::pair<std::optional<char32_t>, Input> split_first() const {
        Input copy = *this;
        auto first = copy.next();
        return {first, copy};
    }
    template <typename F>
    std::pair<uint32_t, Input> count_matching(F predicate) const {
        uint32_t count = 0;
        Input remaining = *this;
        while (true) {
            Input attempt = remaining;
            auto c = attempt.next();
            if (c && predicate(*c)) {
                remaining = attempt;
                ++count;
            } else {
                return {count, remaining};
            }
        }
    }
};

bool is_windows_drive_letter_str(std::string_view segment) {
    return segment.size() == 2 && is_ascii_alpha(uint8_t(segment[0])) && (segment[1] == ':' || segment[1] == '|');
}

bool is_normalized_windows_drive_letter(std::string_view segment) {
    return is_windows_drive_letter_str(segment) && segment[1] == ':';
}

bool starts_with_windows_drive_letter(std::string_view s) {
    return s.size() >= 2 && is_ascii_alpha(uint8_t(s[0])) && (s[1] == ':' || s[1] == '|') &&
           (s.size() == 2 || s[2] == '/' || s[2] == '\\' || s[2] == '?' || s[2] == '#');
}

bool path_starts_with_windows_drive_letter(std::string_view s) {
    if (s.empty()) return false;
    char c = s[0];
    return (c == '/' || c == '\\' || c == '?' || c == '#') && starts_with_windows_drive_letter(s.substr(1));
}

bool starts_with_windows_drive_letter_segment(const Input& input) {
    Input copy = input;
    auto a = copy.next();
    auto b = copy.next();
    auto c = copy.next();
    if (a && b && c && is_ascii_alpha(*a) && (*b == ':' || *b == '|') &&
        (*c == '/' || *c == '\\' || *c == '?' || *c == '#'))
        return true;
    if (a && b && !c && is_ascii_alpha(*a) && (*b == ':' || *b == '|')) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Parser

enum class Context { UrlParser, Setter };

class Parser {
public:
    std::string s;  // serialization being built
    const Parsed* base = nullptr;
    Context context = Context::UrlParser;

    Parsed parse_url(const std::u32string& text) {
        // Input::new_trim_c0_control_and_space
        size_t begin = 0, end = text.size();
        while (begin < end && text[begin] <= ' ') ++begin;
        while (end > begin && text[end - 1] <= ' ') --end;
        Input input{&text, begin, end};
        if (auto remaining = parse_scheme(input)) return parse_with_scheme(*remaining);
        // No-scheme state
        if (base) {
            if (input.starts_with(U'#')) return fragment_only(*base, input);
            if (base->cannot_be_a_base()) fail(kRelativeWithCannotBeABaseBase);
            SchemeType type = scheme_type_of(base->scheme());
            if (is_file(type)) return parse_file(input, type, base);
            return parse_relative(input, type, *base);
        }
        fail(kRelativeWithoutBase);
    }

    std::optional<Input> parse_scheme(Input input) {
        Input probe = input;
        auto first = probe.next();
        if (!first || !is_ascii_alpha(*first)) return std::nullopt;
        while (auto c = input.next()) {
            char32_t ch = *c;
            if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '+' || ch == '-' || ch == '.') {
                s.push_back(char(ch));
            } else if (ch >= 'A' && ch <= 'Z') {
                s.push_back(char(ch + 0x20));
            } else if (ch == ':') {
                return input;
            } else {
                s.clear();
                return std::nullopt;
            }
        }
        s.clear();
        return std::nullopt;
    }

    Parsed parse_with_scheme(Input input) {
        uint32_t scheme_end = to_u32(s.size());
        SchemeType type = scheme_type_of(s);
        s.push_back(':');
        switch (type) {
        case SchemeType::File: {
            const Parsed* base_file = (base && base->scheme() == "file") ? base : nullptr;
            s.clear();
            return parse_file(input, type, base_file);
        }
        case SchemeType::SpecialNotFile: {
            auto [slashes, remaining] = input.count_matching([](char32_t c) { return c == '/' || c == '\\'; });
            if (base && slashes < 2 && base->scheme() == std::string_view(s).substr(0, scheme_end)) {
                s.clear();
                return parse_relative(input, type, *base);
            }
            return after_double_slash(remaining, type, scheme_end);
        }
        case SchemeType::NotSpecial:
            return parse_non_special(input, type, scheme_end);
        }
        fail(kRelativeWithoutBase);
    }

    Parsed parse_non_special(Input input, SchemeType type, uint32_t scheme_end) {
        if (auto after = input.split_prefix(U"//")) return after_double_slash(*after, type, scheme_end);
        uint32_t path_start = to_u32(s.size());
        Input remaining;
        if (auto after = input.split_prefix(U'/')) {
            s.push_back('/');
            bool has_host = false;
            remaining = parse_path(type, has_host, path_start, *after);
        } else {
            remaining = parse_cannot_be_a_base_path(input);
        }
        return with_query_and_fragment(type, scheme_end, path_start, path_start, path_start, HostKind::None,
                                       std::nullopt, path_start, remaining);
    }

    Parsed make(uint32_t scheme_end, uint32_t username_end, uint32_t host_start, uint32_t host_end, HostKind host,
                std::optional<uint16_t> port, uint32_t path_start, std::optional<uint32_t> query_start,
                std::optional<uint32_t> fragment_start) {
        Parsed parsed;
        parsed.s = std::move(s);
        parsed.scheme_end = scheme_end;
        parsed.username_end = username_end;
        parsed.host_start = host_start;
        parsed.host_end = host_end;
        parsed.host = host;
        parsed.port = port;
        parsed.path_start = path_start;
        parsed.query_start = query_start;
        parsed.fragment_start = fragment_start;
        return parsed;
    }

    Parsed copy_base(const Parsed& base_url, std::optional<uint32_t> query_start,
                     std::optional<uint32_t> fragment_start) {
        Parsed parsed = base_url;
        parsed.s = std::move(s);
        parsed.query_start = query_start;
        parsed.fragment_start = fragment_start;
        return parsed;
    }

    Parsed parse_file(Input input, SchemeType type, const Parsed* base_file) {
        auto [first_char, after_first] = input.split_first();
        if (first_char && (*first_char == '/' || *first_char == '\\')) {
            auto [next_char, after_next] = after_first.split_first();
            if (next_char && (*next_char == '/' || *next_char == '\\')) {
                // file host state
                s += "file://";
                uint32_t scheme_end = 4;
                uint32_t host_start = 7;
                auto [has_host_flag, host, remaining] = parse_file_host(after_next);
                uint32_t host_end = to_u32(s.size());
                bool has_host = host != HostKind::None;
                if (has_host_flag) {
                    remaining = parse_path_start(SchemeType::File, has_host, remaining);
                } else {
                    size_t path_start = s.size();
                    s.push_back('/');
                    remaining = parse_path(SchemeType::File, has_host, path_start, remaining);
                }
                if (!has_host) {
                    s.erase(host_start, host_end - host_start);
                    host_end = host_start;
                    host = HostKind::None;
                }
                auto [query_start, fragment_start] = parse_query_and_fragment(type, scheme_end, remaining);
                return make(scheme_end, host_start, host_start, host_end, host, std::nullopt, host_end, query_start,
                            fragment_start);
            }
            s += "file://";
            uint32_t scheme_end = 4;
            size_t host_start = 7;
            size_t host_end = host_start;
            HostKind host = HostKind::None;
            if (!starts_with_windows_drive_letter_segment(after_first)) {
                if (base_file) {
                    std::string_view first_segment = base_file->first_path_segment();
                    if (is_normalized_windows_drive_letter(first_segment)) {
                        s.push_back('/');
                        s += first_segment;
                    } else if (base_file->has_host()) {
                        s += base_file->host_str();
                        host_end = s.size();
                        host = base_file->host;
                    }
                }
            }
            Input parse_path_input = after_first;
            if (first_char) {
                char32_t c = *first_char;
                if (c == '/' || c == '\\' || c == '?' || c == '#') parse_path_input = input;
            }
            bool no_host = false;
            Input remaining = parse_path(SchemeType::File, no_host, host_end, parse_path_input);
            auto [query_start, fragment_start] = parse_query_and_fragment(type, scheme_end, remaining);
            return make(scheme_end, uint32_t(host_start), uint32_t(host_start), uint32_t(host_end), host,
                        std::nullopt, uint32_t(host_end), query_start, fragment_start);
        }
        if (base_file) {
            const Parsed& base_url = *base_file;
            if (!first_char) {
                s += base_url.before_fragment();
                return copy_base(base_url, base_url.query_start, std::nullopt);
            }
            if (*first_char == '?') {
                s += base_url.before_query();
                auto [query_start, fragment_start] = parse_query_and_fragment(type, base_url.scheme_end, input);
                return copy_base(base_url, query_start, fragment_start);
            }
            if (*first_char == '#') return fragment_only(base_url, input);
            if (!starts_with_windows_drive_letter_segment(input)) {
                s += base_url.before_query();
                shorten_path(SchemeType::File, base_url.path_start);
                bool has_host = true;
                Input remaining = parse_path(SchemeType::File, has_host, base_url.path_start, input);
                return with_query_and_fragment(SchemeType::File, base_url.scheme_end, base_url.username_end,
                                               base_url.host_start, base_url.host_end, base_url.host, base_url.port,
                                               base_url.path_start, remaining);
            }
        }
        s += "file:///";
        uint32_t scheme_end = 4;
        uint32_t path_start = 7;
        bool no_host = false;
        Input remaining = parse_path(SchemeType::File, no_host, path_start, input);
        auto [query_start, fragment_start] = parse_query_and_fragment(SchemeType::File, scheme_end, remaining);
        return make(scheme_end, path_start, path_start, path_start, HostKind::None, std::nullopt, path_start,
                    query_start, fragment_start);
    }

    Parsed parse_relative(Input input, SchemeType type, const Parsed& base_url) {
        auto [first_char, after_first] = input.split_first();
        if (!first_char) {
            s += base_url.before_fragment();
            return copy_base(base_url, base_url.query_start, std::nullopt);
        }
        char32_t first = *first_char;
        if (first == '?') {
            s += base_url.before_query();
            auto [query_start, fragment_start] = parse_query_and_fragment(type, base_url.scheme_end, input);
            return copy_base(base_url, query_start, fragment_start);
        }
        if (first == '#') return fragment_only(base_url, input);
        if (first == '/' || first == '\\') {
            auto [slashes, remaining] = input.count_matching([](char32_t c) { return c == '/' || c == '\\'; });
            if (slashes >= 2) {
                uint32_t scheme_end = base_url.scheme_end;
                s += base_url.slice(0, scheme_end + 1);
                if (auto after = input.split_prefix(U"//")) return after_double_slash(*after, type, scheme_end);
                return after_double_slash(remaining, type, scheme_end);
            }
            uint32_t path_start = base_url.path_start;
            s += base_url.slice(0, path_start);
            s.push_back('/');
            bool has_host = true;
            Input rest = parse_path(type, has_host, path_start, after_first);
            return with_query_and_fragment(type, base_url.scheme_end, base_url.username_end, base_url.host_start,
                                           base_url.host_end, base_url.host, base_url.port, base_url.path_start, rest);
        }
        s += base_url.before_query();
        pop_path(type, base_url.path_start);
        if (s.size() == base_url.path_start &&
            (is_special(scheme_type_of(base_url.scheme())) || !input.is_empty())) {
            s.push_back('/');
        }
        bool has_host = true;
        Input rest;
        auto [lead, after_lead] = input.split_first();
        if (lead && *lead == '/') {
            rest = parse_path(type, has_host, base_url.path_start, after_lead);
        } else {
            rest = parse_path(type, has_host, base_url.path_start, input);
        }
        return with_query_and_fragment(type, base_url.scheme_end, base_url.username_end, base_url.host_start,
                                       base_url.host_end, base_url.host, base_url.port, base_url.path_start, rest);
    }

    Parsed after_double_slash(Input input, SchemeType type, uint32_t scheme_end) {
        s += "//";
        size_t before_authority = s.size();
        auto [username_end, remaining] = parse_userinfo(input, type);
        bool has_authority = before_authority != s.size();
        uint32_t host_start = to_u32(s.size());
        auto [host_end, host, port, rest] = parse_host_and_port(remaining, scheme_end, type);
        if (host == HostKind::None && has_authority) fail(kEmptyHost);
        uint32_t path_start = to_u32(s.size());
        bool has_host = true;
        rest = parse_path_start(type, has_host, rest);
        return with_query_and_fragment(type, scheme_end, username_end, host_start, host_end, host, port, path_start,
                                       rest);
    }

    std::pair<uint32_t, Input> parse_userinfo(Input input, SchemeType type) {
        std::optional<std::pair<uint32_t, Input>> last_at;
        Input remaining = input;
        uint32_t char_count = 0;
        while (auto c = remaining.next()) {
            char32_t ch = *c;
            if (ch == '@') {
                last_at = std::make_pair(char_count, remaining);
            } else if (ch == '/' || ch == '?' || ch == '#' || (ch == '\\' && is_special(type))) {
                break;
            }
            ++char_count;
        }
        if (!last_at) return {to_u32(s.size()), input};
        uint32_t userinfo_char_count = last_at->first;
        Input after_at = last_at->second;
        if (userinfo_char_count == 0) {
            auto [c, unused] = after_at.split_first();
            (void)unused;
            if (c && (*c == '/' || *c == '?' || *c == '#' || (is_special(type) && *c == '\\'))) fail(kEmptyHost);
            return {to_u32(s.size()), after_at};
        }
        std::optional<uint32_t> username_end;
        bool has_password = false;
        bool has_username = false;
        while (userinfo_char_count > 0) {
            char32_t c = *input.next();
            --userinfo_char_count;
            if (c == ':' && !username_end) {
                username_end = to_u32(s.size());
                if (userinfo_char_count > 0) {
                    s.push_back(':');
                    has_password = true;
                }
            } else {
                if (!has_password) has_username = true;
                percent_encode_char(s, c, USERINFO);
            }
        }
        uint32_t end = username_end ? *username_end : to_u32(s.size());
        if (has_username || has_password) s.push_back('@');
        return {end, after_at};
    }

    struct HostAndPort {
        uint32_t host_end;
        HostKind host;
        std::optional<uint16_t> port;
        Input remaining;
    };

    HostAndPort parse_host_and_port(Input input, uint32_t scheme_end, SchemeType type) {
        auto [host, remaining] = parse_host(input, type);
        s += host.text;
        uint32_t host_end = to_u32(s.size());
        if (host.kind == HostKind::Domain && host.text.empty()) {
            if (remaining.starts_with(U':')) fail(kEmptyHost);
            if (is_special(type)) fail(kEmptyHost);
        }
        std::optional<uint16_t> port;
        if (auto after = remaining.split_prefix(U':')) {
            auto default_for_scheme = default_port(std::string_view(s).substr(0, scheme_end));
            auto [parsed_port, rest] = parse_port(*after, default_for_scheme);
            port = parsed_port;
            if (port) {
                s.push_back(':');
                s += std::to_string(*port);
            }
            remaining = rest;
        }
        return {host_end, host_internal(host), port, remaining};
    }

    std::pair<Host, Input> parse_host(Input input, SchemeType type) {
        bool inside_brackets = false;
        std::string host_text;
        size_t pos = input.pos;
        while (pos < input.end) {
            char32_t c = (*input.text)[pos];
            if (c == ':' && !inside_brackets) break;
            if (c == '\\' && is_special(type)) break;
            if (c == '/' || c == '?' || c == '#') break;
            if (!is_tab_or_newline(c)) {
                if (c == '[') inside_brackets = true;
                if (c == ']') inside_brackets = false;
                append_utf8(host_text, c);
            }
            ++pos;
        }
        Input remaining = input;
        remaining.pos = pos;
        if (type == SchemeType::SpecialNotFile && host_text.empty()) fail(kEmptyHost);
        if (!is_special(type)) return {parse_opaque_host(host_text), remaining};
        return {parse_special_host(host_text), remaining};
    }

    struct FileHost {
        bool has_host;
        HostKind host;
        Input remaining;
    };

    FileHost parse_file_host(Input input) {
        std::string host_text;
        size_t pos = input.pos;
        while (pos < input.end) {
            char32_t c = (*input.text)[pos];
            if (c == '/' || c == '\\' || c == '?' || c == '#') break;
            if (!is_tab_or_newline(c)) append_utf8(host_text, c);
            ++pos;
        }
        if (is_windows_drive_letter_str(host_text)) return {false, HostKind::None, input};
        Input remaining = input;
        remaining.pos = pos;
        if (host_text.empty()) return {false, HostKind::None, remaining};
        Host host = parse_special_host(host_text);
        if (host.kind == HostKind::Domain && host.text == "localhost") return {false, HostKind::None, remaining};
        s += host.text;
        return {true, host_internal(host), remaining};
    }

    std::pair<std::optional<uint16_t>, Input> parse_port(Input input, std::optional<uint16_t> default_for_scheme) {
        uint32_t port = 0;
        bool has_any_digit = false;
        while (true) {
            auto [c, remaining] = input.split_first();
            if (!c) break;
            if (*c >= '0' && *c <= '9') {
                port = port * 10 + uint32_t(*c - '0');
                if (port > UINT16_MAX) fail(kInvalidPort);
                has_any_digit = true;
            } else if (context == Context::UrlParser && !(*c == '/' || *c == '\\' || *c == '?' || *c == '#')) {
                fail(kInvalidPort);
            } else {
                break;
            }
            input = remaining;
        }
        if (!has_any_digit && context == Context::Setter && !input.is_empty()) fail(kInvalidPort);
        std::optional<uint16_t> result = uint16_t(port);
        if (!has_any_digit || result == default_for_scheme) result = std::nullopt;
        return {result, input};
    }

    Input parse_path_start(SchemeType type, bool& has_host, Input input) {
        size_t path_start = s.size();
        auto [maybe_c, remaining] = input.split_first();
        if (is_special(type)) {
            if (s.empty() || s.back() != '/') {
                s.push_back('/');
                if (maybe_c && (*maybe_c == '/' || *maybe_c == '\\'))
                    return parse_path(type, has_host, path_start, remaining);
            }
            return parse_path(type, has_host, path_start, input);
        }
        if (maybe_c && (*maybe_c == '?' || *maybe_c == '#')) return input;
        if (maybe_c && *maybe_c != '/') s.push_back('/');
        return parse_path(type, has_host, path_start, input);
    }

    Input parse_path(SchemeType type, bool& has_host, size_t path_start, Input input) {
        while (true) {
            size_t segment_start = s.size();
            bool ends_with_slash = false;
            while (true) {
                size_t before = input.pos;
                auto next = input.raw_next();
                if (!next) break;
                char32_t c = *next;
                if (is_tab_or_newline(c)) continue;
                if (c == '/') {
                    s.push_back('/');
                    ends_with_slash = true;
                    break;
                }
                if (c == '\\' && is_special(type)) {
                    s.push_back('/');
                    ends_with_slash = true;
                    break;
                }
                if ((c == '?' || c == '#') && context == Context::UrlParser) {
                    input.pos = before;
                    break;
                }
                if (is_file(type) && s.size() > path_start &&
                    is_normalized_windows_drive_letter(std::string_view(s).substr(path_start + 1))) {
                    s.push_back('/');
                    ++segment_start;
                }
                percent_encode_char(s, c, PATH);
            }
            std::string segment =
                s.substr(segment_start, s.size() - segment_start - (ends_with_slash ? 1 : 0));
            if (segment == ".." || segment == "%2e%2e" || segment == "%2e%2E" || segment == "%2E%2e" ||
                segment == "%2E%2E" || segment == "%2e." || segment == "%2E." || segment == ".%2e" ||
                segment == ".%2E") {
                s.resize(segment_start);
                if (!s.empty() && s.back() == '/' && last_slash_can_be_removed(s, path_start)) s.pop_back();
                shorten_path(type, path_start);
                if (ends_with_slash && (s.empty() || s.back() != '/')) s.push_back('/');
            } else if (segment == "." || segment == "%2e" || segment == "%2E") {
                s.resize(segment_start);
                if (s.empty() || s.back() != '/') s.push_back('/');
            } else if (is_file(type) && segment_start == path_start + 1 && is_windows_drive_letter_str(segment)) {
                char first = segment[0];
                s.resize(segment_start);
                s.push_back(first);
                s.push_back(':');
                if (ends_with_slash) s.push_back('/');
                if (has_host) has_host = false;
            }
            if (!ends_with_slash) break;
        }
        if (is_file(type)) {
            std::string path = s.substr(path_start);
            s.resize(path_start);
            s.push_back('/');
            size_t skip = path.find_first_not_of('/');
            if (skip != std::string::npos) s.append(path, skip, std::string::npos);
        }
        return input;
    }

    static bool last_slash_can_be_removed(const std::string& serialization, size_t path_start) {
        std::string_view before_segment = std::string_view(serialization).substr(0, serialization.size() - 1);
        size_t segment_before_start = before_segment.rfind('/');
        if (segment_before_start == std::string_view::npos) return false;
        return segment_before_start >= path_start &&
               !path_starts_with_windows_drive_letter(std::string_view(serialization).substr(segment_before_start));
    }

    void shorten_path(SchemeType type, size_t path_start) {
        if (s.size() == path_start) return;
        if (is_file(type) && is_normalized_windows_drive_letter(std::string_view(s).substr(path_start))) return;
        pop_path(type, path_start);
    }

    void pop_path(SchemeType type, size_t path_start) {
        if (s.size() > path_start) {
            size_t slash = std::string_view(s).substr(path_start).rfind('/');
            size_t segment_start = slash == std::string_view::npos ? path_start : path_start + slash + 1;
            if (!(is_file(type) && is_normalized_windows_drive_letter(std::string_view(s).substr(segment_start))))
                s.resize(segment_start);
        }
    }

    Input parse_cannot_be_a_base_path(Input input) {
        while (true) {
            Input before = input;
            auto c = input.next();
            if (!c) return input;
            if ((*c == '?' || *c == '#') && context == Context::UrlParser) return before;
            percent_encode_char(s, *c, CONTROLS);
        }
    }

    Parsed with_query_and_fragment(SchemeType type, uint32_t scheme_end, uint32_t username_end, uint32_t host_start,
                                   uint32_t host_end, HostKind host, std::optional<uint16_t> port,
                                   uint32_t path_start, Input remaining) {
        if (path_start == scheme_end + 1) {
            if (std::string_view(s).substr(path_start).starts_with("//")) {
                s.insert(path_start, "/.");
                path_start += 2;
            }
        } else if (path_start == scheme_end + 3 && std::string_view(s).substr(scheme_end, 3) == ":/.") {
            if (!(path_start + 1 < s.size() && s[path_start + 1] == '/')) {
                s.replace(scheme_end, path_start - scheme_end, ":");
                path_start -= 2;
            }
        }
        auto [query_start, fragment_start] = parse_query_and_fragment(type, scheme_end, remaining);
        return make(scheme_end, username_end, host_start, host_end, host, port, path_start, query_start,
                    fragment_start);
    }

    std::pair<std::optional<uint32_t>, std::optional<uint32_t>> parse_query_and_fragment(SchemeType type,
                                                                                         uint32_t scheme_end,
                                                                                         Input input) {
        std::optional<uint32_t> query_start;
        auto c = input.next();
        if (!c) return {std::nullopt, std::nullopt};
        if (*c == '?') {
            query_start = to_u32(s.size());
            s.push_back('?');
            auto rest = parse_query(type, scheme_end, input);
            if (!rest) return {query_start, std::nullopt};
            input = *rest;
        } else if (*c != '#') {
            fail(kRelativeWithoutBase);  // unreachable (crate: programming error)
        }
        uint32_t fragment_start = to_u32(s.size());
        s.push_back('#');
        parse_fragment(input);
        return {query_start, fragment_start};
    }

    std::optional<Input> parse_query(SchemeType type, uint32_t scheme_end, Input input) {
        (void)scheme_end;
        const AsciiSet& set = is_special(type) ? SPECIAL_QUERY : QUERY;
        std::string part;
        while (auto c = input.raw_next()) {
            if (is_tab_or_newline(*c)) continue;
            if (*c == '#' && context == Context::UrlParser) {
                percent_encode_bytes(s, part, set);
                return input;
            }
            append_utf8(part, *c);
        }
        percent_encode_bytes(s, part, set);
        return std::nullopt;
    }

    Parsed fragment_only(const Parsed& base_url, Input input) {
        std::string_view before = base_url.before_fragment();
        s += before;
        s.push_back('#');
        input.next();  // '#'
        parse_fragment(input);
        Parsed parsed = base_url;
        parsed.s = std::move(s);
        parsed.fragment_start = to_u32(before.size());
        return parsed;
    }

    void parse_fragment(Input input) {
        while (auto c = input.raw_next()) {
            if (is_tab_or_newline(*c)) continue;
            percent_encode_char(s, *c, FRAGMENT);
        }
    }
};

// ---------------------------------------------------------------------------
// Url <-> Parsed

struct Components {
    std::string scheme;
    std::string username;
    std::optional<std::string> password;
    std::string host;
    std::optional<uint16_t> port;
    std::string path;
    std::optional<std::string> query;
    std::optional<std::string> fragment;
};

Components components_of(const Parsed& parsed) {
    Components c;
    c.scheme = std::string(parsed.scheme());
    c.username = std::string(parsed.username());
    if (auto password = parsed.password()) c.password = std::string(*password);
    c.host = std::string(parsed.host_str());
    c.port = parsed.port;
    c.path = std::string(parsed.path());
    if (auto query = parsed.query()) c.query = std::string(*query);
    if (auto fragment = parsed.fragment()) c.fragment = std::string(*fragment);
    return c;
}

Parsed parsed_of(const Components& c) {
    Parsed p;
    p.s = c.scheme;
    p.scheme_end = to_u32(c.scheme.size());
    p.s.push_back(':');
    bool authority = is_special(scheme_type_of(c.scheme)) || !c.host.empty() || !c.username.empty() ||
                     c.password.has_value() || c.port.has_value();
    if (authority) {
        p.s += "//";
        if (!c.username.empty() || c.password) {
            p.s += c.username;
            p.username_end = to_u32(p.s.size());
            if (c.password) {
                p.s.push_back(':');
                p.s += *c.password;
            }
            p.s.push_back('@');
        } else {
            p.username_end = to_u32(p.s.size());
        }
        p.host_start = to_u32(p.s.size());
        p.s += c.host;
        p.host_end = to_u32(p.s.size());
        p.host = c.host.empty() ? HostKind::None : (c.host.front() == '[' ? HostKind::Ipv6 : HostKind::Domain);
        if (c.port) {
            p.s.push_back(':');
            p.s += std::to_string(*c.port);
        }
        p.port = c.port;
    } else {
        p.username_end = p.host_start = p.host_end = to_u32(p.s.size());
        if (c.path.starts_with("//")) p.s += "/.";
    }
    p.path_start = to_u32(p.s.size());
    p.s += c.path;
    if (c.query) {
        p.query_start = to_u32(p.s.size());
        p.s.push_back('?');
        p.s += *c.query;
    }
    if (c.fragment) {
        p.fragment_start = to_u32(p.s.size());
        p.s.push_back('#');
        p.s += *c.fragment;
    }
    return p;
}

Parsed parse_with_base(std::string_view text, const Parsed* base) {
    std::u32string decoded = decode_utf8_lossy(text);
    Parser parser;
    parser.base = base;
    return parser.parse_url(decoded);
}

// Url::strip_trailing_spaces_from_opaque_path
void strip_trailing_spaces_from_opaque_path(Parsed& p) {
    if (!p.cannot_be_a_base() || p.fragment_start || p.query_start) return;
    size_t end = p.s.size();
    while (end > 0 && p.s[end - 1] == ' ') --end;
    p.s.resize(end);
}

std::optional<std::string> take_fragment(Parsed& p) {
    if (!p.fragment_start) return std::nullopt;
    std::string fragment = p.s.substr(*p.fragment_start + 1);
    p.s.resize(*p.fragment_start);
    p.fragment_start.reset();
    return fragment;
}

void restore_fragment(Parsed& p, const std::optional<std::string>& fragment) {
    if (!fragment) return;
    p.fragment_start = to_u32(p.s.size());
    p.s.push_back('#');
    p.s += *fragment;
}

bool byte_serialized_unchanged(uint8_t byte) {
    return byte == '*' || byte == '-' || byte == '.' || byte == '_' || (byte >= '0' && byte <= '9') ||
           (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z');
}

void byte_serialize(std::string& out, std::string_view input) {
    for (char ch : input) {
        uint8_t byte = uint8_t(ch);
        if (byte_serialized_unchanged(byte)) {
            out.push_back(ch);
        } else if (byte == ' ') {
            out.push_back('+');
        } else {
            push_percent_byte(out, byte);
        }
    }
}

void append_form_pair(std::string& target, size_t start_position, std::string_view name, std::string_view value) {
    if (target.size() > start_position) target.push_back('&');
    byte_serialize(target, name);
    target.push_back('=');
    byte_serialize(target, value);
}

std::string form_decode(std::string_view input) {
    std::string replaced(input);
    for (char& ch : replaced)
        if (ch == '+') ch = ' ';
    return lossy_utf8_string(percent_decode_bytes(replaced));
}

std::string origin_of(const Parsed& p) {
    std::string_view scheme = p.scheme();
    if (scheme == "blob") {
        try {
            Parsed inner = parse_with_base(p.path(), nullptr);
            return origin_of(inner);
        } catch (const Error&) {
            return "null";
        }
    }
    if (scheme == "ftp" || scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss") {
        std::string out(scheme);
        out += "://";
        out += p.host_str();
        auto port = p.port ? p.port : default_port(scheme);
        if (port && port != default_port(scheme)) {
            out.push_back(':');
            out += std::to_string(*port);
        }
        return out;
    }
    return "null";
}

}  // namespace

#define IPA_URL_COMPONENTS() \
    Components { scheme_, username_, password_, host_, port_, path_, query_, fragment_ }

#define IPA_URL_ASSIGN(parsed)                     \
    do {                                           \
        Components c_ = components_of(parsed);     \
        scheme_ = std::move(c_.scheme);            \
        username_ = std::move(c_.username);        \
        password_ = std::move(c_.password);        \
        host_ = std::move(c_.host);                \
        port_ = c_.port;                           \
        path_ = std::move(c_.path);                \
        query_ = std::move(c_.query);              \
        fragment_ = std::move(c_.fragment);        \
    } while (0)

Url Url::parse(std::string_view text) {
    Parsed parsed = parse_with_base(text, nullptr);
    Url url;
    Components c = components_of(parsed);
    url.scheme_ = std::move(c.scheme);
    url.username_ = std::move(c.username);
    url.password_ = std::move(c.password);
    url.host_ = std::move(c.host);
    url.port_ = c.port;
    url.path_ = std::move(c.path);
    url.query_ = std::move(c.query);
    url.fragment_ = std::move(c.fragment);
    return url;
}

std::optional<Url> Url::try_parse(std::string_view text) {
    try {
        return parse(text);
    } catch (const Error&) {
        return std::nullopt;
    }
}

uint16_t Url::port_or_default() const {
    if (port_) return *port_;
    if (auto port = default_port(scheme_)) return *port;
    return 0;
}

void Url::set_path(std::string path) {
    Parsed p = parsed_of(IPA_URL_COMPONENTS());
    // take_after_path
    std::string after_path;
    if (p.query_start || p.fragment_start) {
        uint32_t index = p.query_start ? *p.query_start : *p.fragment_start;
        after_path = p.s.substr(index);
        p.s.resize(index);
    }
    uint32_t old_after_path = to_u32(p.s.size());
    bool cannot_be_a_base = p.cannot_be_a_base();
    SchemeType type = scheme_type_of(p.scheme());
    p.s.resize(p.path_start);
    Parser parser;
    parser.context = Context::Setter;
    parser.s = std::move(p.s);
    std::u32string text = decode_utf8_lossy(path);
    Input input{&text, 0, text.size()};
    if (cannot_be_a_base) {
        if (!text.empty() && text.front() == '/') {
            parser.s += "%2F";
            input.pos = 1;
        }
        parser.parse_cannot_be_a_base_path(input);
    } else {
        bool has_host = true;
        parser.parse_path_start(type, has_host, input);
    }
    p.s = std::move(parser.s);
    // restore_after_path
    uint32_t new_after_path = to_u32(p.s.size());
    if (p.query_start) *p.query_start = *p.query_start - old_after_path + new_after_path;
    if (p.fragment_start) *p.fragment_start = *p.fragment_start - old_after_path + new_after_path;
    p.s += after_path;
    IPA_URL_ASSIGN(p);
}

void Url::set_query(std::optional<std::string> query) {
    Parsed p = parsed_of(IPA_URL_COMPONENTS());
    auto fragment = take_fragment(p);
    if (p.query_start) {
        p.s.resize(*p.query_start);
        p.query_start.reset();
    }
    if (query) {
        p.query_start = to_u32(p.s.size());
        p.s.push_back('?');
        // Input::new_trim_tab_and_newlines
        std::u32string text = decode_utf8_lossy(*query);
        size_t begin = 0, end = text.size();
        while (begin < end && is_tab_or_newline(text[begin])) ++begin;
        while (end > begin && is_tab_or_newline(text[end - 1])) --end;
        SchemeType type = scheme_type_of(p.scheme());
        Parser parser;
        parser.context = Context::Setter;
        parser.s = std::move(p.s);
        parser.parse_query(type, p.scheme_end, Input{&text, begin, end});
        p.s = std::move(parser.s);
    } else if (!fragment) {
        strip_trailing_spaces_from_opaque_path(p);
    }
    restore_fragment(p, fragment);
    IPA_URL_ASSIGN(p);
}

void Url::set_fragment(std::optional<std::string> fragment) {
    Parsed p = parsed_of(IPA_URL_COMPONENTS());
    if (p.fragment_start) p.s.resize(*p.fragment_start);
    if (fragment) {
        p.fragment_start = to_u32(p.s.size());
        p.s.push_back('#');
        std::u32string text = decode_utf8_lossy(*fragment);
        Parser parser;
        parser.context = Context::Setter;
        parser.s = std::move(p.s);
        parser.parse_fragment(Input{&text, 0, text.size()});
        p.s = std::move(parser.s);
    } else {
        p.fragment_start.reset();
        strip_trailing_spaces_from_opaque_path(p);
    }
    IPA_URL_ASSIGN(p);
}

std::vector<std::pair<std::string, std::string>> Url::query_pairs() const {
    return form_urldecode(query_ ? std::string_view(*query_) : std::string_view());
}

std::vector<std::pair<std::string, std::string>> form_urldecode(std::string_view input) {
    std::vector<std::pair<std::string, std::string>> pairs;
    while (!input.empty()) {
        size_t amp = input.find('&');
        std::string_view sequence = input.substr(0, amp);
        input = amp == std::string_view::npos ? std::string_view() : input.substr(amp + 1);
        if (sequence.empty()) continue;
        size_t eq = sequence.find('=');
        std::string_view name = sequence.substr(0, eq);
        std::string_view value = eq == std::string_view::npos ? std::string_view() : sequence.substr(eq + 1);
        pairs.emplace_back(form_decode(name), form_decode(value));
    }
    return pairs;
}

void Url::set_query_pairs(const std::vector<std::pair<std::string, std::string>>& pairs) {
    // query_pairs_mut().clear().extend_pairs(pairs)
    Parsed p = parsed_of(IPA_URL_COMPONENTS());
    auto fragment = take_fragment(p);
    if (!p.query_start) {
        p.query_start = to_u32(p.s.size());
        p.s.push_back('?');
    }
    size_t start = *p.query_start + 1;
    p.s.resize(start);
    for (const auto& [name, value] : pairs) append_form_pair(p.s, start, name, value);
    restore_fragment(p, fragment);
    IPA_URL_ASSIGN(p);
}

void Url::append_query_pair(std::string_view key, std::string_view value) {
    // query_pairs_mut().append_pair(key, value)
    Parsed p = parsed_of(IPA_URL_COMPONENTS());
    auto fragment = take_fragment(p);
    if (!p.query_start) {
        p.query_start = to_u32(p.s.size());
        p.s.push_back('?');
    }
    append_form_pair(p.s, *p.query_start + 1, key, value);
    restore_fragment(p, fragment);
    IPA_URL_ASSIGN(p);
}

Url Url::join(std::string_view reference) const {
    Parsed base = parsed_of(IPA_URL_COMPONENTS());
    Parsed parsed = parse_with_base(reference, &base);
    Url url;
    Components c = components_of(parsed);
    url.scheme_ = std::move(c.scheme);
    url.username_ = std::move(c.username);
    url.password_ = std::move(c.password);
    url.host_ = std::move(c.host);
    url.port_ = c.port;
    url.path_ = std::move(c.path);
    url.query_ = std::move(c.query);
    url.fragment_ = std::move(c.fragment);
    return url;
}

std::string Url::origin() const { return origin_of(parsed_of(IPA_URL_COMPONENTS())); }

std::string Url::str() const { return parsed_of(IPA_URL_COMPONENTS()).s; }

#undef IPA_URL_COMPONENTS
#undef IPA_URL_ASSIGN

std::string percent_encode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        uint8_t byte = uint8_t(ch);
        bool unreserved = (byte >= 'A' && byte <= 'Z') || (byte >= 'a' && byte <= 'z') ||
                          (byte >= '0' && byte <= '9') || byte == '-' || byte == '.' || byte == '_' || byte == '~';
        if (unreserved) {
            out.push_back(ch);
        } else {
            push_percent_byte(out, byte);
        }
    }
    return out;
}

std::string percent_decode(std::string_view text, bool plus_as_space) {
    if (!plus_as_space) return percent_decode_bytes(text);
    std::string replaced(text);
    for (char& ch : replaced)
        if (ch == '+') ch = ' ';
    return percent_decode_bytes(replaced);
}

std::string form_urlencode(const std::vector<std::pair<std::string, std::string>>& pairs) {
    std::string out;
    for (const auto& [name, value] : pairs) append_form_pair(out, 0, name, value);
    return out;
}

}  // namespace ipa
