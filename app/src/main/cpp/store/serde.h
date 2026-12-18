// serde-compatible typed decoding helpers and small shared utilities for the
// Store protocol port (typed plist/JSON field rules, Rust Debug strings, GUIDs).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/json.h"
#include "core/plist.h"

namespace ipa::store::serde {

// --- plist (plist crate serde semantics) -----------------------------------
const char* type_name(const Plist& value);
[[noreturn]] void invalid_type(const char* found, const char* expected);
// The value must be a dictionary ("invalid type: X, expected a map").
const Plist::Dictionary& map(const Plist& value);
// #[serde(default)] String field: absent -> "", string -> value, other type -> error.
std::string string_field(const Plist& dict, std::string_view key);
// Option<String>: absent -> nullopt, string -> value, other type -> error.
std::optional<std::string> optional_string_field(const Plist& dict, std::string_view key);
// deserialize_string_or_int: absent -> "", string, signed or unsigned integer.
std::string string_or_int_field(const Plist& dict, std::string_view key);
// #[serde(default)] i64: absent -> 0, integer -> value, other type -> error.
int64_t i64_field(const Plist& dict, std::string_view key);

// --- JSON (serde_json semantics) ---------------------------------------------
const char* type_name(const Json& value);
const Json::Object& object(const Json& value);
// default_on_null helpers: absent or null -> default.
std::string json_string(const Json& object, std::string_view key);
int64_t json_i64(const Json& object, std::string_view key);
uint64_t json_u64(const Json& object, std::string_view key);
double json_f64(const Json& object, std::string_view key);
// Required field (serde without default): absent -> "missing field `key`".
const Json& required(const Json& object, std::string_view key);
std::string required_string(const Json& object, std::string_view key);
uint64_t required_u64(const Json& object, std::string_view key);
bool required_bool(const Json& object, std::string_view key);

}  // namespace ipa::store::serde

namespace ipa::store {

// Rust `{:?}` of a &str: quoted with \", \\, \n, \r, \t, \0 and \u{..} escapes.
std::string rust_debug_str(std::string_view text);
// http::HeaderValue::from_str validity: bytes >= 0x20 except 0x7f, or tab.
bool valid_header_value(std::string_view value);
// Upper-case hex Store GUID for a hardware id.
std::string guid_for(const std::array<uint8_t, 6>& hardware_id);
// Rust str::trim (Unicode White_Space).
std::string_view trim_unicode(std::string_view text);
// Rust split_whitespace().join(" ") (Unicode White_Space).
std::string collapse_whitespace(std::string_view text);
// Number of Unicode scalar values in valid UTF-8 text.
size_t utf8_char_count(std::string_view text);
// Rust u64::from_str: optional leading '+', then ASCII digits only.
std::optional<uint64_t> parse_rust_u64(std::string_view text);
uint64_t require_u64(std::string_view text, const char* context);

}  // namespace ipa::store
