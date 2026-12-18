// core/plist: differential tests against the plist crate 1.10.3.
//
// tests/data/core/plist/*.json were produced by the scratch generator in
// tests/data/core/plist/generator (cargo run --offline -- gen <dir>). Each case holds
// an input (base64), the result of plist::from_bytes::<Value> (a canonical dump or
// the error text), Value::from_reader_xml's error when it differs, and the bytes of
// plist::to_writer_xml / plist::to_writer_binary for the parsed value.
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>

#include "core/bytes.h"
#include "core/error.h"
#include "core/json.h"
#include "core/plist.h"
#include "tests/test.h"

using namespace ipa;

namespace {

std::string dump_lines(const Plist& value, size_t depth, std::string& out) {
    std::string pad(depth * 2, ' ');
    auto line = [&](const std::string& text) {
        if (!out.empty()) out += '\n';
        out += pad + text;
    };
    switch (value.type()) {
        case Plist::Type::Dictionary:
            line(std::format("dict {}", value.as_dictionary()->size()));
            for (const auto& [key, item] : *value.as_dictionary()) {
                out += '\n' + pad + "  key " + json_quote(key);
                dump_lines(item, depth + 1, out);
            }
            break;
        case Plist::Type::Array:
            line(std::format("array {}", value.as_array()->size()));
            for (const auto& item : *value.as_array()) dump_lines(item, depth + 1, out);
            break;
        case Plist::Type::String: line("string " + json_quote(*value.as_string())); break;
        case Plist::Type::Integer: line(std::format("int {}", *value.as_integer())); break;
        case Plist::Type::Real: line(std::format("real {:016x}", std::bit_cast<uint64_t>(*value.as_real()))); break;
        case Plist::Type::Bool: line(*value.as_bool() ? "bool true" : "bool false"); break;
        case Plist::Type::Data: line("data " + hex_lower(*value.as_data())); break;
        case Plist::Type::Date:
            line(std::format("date {} {:016x}", value.to_json().str(),
                             std::bit_cast<uint64_t>(value.as_date()->seconds_since_2001)));
            break;
        case Plist::Type::Uid: line(std::format("uid {}", *value.to_json().as_u64())); break;
    }
    return out;
}

std::string dump(const Plist& value) {
    std::string out;
    dump_lines(value, 0, out);
    return out;
}

Json load_manifest(const std::string& name) {
    std::ifstream in(test::data_path("core/plist/" + name), std::ios::binary);
    if (!in) throw test::Failure{"missing fixture core/plist/" + name};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return Json::parse(text);
}

Bytes field_bytes(const Json& item, std::string_view key) { return base64_decode(item[key].str()); }

std::string strip_date_text(const std::string& dump_text) {
    std::string out;
    size_t pos = 0;
    while (pos < dump_text.size()) {
        size_t end = dump_text.find('\n', pos);
        if (end == std::string::npos) end = dump_text.size();
        std::string line = dump_text.substr(pos, end - pos);
        size_t date = line.find("date ");
        if (date != std::string::npos && line.find_first_not_of(' ') == date) {
            line = line.substr(0, date) + "date " + line.substr(line.rfind(' ') + 1);
        }
        out += line + "\n";
        pos = end + 1;
    }
    return out;
}

std::string kind_of(std::string_view message) {
    size_t paren = message.find(" (offset");
    return std::string(message.substr(0, paren));
}

struct Stats {
    int cases = 0;
    int ok = 0;
    int errors = 0;
    int skipped = 0;
    std::vector<std::string> failures;
    std::vector<std::string> kind_mismatches;
};

// Checks one manifest case. Exact checks: success/failure, value dump, XML and
// binary output bytes, round trip of our own outputs. Error kinds are compared too.
void check_case(const Json& item, Stats& stats) {
    ++stats.cases;
    std::string name = item["name"].str();
    Bytes input = field_bytes(item, "input");
    bool rust_ok = item["ok"].boolean();
    if (item["ascii_fallback"].boolean()) {
        // Only the crate's OpenStep fallback accepted this input: we reject it.
        ++stats.skipped;
        try {
            Plist::parse(input);
            stats.failures.push_back(name + ": expected rejection (ASCII plist fallback not ported)");
        } catch (const Error&) {
        }
        return;
    }
    if (item["big_unsigned"].boolean()) {
        // Integers above i64::MAX keep only their bit pattern (Plist stores int64_t).
        ++stats.skipped;
        try {
            Plist::parse(input);
        } catch (const Error& error) {
            stats.failures.push_back(name + ": unexpected error " + error.full());
        }
        return;
    }
    std::optional<Plist> parsed;
    std::string error_text;
    try {
        parsed = Plist::parse(input);
    } catch (const Error& error) {
        error_text = error.full();
    }
    if (!rust_ok) {
        ++stats.errors;
        if (parsed) {
            stats.failures.push_back(name + ": parsed but the crate failed with " + item["error"].str() +
                                     "\n    got: " + dump(*parsed));
            return;
        }
        // from_bytes reports the magic-probe I/O error for inputs under 8 bytes and
        // otherwise the XML reader's error (not the ASCII fallback's).
        std::string expected = input.size() >= 8 && item.contains("xml_parse_error") ? item["xml_parse_error"].str()
                                                                                      : item["error"].str();
        if (kind_of(expected) != kind_of(error_text)) {
            stats.kind_mismatches.push_back(name + ": crate '" + expected + "' vs ours '" + error_text + "'");
        }
        if (item.contains("xml_parse_dump")) {
            // Shorter than the 8-byte magic probe: from_bytes fails, the XML reader parses it.
            try {
                Plist direct = Plist::parse_xml(input);
                if (dump(direct) != item["xml_parse_dump"].str()) {
                    stats.failures.push_back(name + ": parse_xml dump mismatch");
                }
            } catch (const Error& error) {
                stats.failures.push_back(name + ": parse_xml failed: " + error.full());
            }
        }
        return;
    }
    if (!parsed) {
        stats.failures.push_back(name + ": crate parsed it, we failed with " + error_text);
        return;
    }
    ++stats.ok;
    std::string expected_dump = item["dump"].str();
    std::string actual_dump = dump(*parsed);
    bool date_precision = false;
    if (actual_dump != expected_dump) {
        if (strip_date_text(actual_dump) == strip_date_text(expected_dump)) {
            // Same f64 seconds, but the crate keeps nanoseconds the f64 cannot hold
            // (e.g. a leap second parsed as 23:59:59.999999999).
            date_precision = true;
            ++stats.skipped;
        } else {
            stats.failures.push_back(name + ": dump mismatch\n--- expected\n" + expected_dump +
                                     "\n--- actual\n" + actual_dump);
            return;
        }
    }
    if (date_precision) {
        // XML output differs only in the date text; the binary output must still match.
    } else if (item.contains("xml")) {
        Bytes expected = field_bytes(item, "xml");
        try {
            Bytes xml = parsed->to_xml();
            if (xml != expected) {
                stats.failures.push_back(name + ": to_xml mismatch\n--- expected\n" + to_string(expected) +
                                         "\n--- actual\n" + to_string(xml));
            } else if (Plist::parse(xml).to_xml() != xml) {
                stats.failures.push_back(name + ": XML round trip is not stable");
            }
        } catch (const Error& error) {
            stats.failures.push_back(name + ": to_xml failed: " + error.full());
        }
    } else {
        try {
            parsed->to_xml();
            stats.failures.push_back(name + ": to_xml should fail with " + item["xml_error"].str());
        } catch (const Error& error) {
            if (error.full() != item["xml_error"].str()) {
                stats.failures.push_back(name + ": to_xml error '" + error.full() + "'");
            }
        }
    }
    Bytes expected_binary = field_bytes(item, "binary");
    Bytes binary = parsed->to_binary();
    if (binary != expected_binary) {
        stats.failures.push_back(name + ": to_binary mismatch\n  expected " + hex_lower(expected_binary) +
                                 "\n  actual   " + hex_lower(binary));
    } else if (std::string reparsed = dump(Plist::parse(binary));
               date_precision ? strip_date_text(reparsed) != strip_date_text(expected_dump) : reparsed != expected_dump) {
        stats.failures.push_back(name + ": binary round trip changed the value");
    }
}

void run_manifest(const std::string& file, bool strict_kinds) {
    Json cases = load_manifest(file);
    Stats stats;
    for (const auto& item : *cases.as_array()) check_case(item, stats);
    std::printf("     %s: %d cases (%d parsed, %d errors, %d known deviations), %zu error-kind differences\n",
                file.c_str(), stats.cases, stats.ok, stats.errors, stats.skipped, stats.kind_mismatches.size());
    for (const auto& mismatch : stats.kind_mismatches) std::printf("       kind: %s\n", mismatch.c_str());
    if (!stats.failures.empty()) {
        std::string message = std::format("{} of {} cases in {} differ:\n", stats.failures.size(), stats.cases, file);
        for (size_t i = 0; i < stats.failures.size() && i < 15; ++i) message += "  " + stats.failures[i] + "\n";
        throw test::Failure{message};
    }
    if (strict_kinds && !stats.kind_mismatches.empty()) {
        throw test::Failure{std::format("{} error kinds differ in {}", stats.kind_mismatches.size(), file)};
    }
}

Plist parse_text(std::string_view text) { return Plist::parse(view(text)); }

std::string xml_text(const Plist& value) { return to_string(value.to_xml()); }

constexpr std::string_view kHead =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
    "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n<plist version=\"1.0\">\n";

}  // namespace

TEST(plist_xml_cases_match_crate) { run_manifest("xml_cases.json", true); }
TEST(plist_binary_cases_match_crate) { run_manifest("binary_cases.json", true); }
TEST(plist_random_values_match_crate) { run_manifest("random_cases.json", true); }
TEST(plist_mutation_fuzz_matches_crate) { run_manifest("fuzz_cases.json", false); }

TEST(plist_json_bridge_matches_crate) {
    Json cases = load_manifest("json_cases.json");
    for (const auto& item : *cases.as_array()) {
        std::string name = item["name"].str();
        Plist value = Plist::from_json(Json::parse(item["json"].str()));
        if (item.contains("dump") && item["dump"].str().find("18446744073709551615") == std::string::npos) {
            if (dump(value) != item["dump"].str()) {
                throw test::Failure{name + ": dump\n" + item["dump"].str() + "\n--- ours\n" + dump(value)};
            }
            CHECK_EQ(to_string(value.to_xml()), to_string(field_bytes(item, "xml")));
            CHECK_EQ(hex_lower(value.to_binary()), hex_lower(field_bytes(item, "binary")));
        }
    }
}

TEST(plist_large_array_uses_wide_refs) {
    // 70,000 unique integers: 4-byte object references and offsets.
    Plist::Array items;
    for (int64_t i = 0; i < 70'000; ++i) items.emplace_back(i * 3);
    Bytes binary = Plist(std::move(items)).to_binary();
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (uint8_t b : binary) {
        hash ^= b;
        hash *= 0x100000001b3ULL;
    }
    std::ifstream in(test::data_path("core/plist/large_array.digest"));
    std::string expected;
    std::getline(in, expected);
    CHECK_EQ(std::format("{} {:016x}", binary.size(), hash), expected);
    Plist back = Plist::parse(binary);
    CHECK_EQ(back.as_array()->size(), size_t(70'000));
    CHECK_EQ(int64_t(*(*back.as_array())[69'999].as_integer()), int64_t(209'997));
    CHECK_EQ(int(binary[binary.size() - 26]), 4);  // offset size
    CHECK_EQ(int(binary[binary.size() - 25]), 4);  // reference size
}

TEST(plist_large_data_and_strings_round_trip) {
    Bytes big(70'000);
    for (size_t i = 0; i < big.size(); ++i) big[i] = uint8_t(i * 31);
    Plist::Dictionary dict;
    dict.emplace_back("data", Plist(big));
    dict.emplace_back("text", Plist(std::string(70'000, 'x')));
    dict.emplace_back("invalid", Plist(std::string(40'000, '\xc3')));  // invalid UTF-8: written lossily
    Plist value(std::move(dict));
    Bytes binary = value.to_binary();
    Plist back = Plist::parse(binary);
    CHECK(*back.get("data")->as_data() == big);
    CHECK_EQ(back.get("text")->as_string()->size(), size_t(70'000));
    CHECK_EQ(back.get("invalid")->as_string()->substr(0, 3), std::string("\xEF\xBF\xBD"));
    // 4-byte length marker (0x12) for the 70,000-byte data object.
    CHECK(to_string(binary).find(std::string("\x4f\x12\x00\x01\x11\x70", 6)) != std::string::npos);
    Plist data_only(Plist::Dictionary{{"data", Plist(big)}});
    CHECK(*Plist::parse(data_only.to_xml()).get("data")->as_data() == big);
}

TEST(plist_xml_writer_layout) {
    Plist::Dictionary dict;
    dict.emplace_back("Author", Plist("William Shakespeare"));
    dict.emplace_back("Lines", Plist(Plist::Array{Plist("It is a tale"), Plist(Bytes{0, 1, 2})}));
    dict.emplace_back("Empty", Plist(Plist::Array{}));
    dict.emplace_back("EmptyDict", Plist::dictionary());
    dict.emplace_back("EmptyData", Plist(Bytes{}));
    dict.emplace_back("Height", Plist(1.6));
    dict.emplace_back("Big", Plist(1e21));
    dict.emplace_back("Small", Plist(1e-7));
    dict.emplace_back("Comment", Plist("2 < 3 & 'q' \"d\"\r\n"));
    dict.emplace_back("Birthdate", Plist(Plist::Date{-619'446'474.0}));
    dict.emplace_back("IsTrue", Plist(true));
    std::string expected = std::string(kHead) +
                           "<dict>\n"
                           "\t<key>Author</key>\n"
                           "\t<string>William Shakespeare</string>\n"
                           "\t<key>Lines</key>\n"
                           "\t<array>\n"
                           "\t\t<string>It is a tale</string>\n"
                           "\t\t<data>\n"
                           "\t\tAAEC\n"
                           "\t\t</data>\n"
                           "\t</array>\n"
                           "\t<key>Empty</key>\n"
                           "\t<array/>\n"
                           "\t<key>EmptyDict</key>\n"
                           "\t<dict/>\n"
                           "\t<key>EmptyData</key>\n"
                           "\t<data>\n"
                           "\t</data>\n"
                           "\t<key>Height</key>\n"
                           "\t<real>1.6</real>\n"
                           "\t<key>Big</key>\n"
                           "\t<real>1000000000000000000000</real>\n"
                           "\t<key>Small</key>\n"
                           "\t<real>0.0000001</real>\n"
                           "\t<key>Comment</key>\n"
                           "\t<string>2 &lt; 3 &amp; &apos;q&apos; &quot;d&quot;&#13;\n</string>\n"
                           "\t<key>Birthdate</key>\n"
                           "\t<date>1981-05-16T11:32:06Z</date>\n"
                           "\t<key>IsTrue</key>\n"
                           "\t<true/>\n"
                           "</dict>\n"
                           "</plist>";
    CHECK_EQ(xml_text(Plist(std::move(dict))), expected);
    CHECK_EQ(xml_text(Plist("root")), std::string(kHead) + "<string>root</string>\n</plist>");
    CHECK_EQ(xml_text(Plist(Plist::Array{})), std::string(kHead) + "<array/>\n</plist>");
    CHECK_THROWS(Plist(Plist::Uid{1}).to_xml());
}

TEST(plist_accessors_and_dictionary_semantics) {
    Plist value = Plist::dictionary();
    value.set("a", Plist(1));
    value.set("b", Plist("two"));
    value.set("c", Plist(3.5));
    value.set("d", Plist(Bytes{1}));
    value.set("a", Plist(10));  // replaced in place
    CHECK_EQ(value.as_dictionary()->front().first, std::string("a"));
    CHECK_EQ(int64_t(*value.get("a")->as_integer()), int64_t(10));
    CHECK_EQ(value.string_or_int("a"), std::string("10"));
    CHECK_EQ(value.string_or_int("b"), std::string("two"));
    CHECK_EQ(value.string_or_int("c"), std::string(""));
    CHECK_EQ(value.string_or_int("missing"), std::string(""));
    CHECK_EQ(double(*value.get("a")->as_real()), 10.0);
    CHECK(!value.get("b")->as_real());
    CHECK(!Plist(-1).as_unsigned());
    CHECK_EQ(uint64_t(*Plist(int64_t(5)).as_unsigned()), uint64_t(5));
    // swap_remove: "d" moves into the removed slot of "a".
    CHECK(value.remove("a"));
    CHECK(!value.remove("a"));
    std::vector<std::string> keys;
    for (const auto& [key, item] : *value.as_dictionary()) keys.push_back(key);
    CHECK(keys == (std::vector<std::string>{"d", "b", "c"}));
    // Dictionary equality ignores order (IndexMap ==).
    Plist other = Plist::dictionary();
    other.set("c", Plist(3.5));
    other.set("b", Plist("two"));
    other.set("d", Plist(Bytes{1}));
    CHECK(value == other);
    other.set("d", Plist(Bytes{2}));
    CHECK(!(value == other));
    CHECK(Plist().type() == Plist::Type::String);
    CHECK(!Plist(1).get("x"));
    Plist promoted(5);
    promoted.set("k", Plist(true));
    CHECK(promoted.type() == Plist::Type::Dictionary);
}

TEST(plist_json_bridge_semantics) {
    Json json = Json::parse(R"({"z":1,"a":{"y":null,"b":[true,2.5,-3,"s"]},"m":18446744073709551615})");
    Plist value = Plist::from_json(json);
    std::vector<std::string> keys;
    for (const auto& [key, item] : *value.as_dictionary()) keys.push_back(key);
    CHECK(keys == (std::vector<std::string>{"a", "m", "z"}));  // BTreeMap order
    CHECK_EQ(*value.get("a")->get("y")->as_string(), std::string(""));  // null -> ""
    CHECK_EQ(double(*value.get("a")->get("b")->as_array()->at(1).as_real()), 2.5);
    Plist mixed = Plist::dictionary();
    mixed.set("data", Plist(Bytes{0, 1, 2, 0xff}));
    mixed.set("date", Plist(Plist::Date{736'214'400.0}));
    mixed.set("uid", Plist(Plist::Uid{7}));
    mixed.set("int", Plist(-5));
    mixed.set("list", Plist(Plist::Array{Plist(true), Plist(0.5)}));
    CHECK_EQ(mixed.to_json().dump(),
             std::string(R"({"data":"AAEC/w==","date":"2024-05-01T00:00:00Z","uid":7,"int":-5,"list":[true,0.5]})"));
}

TEST(plist_uid_binary_round_trip) {
    Plist::Array uids;
    for (uint64_t u : {0ULL, 255ULL, 256ULL, 65536ULL, 4294967296ULL}) uids.emplace_back(Plist::Uid{u});
    Plist back = Plist::parse(Plist(uids).to_binary());
    CHECK(back == Plist(uids));
    CHECK_EQ(uint64_t(*back.as_array()->at(4).to_json().as_u64()), uint64_t(4294967296ULL));
}

TEST(plist_dates_normalise_like_system_time) {
    // Binary dates round to whole nanoseconds; re-serialising is stable.
    uint64_t state = 0x243f6a8885a308d3ULL;
    for (int i = 0; i < 20'000; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        double seconds = double(int64_t(state % 8'000'000'000ULL) - 3'000'000'000LL) +
                         double(state >> 40 & 0xfffff) / double(1 << 20);
        Plist once = Plist::parse(Plist(Plist::Date{seconds}).to_binary());
        Plist twice = Plist::parse(once.to_binary());
        CHECK(once == twice);
        CHECK_EQ(xml_text(once), xml_text(twice));
    }
    CHECK_EQ(Plist(Plist::Date{-0.0}).to_json().str(), std::string("2001-01-01T00:00:00Z"));
    CHECK_EQ(Plist(Plist::Date{0.5}).to_json().str(), std::string("2001-01-01T00:00:00.5Z"));
    CHECK_THROWS(Plist(Plist::Date{std::nan("")}).to_binary());
    CHECK_THROWS(Plist(Plist::Date{1e12}).to_xml());
    // OffsetDateTime::to_offset panics in Rust when UTC leaves year 9999; we reject.
    CHECK_THROWS(parse_text(std::string(kHead) + "<date>9999-12-31T23:59:59-01:00</date></plist>"));
    // Year -1 parses, but RFC 3339 cannot format it (the crate's to_xml_format panics).
    Plist negative_year = parse_text(std::string(kHead) + "<date>0000-01-01T00:00:00+01:00</date></plist>");
    CHECK_THROWS(negative_year.to_xml());
    CHECK(Plist::parse(negative_year.to_binary()) == negative_year);
}

TEST(plist_known_deviation_big_unsigned_integers) {
    // plist::Integer spans i64 and u64; Plist stores int64_t, so u64 values above
    // i64::MAX keep their bit pattern and serialize as negative numbers.
    Plist value = parse_text(std::string(kHead) + "<integer>18446744073709551615</integer></plist>");
    CHECK_EQ(int64_t(*value.as_integer()), int64_t(-1));
    CHECK(!value.as_unsigned());
    CHECK_EQ(int64_t(*Plist(uint64_t(1) << 63).as_integer()), std::numeric_limits<int64_t>::min());
}

TEST(plist_rejects_hostile_nesting_and_fanout) {
    std::string deep = std::string(kHead);
    for (int i = 0; i < 600; ++i) deep += "<array>";
    for (int i = 0; i < 600; ++i) deep += "</array>";
    deep += "</plist>";
    CHECK_THROWS(parse_text(deep));
    // Binary DAG: 40 arrays each referencing the next one twice (2^40 nodes).
    Bytes data = to_bytes("bplist00");
    std::vector<uint64_t> offsets;
    for (int i = 0; i < 40; ++i) {
        offsets.push_back(data.size());
        data.insert(data.end(), {0xa2, uint8_t(i + 1), uint8_t(i + 1)});
    }
    offsets.push_back(data.size());
    data.push_back(0x09);
    uint64_t table = data.size();
    for (uint64_t offset : offsets) data.push_back(uint8_t(offset));
    uint8_t trailer[32] = {};
    trailer[6] = 1;
    trailer[7] = 1;
    store_be64(trailer + 8, offsets.size());
    store_be64(trailer + 24, table);
    data.insert(data.end(), trailer, trailer + 32);
    CHECK_THROWS(Plist::parse(data));
}

TEST(plist_parse_entry_points) {
    CHECK_THROWS(Plist::parse(view(std::string_view("<true/>"))));  // < 8 bytes (magic probe)
    CHECK(*Plist::parse_xml(view(std::string_view("<true/>"))).as_bool());
    CHECK_THROWS(Plist::parse_binary(view(std::string_view("<plist><true/></plist>"))));
    Plist value = parse_text("<plist><dict><key>k</key><string>v</string></dict></plist>");
    CHECK_EQ(*value.get("k")->as_string(), std::string("v"));
}

TEST(plist_binary_outputs_pass_plutil) {
    // Apple's plutil must accept our binary output and read back the same values.
    if (!std::filesystem::exists("/usr/bin/plutil")) return;
    Json cases = load_manifest("random_cases.json");
    std::string dir = test::temp_dir();
    int checked = 0;
    for (const auto& item : *cases.as_array()) {
        if (!item["ok"].boolean() || item["big_unsigned"].boolean()) continue;
        // CoreFoundation only reads UIDs of up to 4 bytes; the crate writes 8-byte
        // UIDs above u32::MAX (our output is byte-identical to the crate's).
        if (item["dump"].str().find("uid ") != std::string::npos) continue;
        Plist value = Plist::parse(field_bytes(item, "input"));
        std::string path = dir + "/" + item["name"].str() + ".plist";
        Bytes binary = value.to_binary();
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(binary.data()),
                                                     std::streamsize(binary.size()));
        std::string xml_path = path + ".xml";
        std::string command = "/usr/bin/plutil -convert xml1 -o '" + xml_path + "' '" + path + "' >/dev/null 2>&1";
        if (std::system(command.c_str()) != 0) throw test::Failure{"plutil rejected " + path};
        std::ifstream in(xml_path, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        // plutil writes NaN/inf reals and fractional dates differently; compare values.
        Plist reread = Plist::parse(view(text));
        bool has_float = item["dump"].str().find("real ") != std::string::npos ||
                         item["dump"].str().find("date ") != std::string::npos;
        if (!has_float && !(reread == value)) {
            throw test::Failure{"plutil read back a different value for " + item["name"].str() + ":\n" +
                                dump(reread) + "\n--- ours\n" + dump(value)};
        }
        ++checked;
    }
    CHECK(checked > 20);
}
