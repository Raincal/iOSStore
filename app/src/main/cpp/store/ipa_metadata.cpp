#include "store/ipa_metadata.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"
#include "store/serde.h"

namespace ipa::store {

namespace {

constexpr uint64_t kChunkSize = 256 * 1024;
constexpr int64_t kMaxUnixSeconds = 253402300799;   // 9999-12-31T23:59:59Z
constexpr int64_t kMinUnixSeconds = -377705116800;  // -9999-01-01T00:00:00Z
constexpr int64_t kPlistEpoch = 978307200;

Response send_range(const Sender& sender, const Url& url, uint64_t start, uint64_t end) {
    Request request = Request::get(url);
    request.headers.set("Accept-Encoding", "identity");
    request.headers.set("Range", ipa::fmt("bytes={}-{}", start, end));
    request.no_redirects = false;
    return with_context("request IPA byte range", [&] { return sender(request); });
}

}  // namespace

uint64_t validate_range(const Response& response, uint64_t start, uint64_t end, std::optional<uint64_t> expected_size) {
    if (response.status != 206) bail(ipa::fmt("IPA server did not honor byte range (HTTP {})", response.status));
    const std::string* header = response.header("content-range");
    if (!header) bail("IPA response has no Content-Range");
    size_t space = header->find(' ');
    if (space == std::string::npos) bail("invalid IPA Content-Range unit");
    if (!str::iequals(std::string_view(*header).substr(0, space), "bytes")) bail("invalid IPA Content-Range unit");
    std::string_view value = std::string_view(*header).substr(space + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
    size_t slash = value.find('/');
    if (slash == std::string_view::npos) bail("invalid IPA Content-Range");
    std::string_view bounds = value.substr(0, slash);
    std::string_view total = value.substr(slash + 1);
    size_t dash = bounds.find('-');
    if (dash == std::string_view::npos) bail("invalid IPA Content-Range bounds");
    uint64_t actual_start = require_u64(bounds.substr(0, dash), "invalid IPA range start");
    uint64_t actual_end = require_u64(bounds.substr(dash + 1), "invalid IPA range end");
    uint64_t size = require_u64(total, "invalid IPA range size");
    if (actual_start != start || actual_end != end || size == 0 || size <= end ||
        (expected_size && *expected_size != size) || response.body.size() != end - start + 1) {
        bail("IPA response byte range does not match request");
    }
    if (const std::string* length = response.header("content-length")) {
        uint64_t parsed = require_u64(*length, "invalid IPA Content-Length");
        if (parsed != response.body.size()) bail("IPA Content-Length does not match byte range");
    }
    return size;
}

namespace {

class HttpRangeReader final : public RandomAccess {
public:
    HttpRangeReader(Url url, Sender sender) : url_(std::move(url)), sender_(std::move(sender)) {
        Response probe = send_range(sender_, url_, 0, 0);
        size_ = validate_range(probe, 0, 0, std::nullopt);
        if (size_ > uint64_t(INT64_MAX)) bail("IPA is too large for ZIP reader");
    }
    uint64_t size() const override { return size_; }
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override {
        if (size == 0 || offset >= size_) return 0;
        if (cache_.empty() || offset < cache_start_ || offset >= cache_start_ + cache_.size()) fetch_chunk(offset);
        size_t start = size_t(offset - cache_start_);
        size_t length = std::min(size, cache_.size() - start);
        std::memcpy(buffer, cache_.data() + start, length);
        return length;
    }

private:
    void fetch_chunk(uint64_t position) {
        uint64_t start = (position / kChunkSize) * kChunkSize;
        uint64_t end = std::min(start + kChunkSize - 1, size_ - 1);
        Response response = send_range(sender_, url_, start, end);
        validate_range(response, start, end, size_);
        cache_start_ = start;
        cache_ = std::move(response.body);
    }

    Url url_;
    Sender sender_;
    uint64_t size_ = 0;
    uint64_t cache_start_ = 0;
    Bytes cache_;
};

bool is_main_info_plist(std::string_view path) {
    auto parts = str::split(path, '/');
    return parts.size() == 3 && parts[0] == "Payload" && parts[1].ends_with(".app") && parts[2] == "Info.plist";
}

std::optional<timeutil::Timestamp> from_unix(int64_t seconds) {
    if (seconds < kMinUnixSeconds || seconds > kMaxUnixSeconds) return std::nullopt;
    return timeutil::Timestamp{seconds, 0};
}

std::optional<timeutil::Timestamp> ntfs_modified_time(uint64_t ticks) {
    __int128 unix_nanos = (__int128)ticks * 100 - (__int128)11644473600LL * 1000000000LL;
    __int128 seconds = unix_nanos / 1000000000;
    __int128 nanos = unix_nanos % 1000000000;
    if (nanos < 0) {
        nanos += 1000000000;
        seconds -= 1;
    }
    if (seconds < kMinUnixSeconds || seconds > kMaxUnixSeconds) return std::nullopt;
    return timeutil::Timestamp{int64_t(seconds), int32_t(nanos)};
}

std::optional<timeutil::Timestamp> ntfs_custom_modified_time(BytesView field) {
    if (field.size() < 4) return std::nullopt;
    BytesView attributes = field.subspan(4);
    std::optional<timeutil::Timestamp> modified;
    while (attributes.size() >= 4) {
        uint16_t tag = le16(attributes.data());
        size_t size = le16(attributes.data() + 2);
        attributes = attributes.subspan(4);
        if (size > attributes.size()) break;
        if (tag == 1 && size == 24) modified = ntfs_modified_time(le64(attributes.data()));
        attributes = attributes.subspan(size);
    }
    return modified;
}

const char* const kWeekdays[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
const char* const kMonths[] = {"January", "February", "March",     "April",   "May",      "June",
                               "July",    "August",   "September", "October", "November", "December"};

bool valid_civil_date(int year, int month, int day) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < -9999 || year > 9999 || month < 1 || month > 12 || day < 1) return false;
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return day <= kDays[month - 1] + (month == 2 && leap ? 1 : 0);
}

// [year] with default padding: optional sign then exactly four digits.
bool parse_year4(std::string_view& text, int& year) {
    int sign = 1;
    std::string_view rest = text;
    if (rest.starts_with('+') || rest.starts_with('-')) {
        sign = rest.front() == '-' ? -1 : 1;
        rest.remove_prefix(1);
    }
    if (rest.size() < 4 || !str::all_digits(rest.substr(0, 4))) return false;
    year = sign * std::stoi(std::string(rest.substr(0, 4)));
    text = rest.substr(4);
    return true;
}

std::optional<timeutil::Timestamp> parse_named_date(std::string_view text) {
    size_t comma = text.find(',');
    if (comma == std::string_view::npos) return std::nullopt;
    std::string_view weekday_text = text.substr(0, comma);
    std::string_view rest = text.substr(comma + 1);
    if (!rest.starts_with(' ')) return std::nullopt;
    while (rest.starts_with(' ')) rest.remove_prefix(1);
    size_t space = rest.find(' ');
    if (space == std::string_view::npos) return std::nullopt;
    std::string_view month_text = rest.substr(0, space);
    rest = rest.substr(space + 1);
    while (rest.starts_with(' ')) rest.remove_prefix(1);
    int weekday = -1, month = -1;
    for (int i = 0; i < 7; ++i)
        if (str::iequals(weekday_text, kWeekdays[i])) weekday = i;
    for (int i = 0; i < 12; ++i)
        if (str::iequals(month_text, kMonths[i])) month = i + 1;
    if (weekday < 0 || month < 0) return std::nullopt;
    // "[day padding:none], [year]"
    size_t digits = 0;
    while (digits < rest.size() && digits < 2 && rest[digits] >= '0' && rest[digits] <= '9') ++digits;
    if (digits == 0) return std::nullopt;
    int day = std::stoi(std::string(rest.substr(0, digits)));
    rest = rest.substr(digits);
    if (!rest.starts_with(", ")) return std::nullopt;
    rest.remove_prefix(2);
    int year = 0;
    if (!parse_year4(rest, year) || !rest.empty()) return std::nullopt;
    if (!valid_civil_date(year, month, day)) return std::nullopt;
    // Like the time crate's Date::parse, the weekday name must be valid but is
    // not checked against the calendar date ("Tuesday, January 2, 2006" parses).
    return timeutil::Timestamp{timeutil::from_civil({year, month, day, 0, 0, 0}), 0};
}

std::optional<timeutil::Timestamp> parse_iso_date(std::string_view text) {
    int year = 0;
    std::string_view rest = text;
    if (!parse_year4(rest, year)) return std::nullopt;
    if (rest.size() != 6 || rest[0] != '-' || rest[3] != '-' || !str::all_digits(rest.substr(1, 2)) ||
        !str::all_digits(rest.substr(4, 2)))
        return std::nullopt;
    int month = std::stoi(std::string(rest.substr(1, 2)));
    int day = std::stoi(std::string(rest.substr(4, 2)));
    if (!valid_civil_date(year, month, day)) return std::nullopt;
    return timeutil::Timestamp{timeutil::from_civil({year, month, day, 0, 0, 0}), 0};
}

timeutil::Timestamp plist_date_timestamp(const Plist::Date& date) {
    double whole = std::floor(date.seconds_since_2001);
    double fraction = date.seconds_since_2001 - whole;
    int64_t seconds = kPlistEpoch + int64_t(whole);
    int32_t nanos = int32_t(std::llround(fraction * 1e9));
    if (nanos >= 1000000000) {
        nanos -= 1000000000;
        seconds += 1;
    }
    return timeutil::Timestamp{seconds, nanos};
}

}  // namespace

std::string format_rfc3339_utc(timeutil::Timestamp timestamp) {
    int year = timeutil::to_civil(timestamp.seconds).year;
    if (year < 0 || year > 9999) bail("The year component cannot be formatted into the requested format.");
    return timeutil::format_rfc3339(timestamp, 9, 0, true);
}

Json version_metadata_json(const VersionMetadata& metadata) {
    return Json::object({{"displayVersion", Json(metadata.display_version)}, {"releaseDate", Json(metadata.release_date)}});
}

std::string go_float_string(double value) {
    if (std::isnan(value)) return "NaN";
    if (value == INFINITY) return "+Inf";
    if (value == -INFINITY) return "-Inf";
    if (value == 0) return std::signbit(value) ? "-0" : "0";
    DecimalParts parts = decompose_double(std::fabs(value));
    std::string_view digits(parts.digits, parts.count);
    std::string out = std::signbit(value) ? "-" : "";
    if (parts.exponent < -4 || parts.exponent >= 6) {
        out.push_back(digits[0]);
        if (digits.size() > 1) {
            out.push_back('.');
            out.append(digits.substr(1));
        }
        out += ipa::fmt("e{}{:02}", parts.exponent < 0 ? '-' : '+', std::abs(parts.exponent));
        return out;
    }
    int point = parts.exponent + 1;
    if (point <= 0) {
        out += "0.";
        out.append(size_t(-point), '0');
        out.append(digits);
    } else if (size_t(point) >= digits.size()) {
        out.append(digits);
        out.append(size_t(point) - digits.size(), '0');
    } else {
        out.append(digits.substr(0, size_t(point)));
        out.push_back('.');
        out.append(digits.substr(size_t(point)));
    }
    return out;
}

std::string go_display_value(const Plist& value) {
    switch (value.type()) {
        case Plist::Type::String: return *value.as_string();
        case Plist::Type::Integer: return std::to_string(*value.as_integer());
        case Plist::Type::Real: return go_float_string(*value.as_real());
        case Plist::Type::Bool: return *value.as_bool() ? "true" : "false";
        case Plist::Type::Data: {
            std::string out = "[";
            const Bytes& bytes = *value.as_data();
            for (size_t i = 0; i < bytes.size(); ++i) {
                if (i) out += ' ';
                out += std::to_string(bytes[i]);
            }
            return out + "]";
        }
        case Plist::Type::Array: {
            std::string out = "[";
            const Plist::Array& values = *value.as_array();
            for (size_t i = 0; i < values.size(); ++i) {
                if (i) out += ' ';
                out += go_display_value(values[i]);
            }
            return out + "]";
        }
        case Plist::Type::Dictionary: {
            std::vector<const std::pair<std::string, Plist>*> entries;
            for (const auto& entry : *value.as_dictionary()) entries.push_back(&entry);
            std::sort(entries.begin(), entries.end(), [](auto* left, auto* right) { return left->first < right->first; });
            std::string out = "map[";
            for (size_t i = 0; i < entries.size(); ++i) {
                if (i) out += ' ';
                out += entries[i]->first + ":" + go_display_value(entries[i]->second);
            }
            return out + "]";
        }
        case Plist::Type::Date: {
            std::string xml = format_rfc3339_utc(plist_date_timestamp(*value.as_date()));
            if (xml.ends_with('Z')) xml.pop_back();
            std::replace(xml.begin(), xml.end(), 'T', ' ');
            return xml + " +0000 UTC";
        }
        case Plist::Type::Uid: {
            // Plist exposes UIDs only through to_json(); the Rust formatter prints the integer.
            Json json = value.to_json();
            if (auto number = json.as_u64()) return std::to_string(*number);
            if (const Json* uid = json.get("CF$UID"); uid && uid->as_u64()) return std::to_string(*uid->as_u64());
            return json.dump();
        }
    }
    return {};
}

timeutil::Timestamp parse_release_date(const Plist& value) {
    switch (value.type()) {
        case Plist::Type::Date:
            return plist_date_timestamp(*value.as_date());
        case Plist::Type::String: {
            std::string_view text = trim_unicode(*value.as_string());
            if (auto date = timeutil::parse_rfc3339(text); date && text.find(' ') == std::string_view::npos) return *date;
            if (auto date = parse_named_date(text)) return *date;
            if (auto date = parse_iso_date(text)) return *date;
            bail("invalid IPA release date");
        }
        case Plist::Type::Integer: {
            auto date = from_unix(*value.as_integer());
            if (!date) {
                Error error("value out of range");
                throw error.context("invalid IPA release date timestamp");
            }
            return *date;
        }
        case Plist::Type::Real: {
            double number = *value.as_real();
            if (std::isfinite(number)) {
                int64_t seconds = number >= 9.2233720368547758e18   ? INT64_MAX
                                  : number <= -9.2233720368547758e18 ? INT64_MIN
                                                                     : int64_t(number);
                auto date = from_unix(seconds);
                if (!date) {
                    Error error("value out of range");
                    throw error.context("invalid IPA release date timestamp");
                }
                return *date;
            }
            break;
        }
        default:
            break;
    }
    bail("IPA release date has unsupported type");
}

timeutil::Timestamp go_dos_time(uint16_t dos_date, uint16_t dos_time) {
    int year = int(dos_date >> 9) + 1980;
    int month = int((dos_date >> 5) & 0xf);
    int normalized_year = year + (month - 1 >= 0 ? (month - 1) / 12 : -1);
    int normalized_month = ((month - 1) % 12 + 12) % 12 + 1;
    int64_t first = timeutil::from_civil({normalized_year, normalized_month, 1, 0, 0, 0});
    int64_t seconds = first + (int64_t(dos_date & 0x1f) - 1) * 86400 + int64_t(dos_time >> 11) * 3600 +
                      int64_t((dos_time >> 5) & 0x3f) * 60 + int64_t(dos_time & 0x1f) * 2;
    return timeutil::Timestamp{seconds, 0};
}

timeutil::Timestamp zip_modified_time(BytesView extra, uint16_t dos_date, uint16_t dos_time) {
    std::optional<timeutil::Timestamp> modified;
    while (extra.size() >= 4) {
        uint16_t id = le16(extra.data());
        size_t length = le16(extra.data() + 2);
        if (length > extra.size() - 4) break;
        BytesView data = extra.subspan(4, length);
        extra = extra.subspan(4 + length);
        std::optional<timeutil::Timestamp> timestamp;
        if (id == 0x5455) {
            // Central-directory extended timestamp: flags, then the modification time.
            if (data.size() >= 5) timestamp = from_unix(int64_t(le32(data.data() + 1)));
        } else if ((id == 0x000d || id == 0x5855) && data.size() >= 8) {
            timestamp = from_unix(int64_t(le32(data.data() + 4)));
        } else if (id == 0x000a) {
            timestamp = ntfs_custom_modified_time(data);
        }
        if (timestamp) modified = timestamp;
    }
    return modified ? *modified : go_dos_time(dos_date, dos_time);
}

VersionMetadata parse_info_plist(BytesView bytes, BytesView central_extra, uint16_t dos_date, uint16_t dos_time) {
    Plist info = with_context("decode IPA Info.plist", [&] { return Plist::parse(bytes); });
    if (!info.as_dictionary()) bail("IPA Info.plist is not a dictionary");
    const Plist* display = info.get("CFBundleShortVersionString");
    if (!display) display = info.get("bundleShortVersionString");
    if (!display) bail("IPA Info.plist has no display version");
    std::string display_version(trim_unicode(go_display_value(*display)));
    if (display_version.empty()) bail("IPA display version is empty");
    const Plist* release = info.get("releaseDate");
    if (!release) release = info.get("ReleaseDate");
    timeutil::Timestamp release_date =
        release ? parse_release_date(*release) : zip_modified_time(central_extra, dos_date, dos_time);
    return VersionMetadata{display_version, format_rfc3339_utc(release_date)};
}

VersionMetadata read_version_metadata_with_sender(const std::string& url_text, Sender sender) {
    Url url = with_context("invalid IPA download URL", [&] { return Url::parse(url_text); });
    if ((url.scheme() != "http" && url.scheme() != "https") || url.host().empty()) bail("unsupported IPA download URL");
    auto reader = std::make_shared<HttpRangeReader>(url, std::move(sender));
    zip::Archive archive = with_context("open remote IPA ZIP", [&] { return zip::Archive(reader); });
    for (size_t index = 0; index < archive.size(); ++index) {
        const zip::Entry& entry = archive.entry(index);
        std::string name = str::utf8_lossy(entry.name);
        if (!is_main_info_plist(name)) continue;
        Bytes bytes = with_context("read IPA Info.plist", [&] { return archive.read(index); });
        return parse_info_plist(bytes, entry.central_extra, entry.modified.date, entry.modified.time);
    }
    bail("IPA has no top-level app Info.plist");
}

VersionMetadata read_version_metadata_from_ipa(const std::string& url) {
    std::shared_ptr<Transport> transport = Transport::create();
    return read_version_metadata_with_sender(url, [transport](const Request& request) { return transport->send(request); });
}

}  // namespace ipa::store
