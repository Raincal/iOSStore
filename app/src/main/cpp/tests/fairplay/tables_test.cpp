// Ports of the fairplay_key_tables, fairplay_licenses and fairplay_scinfo unit
// tests against the pinned Go public vectors.
#include <map>

#include "core/crypto.h"
#include "fairplay/fairplay_key_tables.h"
#include "fairplay/fairplay_licenses.h"
#include "fairplay/fairplay_scinfo.h"
#include "tests/fairplay/fixtures.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace {

std::string hash_hex(const std::optional<Sha1Digest>& digest) { return digest ? hex_lower(*digest) : std::string("null"); }
std::string optional_text(const Json& value) { return value.is_string() ? *value.as_string() : std::string("null"); }

std::map<std::string, Bytes> files_of(const Json& object) {
    std::map<std::string, Bytes> files;
    for (const auto& [name, value] : *object.as_object()) files.emplace(name, bytes(value));
    return files;
}

std::vector<MachOSlice> slices_of(const Json& array) {
    std::vector<MachOSlice> slices;
    for (const auto& item : *array.as_array()) {
        MachOSlice slice;
        slice.offset = size_t(number(item["offset"]));
        slice.size = size_t(number(item["size"]));
        slice.layout.cpu_type = uint32_t(number(item["cpu_type"]));
        slice.layout.cpu_subtype = uint32_t(number(item["cpu_subtype"]));
        slice.layout.crypt_offset = size_t(number(item["crypt_offset"]));
        slice.layout.crypt_size = size_t(number(item["crypt_size"]));
        slice.layout.crypt_id = uint32_t(number(item["crypt_id"]));
        slice.layout.signature_offset = size_t(number(item["signature_offset"]));
        slice.layout.signature_size = size_t(number(item["signature_size"]));
        slices.push_back(slice);
    }
    return slices;
}

Trust synthetic_trust(const Json& vectors) {
    return Trust::synthetic(bytes(vectors["authority_modulus"]), bytes(vectors["authority_exponent"]));
}

}  // namespace

TEST(fairplay_key_tables_classes_variants_page_mapping_and_signature_bindings_match_pinned_go) {
    Json vectors = load_vectors("fairplay-key-table-public-vectors.json");
    Trust trust = synthetic_trust(vectors);
    const auto& controls = *vectors["controls"].as_array();
    CHECK_EQ(controls.size(), size_t(39));
    for (const auto& control : controls) {
        std::string name = text(control["name"]);
        auto files = files_of(control["files"]);
        MemberNames names;
        for (const auto& [file, _] : files) names.insert(file);
        std::vector<MachOSlice> slices = slices_of(control["slices"]);
        MemberReader read = [&](const std::string& file) { return SecretBytes(files.at(file)); };
        std::optional<std::pair<std::string, Supf>> result;
        try {
            result = select_key_table("Payload/A.app/A", names, slices, read, trust);
        } catch (const Error&) {
        }
        if (result.has_value() != *control["accepted"].as_bool())
            throw test::Failure{"key-table control disagrees with Go: " + name};
        if (!result) continue;
        const auto& [member, table] = *result;
        CHECK_EQ(member, optional_text(control["member"]));
        CHECK_EQ(uint64_t(table.variant), number(control["variant"]));
        const Json::Array empty;
        const Json::Array& architectures =
            control["architectures"].as_array() ? *control["architectures"].as_array() : empty;
        CHECK_EQ(table.architectures.size(), architectures.size());
        for (size_t i = 0; i < architectures.size(); ++i) {
            const auto& actual = table.architectures[i];
            const auto& expected = architectures[i];
            CHECK_EQ(uint64_t(actual.cpu_type), number(expected["cpu_type"]));
            CHECK_EQ(uint64_t(actual.cpu_subtype), number(expected["cpu_subtype"]));
            CHECK_EQ(uint64_t(actual.records.size()), number(expected["pages"]));
            crypto::Sha256 digest;
            for (const auto& record : actual.records) digest.update(record.data(), record.size());
            CHECK_EQ(hex_lower(digest.finish()), text(expected["records_sha256"]));
            CHECK_EQ(hash_hex(actual.signature_sha1), optional_text(expected["signature_sha1"]));
        }
        CHECK_EQ(hash_hex(table.universal_signature_sha1), optional_text(control["universal_signature_sha1"]));
        Bytes source(size_t(number(control["source_bytes"])), 0);
        const auto& chunks = *control["signature_chunks"].as_array();
        for (const auto& chunk : chunks) {
            Bytes data = bytes(chunk["bytes"]);
            std::copy(data.begin(), data.end(), source.begin() + long(number(chunk["offset"])));
        }
        if (*control["changed_signature"].as_bool()) source[size_t(number(chunks[0]["offset"]))] ^= 1;
        bool binding_ok = true;
        try {
            table.validate_signature_bindings(source, slices);
        } catch (const Error&) {
            binding_ok = false;
        }
        if (binding_ok != *control["binding_accepted"].as_bool())
            throw test::Failure{"signature binding disagrees with Go: " + name};
        if (table.variant == 1 || table.variant == 4) {
            // The test authority must never be accepted at runtime.
            CHECK_THROWS(select_key_table("Payload/A.app/A", names, slices, read, Trust::pinned()));
        }
    }
}

TEST(fairplay_licenses_manifest_relationships_match_pinned_go_controls) {
    Json controls = load_vectors("fairplay-license-associations-public-vectors.json");
    CHECK(controls.as_array()->size() >= 20);
    for (const auto& control : *controls.as_array()) {
        std::string name = text(control["name"]);
        auto entries = files_of(control["entries"]);
        MemberNames names;
        for (const auto& [entry, _] : entries) names.insert(entry);
        MemberReader read = [&](const std::string& entry) {
            auto found = entries.find(entry);
            if (found == entries.end()) bail("missing member");
            return SecretBytes(found->second);
        };
        std::optional<std::map<std::string, std::string>> result;
        try {
            result = license_associations(names, read);
        } catch (const Error&) {
        }
        if (result.has_value() != *control["accepted"].as_bool())
            throw test::Failure{"license association control disagrees with Go: " + name};
        if (!result) continue;
        std::map<std::string, std::string> expected;
        for (const auto& [target, source] : *control["mappings"].as_object()) expected.emplace(target, text(source));
        if (*result != expected) throw test::Failure{"license mappings differ from Go: " + name};
    }
}

TEST(fairplay_licenses_do_not_guess_a_license_from_elsewhere_in_the_archive) {
    MemberNames names = {"Payload/A.app/SC_Info/A.sinf"};
    CHECK_THROWS(image_license("Payload/A.app/PlugIns/B.appex/B", names, {}));
    for (const char* image : {"./Payload/A.app/A", "Payload//A.app/A", "Payload/B/../A.app/A", "/Payload/A.app/A",
                              "Payload\\A.app\\A"}) {
        CHECK_THROWS(adjacent_sinf(image));
    }
    CHECK_EQ(adjacent_sinf("Payload/A.app/A"), std::string("Payload/A.app/SC_Info/A.sinf"));
    CHECK_EQ(adjacent_sinf("A"), std::string("SC_Info/A.sinf"));
}

TEST(fairplay_licenses_clean_slash_path_matches_go_path_clean) {
    const std::pair<const char*, const char*> cases[] = {
        {"", "."},        {"a/b", "a/b"},       {"a//b", "a/b"},   {"a/./b", "a/b"}, {"a/../b", "b"},
        {"../a", "../a"}, {"a/../../b", "../b"}, {"/../a", "/a"},  {"/", "/"},       {"a/b/", "a/b"},
        {"./", "."},      {"a/..", "."},        {"//a//b//", "/a/b"},
    };
    for (const auto& [input, expected] : cases) CHECK_EQ(clean_slash_path(input), std::string(expected));
}

TEST(fairplay_scinfo_signed_keyfile_variants_and_certificate_policy_match_go) {
    Json vectors = load_vectors("fairplay-scinfo-public-vectors.json");
    Trust trust = synthetic_trust(vectors);
    const auto& controls = *vectors["controls"].as_array();
    CHECK_EQ(controls.size(), size_t(16));
    for (const auto& control : controls) {
        uint8_t variant = uint8_t(number(control["variant"]));
        bool supp = variant == 1 || variant == 4;
        Bytes keyfile = bytes(control["keyfile"]);
        auto accepts = [&](const Trust& authority, BytesView data, bool as_supp) {
            try {
                authority.keyfile(data, as_supp);
                return true;
            } catch (const Error&) {
                return false;
            }
        };
        CHECK_EQ(accepts(trust, keyfile, supp), bool(*control["accepted"].as_bool()));
        CHECK(!accepts(Trust::pinned(), keyfile, supp));
        CHECK(!accepts(trust, keyfile, !supp));
        if (*control["accepted"].as_bool()) {
            Bytes changed = keyfile;
            // An authenticated page record is the last byte of the prefix.
            size_t record_end = parse_envelope(changed).prefix.size();
            changed[record_end - 1] ^= 1;
            CHECK(!accepts(trust, changed, supp));
            changed = keyfile;
            changed.back() ^= 1;
            CHECK(!accepts(trust, changed, supp));
            for (size_t length = 0; length < keyfile.size(); ++length)
                CHECK(!accepts(trust, BytesView(keyfile).first(length), supp));
            Bytes trailing = keyfile;
            trailing.push_back(0);
            CHECK(!accepts(trust, trailing, supp));
        }
    }
}

TEST(fairplay_scinfo_malformed_length_fields_are_bounded_and_do_not_panic) {
    for (uint8_t variant : {1, 3, 4, 5}) {
        for (size_t length = 0; length < 64; ++length) {
            Bytes data(length, 0xff);
            if (!data.empty()) data[0] = variant;
            CHECK_THROWS(parse_envelope(data));
        }
    }
}
