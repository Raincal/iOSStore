// core/json: serde_json 1.0.154 (preserve_order) differential tests.
//
// tests/data/core/json_cases.tsv was produced by a scratch Rust crate
// (serde_json::from_slice / to_string / to_string_pretty / sort_all_objects):
//   parse\t<hex input>\t<hex compact>\t<hex pretty>\t<hex sorted compact>
//   error\t<hex input>\t<hex serde_json error message>
//   float\t<hex f64 bits>\t<hex serde_json::to_string(&f64)>
//   numparse\t<hex number literal>\t<hex to_string(from_str::<Value>(literal))>
#include <bit>
#include <utility>
#include <cmath>
#include <fstream>

#include "core/bytes.h"
#include "core/error.h"
#include "core/json.h"
#include "core/strings.h"
#include "tests/test.h"

using namespace ipa;

namespace {

struct Row {
    std::vector<std::string> fields;
};

std::vector<Row> load_cases() {
    std::ifstream in(ipa::test::data_path("core/json_cases.tsv"));
    if (!in) throw ipa::test::Failure{"missing core/json_cases.tsv"};
    std::vector<Row> rows;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        rows.push_back({str::split(line, '\t')});
    }
    return rows;
}

std::string unhex(const std::string& text) { return to_string(from_hex(text)); }

}  // namespace

TEST(json_differential_parse_and_dump) {
    int parsed = 0, errors = 0, messages = 0;
    for (const auto& row : load_cases()) {
        const auto& f = row.fields;
        if (f[0] == "parse") {
            std::string input = unhex(f[1]);
            Json value;
            try {
                value = Json::parse(input);
            } catch (const Error& error) {
                throw ipa::test::Failure{std::format("parse failed for {}: {}", json_quote(input), error.full())};
            }
            CHECK_EQ(value.dump(), unhex(f[2]));
            CHECK_EQ(value.dump_pretty(), unhex(f[3]));
            Json sorted = value;
            sorted.sort_all_objects();
            CHECK_EQ(sorted.dump(), unhex(f[4]));
            // Round trip through our own serializer.
            CHECK(Json::parse(value.dump()) == value);
            CHECK(Json::parse(value.dump_pretty()) == value);
            ++parsed;
        } else if (f[0] == "error") {
            std::string input = unhex(f[1]);
            std::string expected = "invalid JSON: " + unhex(f[2]);
            try {
                Json value = Json::parse(input);
                throw ipa::test::Failure{std::format("expected error for {}, got {}", json_quote(input), value.dump())};
            } catch (const Error& error) {
                CHECK_EQ(error.message(), expected);
                ++messages;

            }
            ++errors;
        }
    }
    CHECK(parsed > 60);
    CHECK(errors > 100);
    CHECK_EQ(messages, errors);
}

TEST(json_differential_float_formatting) {
    int count = 0;
    for (const auto& row : load_cases()) {
        const auto& f = row.fields;
        if (f[0] != "float") continue;
        uint64_t bits = std::stoull(f[1], nullptr, 16);
        double value = std::bit_cast<double>(bits);
        std::string expected = unhex(f[2]);
        CHECK_EQ(Json(value).dump(), expected);
        ++count;
    }
    CHECK(count > 2500);
}

// serde_json (without float_roundtrip) parses numbers with its own u64
// significand * POW10 algorithm; values must match it bit for bit.
TEST(json_differential_number_parsing) {
    int count = 0;
    for (const auto& row : load_cases()) {
        const auto& f = row.fields;
        if (f[0] != "numparse") continue;
        std::string literal = unhex(f[1]);
        CHECK_EQ(Json::parse(literal).dump(), unhex(f[2]));
        ++count;
    }
    CHECK(count > 4000);
}

TEST(json_object_api_semantics) {
    Json value = Json::object({{"b", 1}, {"a", "x"}, {"b", 2}});
    CHECK_EQ(value.dump(), std::string(R"({"b":2,"a":"x"})"));
    value.set("c", Json::array({1, 2.5, nullptr, true}));
    value.set("b", false);
    CHECK_EQ(value.dump(), std::string(R"({"b":false,"a":"x","c":[1,2.5,null,true]})"));
    CHECK(value.contains("a"));
    CHECK(!value.contains("z"));
    CHECK(std::as_const(value)["z"].is_null());
    CHECK(!value.contains("z"));  // const lookup does not insert
    Json mutable_value;
    mutable_value["k"]["inner"] = 5;
    CHECK_EQ(mutable_value.dump(), std::string(R"({"k":{"inner":5}})"));
    CHECK(value.remove("a"));
    CHECK(!value.remove("a"));
    CHECK_EQ(value.size(), size_t(2));
    CHECK(value["c"][size_t(1)].as_f64() == 2.5);
    CHECK(value["c"][size_t(9)].is_null());
    CHECK_EQ(value["c"].size(), size_t(4));
    Json list;
    list.push(1);
    list.push("two");
    CHECK_EQ(list.dump(), std::string(R"([1,"two"])"));
    CHECK_THROWS(Json(5).set("a", 1));
    CHECK_THROWS(Json("s").push(1));
    CHECK_EQ(Json::object().dump(), std::string("{}"));
    CHECK_EQ(Json::array().dump(), std::string("[]"));
}

TEST(json_typed_accessors) {
    CHECK(Json(5).as_i64() == 5);
    CHECK(Json(5).as_u64() == 5u);
    CHECK(Json(-5).as_u64() == std::nullopt);
    CHECK(Json(uint64_t(UINT64_MAX)).as_i64() == std::nullopt);
    CHECK(Json(uint64_t(UINT64_MAX)).as_u64() == UINT64_MAX);
    CHECK(Json(1.5).as_i64() == std::nullopt);
    CHECK(Json(3).as_f64() == 3.0);
    CHECK(Json("x").as_f64() == std::nullopt);
    CHECK_EQ(Json("x").str(), std::string("x"));
    CHECK_EQ(Json(1).str("fallback"), std::string("fallback"));
    CHECK_EQ(Json("1").i64(7), int64_t(7));
    CHECK(Json(true).boolean());
    CHECK(!Json(1).boolean());
    CHECK(Json(1).is_integer());
    CHECK(Json(1.0).is_number());
    CHECK(!Json(1.0).is_integer());
    // serde_json Number equality: ints by value, floats never equal ints.
    CHECK(Json(1) == Json(1u));
    CHECK(!(Json(1) == Json(1.0)));
    CHECK(Json::parse("18446744073709551615").type() == Json::Type::UInt);
    CHECK(Json::parse("-1").type() == Json::Type::Int);
    CHECK(Json::parse("1e2").type() == Json::Type::Double);
    // Object equality ignores order like IndexMap.
    CHECK(Json::parse(R"({"a":1,"b":2})") == Json::parse(R"({"b":2,"a":1})"));
    CHECK(!(Json::parse(R"({"a":1})") == Json::parse(R"({"a":1,"b":2})")));
}

TEST(json_dump_formats) {
    CHECK_EQ(json_quote("a\"b\\c/\x01\x7f\n\u00e9"), std::string("\"a\\\"b\\\\c/\\u0001\x7f\\n\u00e9\""));
    Json value = Json::parse(R"({"a":[1,{"b":[]},{}],"c":"d"})");
    CHECK_EQ(value.dump_pretty(),
             std::string("{\n  \"a\": [\n    1,\n    {\n      \"b\": []\n    },\n    {}\n  ],\n  \"c\": \"d\"\n}"));
    CHECK_EQ(value.dump_pretty(4), std::string("{\n    \"a\": [\n        1,\n        {\n            \"b\": []\n        },\n"
                                               "        {}\n    ],\n    \"c\": \"d\"\n}"));
    CHECK_EQ(Json(std::nan("")).dump(), std::string("null"));
    CHECK_EQ(Json(INFINITY).dump(), std::string("null"));
    CHECK_EQ(Json(-0.0).dump(), std::string("-0.0"));
    CHECK_EQ(Json(1e21).dump(), std::string("1e+21"));
    CHECK_EQ(Json(0.1).dump(), std::string("0.1"));
    CHECK_EQ(Json(int64_t(INT64_MIN)).dump(), std::string("-9223372036854775808"));
}

TEST(json_rejects_malformed_documents) {
    for (const char* text : {"", "[1,]", "{\"a\":1,}", "01", "1 2", "{a:1}", "[1] //", "\"\\ud800\"", "nan", "\"\x01\""}) {
        CHECK_THROWS(Json::parse(text));
    }
    try {
        Json::parse("[1,]");
        CHECK(false);
    } catch (const Error& error) {
        CHECK(str::contains(error.message(), "invalid JSON: "));
    }
    // Deep nesting is limited like serde_json (128) instead of overflowing the stack.
    std::string deep(100000, '[');
    CHECK_THROWS(Json::parse(deep));
}
