#include "store/serde.h"

#include "core/fmt.h"
#include <limits>

#include "core/error.h"
#include "core/strings.h"

namespace ipa::store::serde {

const char* type_name(const Plist& value) {
    switch (value.type()) {
        case Plist::Type::Bool: return "boolean";
        case Plist::Type::Integer: return "integer";
        case Plist::Type::Real: return "floating point";
        case Plist::Type::String: return "string";
        case Plist::Type::Data: return "byte array";
        case Plist::Type::Date: return "date";
        case Plist::Type::Array: return "sequence";
        case Plist::Type::Dictionary: return "map";
        case Plist::Type::Uid: return "uid";
    }
    return "value";
}

void invalid_type(const char* found, const char* expected) {
    bail(ipa::fmt("invalid type: {}, expected {}", found, expected));
}

const Plist::Dictionary& map(const Plist& value) {
    const auto* dict = value.as_dictionary();
    if (!dict) invalid_type(type_name(value), "a map");
    return *dict;
}

std::string string_field(const Plist& dict, std::string_view key) {
    const Plist* value = dict.get(key);
    if (!value) return {};
    const std::string* text = value->as_string();
    if (!text) invalid_type(type_name(*value), "a string");
    return *text;
}

std::optional<std::string> optional_string_field(const Plist& dict, std::string_view key) {
    const Plist* value = dict.get(key);
    if (!value) return std::nullopt;
    const std::string* text = value->as_string();
    if (!text) invalid_type(type_name(*value), "a string");
    return *text;
}

std::string string_or_int_field(const Plist& dict, std::string_view key) {
    const Plist* value = dict.get(key);
    if (!value) return {};
    if (const std::string* text = value->as_string()) return *text;
    if (auto number = value->as_integer()) return std::to_string(*number);
    bail("data did not match any variant of untagged enum StringOrInt");
}

int64_t i64_field(const Plist& dict, std::string_view key) {
    const Plist* value = dict.get(key);
    if (!value) return 0;
    auto number = value->as_integer();
    if (!number) invalid_type(type_name(*value), "i64");
    return *number;
}

const char* type_name(const Json& value) {
    switch (value.type()) {
        case Json::Type::Null: return "null";
        case Json::Type::Bool: return "boolean";
        case Json::Type::Int:
        case Json::Type::UInt: return "integer";
        case Json::Type::Double: return "floating point";
        case Json::Type::String: return "string";
        case Json::Type::Array: return "sequence";
        case Json::Type::Object: return "map";
    }
    return "value";
}

const Json::Object& object(const Json& value) {
    const auto* object = value.as_object();
    if (!object) invalid_type(type_name(value), "a map");
    return *object;
}

namespace {
const Json* present(const Json& object, std::string_view key) {
    const Json* value = object.get(key);
    if (!value || value->is_null()) return nullptr;
    return value;
}
}  // namespace

std::string json_string(const Json& object, std::string_view key) {
    const Json* value = present(object, key);
    if (!value) return {};
    const std::string* text = value->as_string();
    if (!text) invalid_type(type_name(*value), "a string");
    return *text;
}

int64_t json_i64(const Json& object, std::string_view key) {
    const Json* value = present(object, key);
    if (!value) return 0;
    if (!value->is_integer()) invalid_type(type_name(*value), "i64");
    auto number = value->as_i64();
    if (!number) bail("invalid value: integer, expected i64");
    return *number;
}

uint64_t json_u64(const Json& object, std::string_view key) {
    const Json* value = present(object, key);
    if (!value) return 0;
    if (!value->is_integer()) invalid_type(type_name(*value), "usize");
    auto number = value->as_u64();
    if (!number) bail("invalid value: integer, expected usize");
    return *number;
}

double json_f64(const Json& object, std::string_view key) {
    const Json* value = present(object, key);
    if (!value) return 0;
    auto number = value->as_f64();
    if (!number || !value->is_number()) invalid_type(type_name(*value), "f64");
    return *number;
}

const Json& required(const Json& object, std::string_view key) {
    const Json* value = object.get(key);
    if (!value) bail(ipa::fmt("missing field `{}`", key));
    return *value;
}

std::string required_string(const Json& object, std::string_view key) {
    const Json& value = required(object, key);
    const std::string* text = value.as_string();
    if (!text) invalid_type(type_name(value), "a string");
    return *text;
}

uint64_t required_u64(const Json& object, std::string_view key) {
    const Json& value = required(object, key);
    if (!value.is_integer()) invalid_type(type_name(value), "u64");
    auto number = value.as_u64();
    if (!number) bail("invalid value: integer, expected u64");
    return *number;
}

bool required_bool(const Json& object, std::string_view key) {
    const Json& value = required(object, key);
    auto flag = value.as_bool();
    if (!flag) invalid_type(type_name(value), "a boolean");
    return *flag;
}

}  // namespace ipa::store::serde

namespace ipa::store {

namespace {

// Decodes one UTF-8 scalar at `pos` (input assumed valid); returns length.
size_t decode_utf8(std::string_view text, size_t pos, uint32_t& code) {
    auto byte = uint8_t(text[pos]);
    size_t length = byte < 0x80 ? 1 : byte < 0xe0 ? 2 : byte < 0xf0 ? 3 : 4;
    if (pos + length > text.size()) length = 1;
    if (length == 1) {
        code = byte;
        return 1;
    }
    code = byte & (0x7f >> length);
    for (size_t i = 1; i < length; ++i) code = code << 6 | (uint8_t(text[pos + i]) & 0x3f);
    return length;
}

bool unicode_whitespace(uint32_t code) {
    return (code >= 0x09 && code <= 0x0d) || code == 0x20 || code == 0x85 || code == 0xa0 ||
           code == 0x1680 || (code >= 0x2000 && code <= 0x200a) || code == 0x2028 || code == 0x2029 ||
           code == 0x202f || code == 0x205f || code == 0x3000;
}

}  // namespace

std::string rust_debug_str(std::string_view text) {
    std::string out = "\"";
    for (size_t pos = 0; pos < text.size();) {
        uint32_t code = 0;
        size_t length = decode_utf8(text, pos, code);
        switch (code) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case 0: out += "\\0"; break;
            default:
                if (code < 0x20 || code == 0x7f || (code >= 0x80 && code < 0xa0)) {
                    out += ipa::fmt("\\u{{{:x}}}", code);
                } else {
                    out.append(text.substr(pos, length));
                }
        }
        pos += length;
    }
    out += '"';
    return out;
}

bool valid_header_value(std::string_view value) {
    for (char c : value) {
        auto byte = uint8_t(c);
        if (!((byte >= 0x20 && byte != 0x7f) || byte == '\t')) return false;
    }
    return true;
}

std::string guid_for(const std::array<uint8_t, 6>& hardware_id) {
    std::string guid;
    for (uint8_t byte : hardware_id) guid += ipa::fmt("{:02X}", byte);
    return guid;
}

std::string_view trim_unicode(std::string_view text) {
    size_t start = 0;
    while (start < text.size()) {
        uint32_t code = 0;
        size_t length = decode_utf8(text, start, code);
        if (!unicode_whitespace(code)) break;
        start += length;
    }
    size_t end = text.size();
    while (end > start) {
        size_t begin = end - 1;
        while (begin > start && (uint8_t(text[begin]) & 0xc0) == 0x80) --begin;
        uint32_t code = 0;
        decode_utf8(text, begin, code);
        if (!unicode_whitespace(code)) break;
        end = begin;
    }
    return text.substr(start, end - start);
}

std::string collapse_whitespace(std::string_view text) {
    std::string out;
    bool pending_space = false;
    for (size_t pos = 0; pos < text.size();) {
        uint32_t code = 0;
        size_t length = decode_utf8(text, pos, code);
        if (unicode_whitespace(code)) {
            pending_space = !out.empty();
        } else {
            if (pending_space) out += ' ';
            pending_space = false;
            out.append(text.substr(pos, length));
        }
        pos += length;
    }
    return out;
}

size_t utf8_char_count(std::string_view text) {
    size_t count = 0;
    for (char c : text) {
        if ((uint8_t(c) & 0xc0) != 0x80) ++count;
    }
    return count;
}

std::optional<uint64_t> parse_rust_u64(std::string_view text) {
    if (text.starts_with('+')) text.remove_prefix(1);
    if (!str::all_digits(text)) return std::nullopt;
    return str::parse_u64(text);
}

uint64_t require_u64(std::string_view text, const char* context) {
    auto value = parse_rust_u64(text);
    if (!value) {
        Error error(text.empty() ? "cannot parse integer from empty string" : "invalid digit found in string");
        throw error.context(context);
    }
    return *value;
}

}  // namespace ipa::store
