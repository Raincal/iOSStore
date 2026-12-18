// Ports of the fairplay_ipa unit tests (synthetic IPAs; model-file license
// source kept for test parity with the Rust suite).
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

#include "core/fs.h"
#include "core/json.h"
#include "core/zip.h"
#include "fairplay/fairplay_ipa.h"
#include "fairplay/fairplay_key_tables.h"
#include "tests/fairplay/builders.h"
#include "tests/fairplay/fixtures.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace {

struct Member {
    std::string name;
    Bytes data;
    zip::FileOptions options = {};
    bool directory = false;
};

void write_zip(const std::string& path, const std::vector<Member>& members) {
    fs::File file = fs::File::create(path);
    zip::Writer writer(file);
    for (const auto& member : members) {
        if (member.directory) {
            writer.add_directory(member.name, member.options);
        } else {
            writer.start_file(member.name, member.options);
            writer.write(member.data);
        }
    }
    writer.finish();
}

Bytes read_member(const std::string& path, std::string_view name) { return zip::Archive::open_file(path).read(name); }

std::pair<Bytes, Bytes> extras(const std::string& path, std::string_view name) {
    zip::Archive archive = zip::Archive::open_file(path);
    size_t index = *archive.find(name);
    return {archive.local_extra(index), archive.entry(index).central_extra};
}

Bytes text_bytes(std::string_view text) { return Bytes(text.begin(), text.end()); }

std::string write_model(const std::string& directory, const Bytes& model, const char* name = "model.bin") {
    std::string path = directory + "/" + name;
    fs::write_file(path, model, 0600);
    return path;
}

IpaDecryptResult decrypt_with_model(const std::string& input, const std::string& output, const std::string& model,
                                    const std::optional<std::string>& report, bool force,
                                    const Trust& trust = Trust::pinned()) {
    return fairplay::detail::decrypt_ipa_trusted(
        input, output, fairplay::detail::LicenseSource{fairplay::detail::LicenseSourceKind::Model, model}, report, force,
        trust);
}

template <typename F>
bool fails(F&& work) {
    try {
        work();
        return false;
    } catch (const Error&) {
        return true;
    }
}

BytesView page_range(const Bytes& image, size_t begin_pages, size_t end_pages) {
    return BytesView(image).subspan(begin_pages * kPage, (end_pages - begin_pages) * kPage);
}

zip::FileOptions extra_options(std::initializer_list<std::tuple<uint16_t, Bytes, bool>> fields) {
    zip::FileOptions options;
    for (const auto& [id, data, central] : fields) {
        Bytes& target = central ? options.central_extra : options.local_extra;
        put_le16(target, id);
        put_le16(target, uint16_t(data.size()));
        append(target, data);
    }
    return options;
}

}  // namespace

TEST(fairplay_ipa_decrypts_with_private_model_and_preserves_other_members) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa",
                report = directory + "/decrypted.json";
    Key16 logical = filled16(0x31);
    auto [model, sinf_bytes] = model_and_sinf(logical);
    std::string model_path = write_model(directory, model, "enrollment.bin");
    auto [encrypted, record, plaintext] = encrypted_fixture(logical);
    zip::FileOptions extra = extra_options({{0xcafe, Bytes{1, 2, 3}, false}, {0xbeef, Bytes{4, 5, 6}, true}});
    write_zip(input, {{"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                      {"Payload/A.app/SC_Info/A.v5.supf", supf_records({record})},
                      {"Payload/A.app/A", encrypted, extra},
                      {"Payload/A.app/Info.plist", text_bytes("unchanged"), extra},
                      {"Payload/A.app/Resources/ignored.SINF", text_bytes("other")}});
    auto original_extras = extras(input, "Payload/A.app/A");
    CHECK(original_extras.first != original_extras.second);
    Bytes input_before = fs::read_file(input);
    IpaDecryptResult result = decrypt_with_model(input, output, model_path, report, false);
    CHECK_EQ(result.encrypted_images, size_t(1));
    CHECK_EQ(result.decrypted_pages, size_t(1));
    Json data = Json::parse(fs::read_text(report));
    CHECK_EQ(text(data["output"]["sha256"]), result.output_sha256);
    CHECK_EQ(text(data["output"]["mode"]), std::string("0600"));
    CHECK(data["output"].get("bytes") == nullptr);
    CHECK_EQ(number(data["encrypted_image_count"]), uint64_t(1));
    CHECK_EQ(number(data["decrypted_page_count"]), uint64_t(1));
    CHECK_EQ(text(data["provider"]), std::string("current-sinf-whitebox-direct-v1"));
    CHECK_EQ(text(data["oracle"]["request_selector"]), std::string("00000007:00000009"));
    CHECK_EQ(number(data["oracle"]["model_version"]), uint64_t(1));
    CHECK_EQ(text(data["oracle"]["state_origin"]), std::string("external-enrollment-model"));
    CHECK(data["plaintext_verified"] == Json(false));
    CHECK(data["signature_verified"] == Json(false));
    CHECK_EQ(data["images"].as_array()->size(), size_t(1));
    const Json& image = data["images"][size_t(0)];
    CHECK_EQ(text(image["architecture"]), std::string("arm64e"));
    CHECK_EQ(number(image["cryptoff"]), uint64_t(4096));
    CHECK_EQ(number(image["cryptsize"]), uint64_t(4096));
    CHECK_EQ(text(data["schema"]), std::string("ipatool-fairplay-decryption-v2"));
    CHECK_EQ(text(image["plaintext_validation"]), std::string("unavailable-no-pre-encryption-hashes"));
    CHECK(image.get("first_page_audit") == nullptr);
    CHECK(!result.plaintext_verified);
    CHECK_EQ(text(image["ordered_page_keys_sha256"]),
             std::string("faae625eb5ec65fddbefe83887fe0535163b7b4653a7fdf5843d39d832182f80"));
    CHECK_EQ(text(image["app_mask_sha256"]),
             std::string("c6f10e37c99d2243bf590f0f0e2beed406b0391e056d255d3c12e194135fdb01"));
    CHECK(image["exact_mutation_scope"] == Json(true));
    CHECK(fails([&] { decrypt_with_model(input, output, model_path, report, false); }));
    decrypt_with_model(input, output, model_path, report, true);
    CHECK(fs::read_file(input) == input_before);
    CHECK(extras(output, "Payload/A.app/A") == original_extras);
    CHECK(extras(output, "Payload/A.app/Info.plist") == extras(input, "Payload/A.app/Info.plist"));
    Bytes decrypted = read_member(output, "Payload/A.app/A");
    CHECK(equal(page_range(decrypted, 1, 2), plaintext));
    CHECK(read_member(output, "Payload/A.app/Info.plist") == text_bytes("unchanged"));
    CHECK(read_member(output, "Payload/A.app/Resources/ignored.SINF") == text_bytes("other"));
    CHECK_EQ(fs::metadata(output)->mode & 0777, 0600u);
}

TEST(fairplay_ipa_publishes_plaintext_coverage_and_rejects_wrong_last_page_without_replacing_outputs) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/synthetic.ipa", output = directory + "/decrypted.ipa",
                report = directory + "/report.json";
    Key16 logical = filled16(0x31);
    auto [model, sinf_bytes] = model_and_sinf(logical);
    std::string model_path = write_model(directory, model);
    auto [image, records, plaintext] = pre_encryption_fixture(logical);
    auto make_ipa = [&](const std::vector<Record>& table) {
        write_zip(input, {{"Payload/A.app/A", image},
                          {"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                          {"Payload/A.app/SC_Info/A.v5.supf", supf_records(table)}});
    };
    make_ipa(records);
    Bytes before = fs::read_file(input);
    IpaDecryptResult result = decrypt_with_model(input, output, model_path, report, false);
    CHECK(result.plaintext_verified);
    CHECK_EQ(result.decrypted_pages, size_t(2));
    CHECK(fs::read_file(input) == before);
    Json data = Json::parse(fs::read_text(report));
    CHECK_EQ(text(data["schema"]), std::string("ipatool-fairplay-decryption-v2"));
    CHECK(data["plaintext_verified"] == Json(true));
    CHECK(data["signature_verified"] == Json(false));
    CHECK_EQ(number(data["images"][size_t(0)]["pre_encryption_code_directories"][size_t(0)]["matched_slots"]), uint64_t(2));
    CHECK(equal(page_range(read_member(output, "Payload/A.app/A"), 1, 3), plaintext));
    Bytes valid_output = fs::read_file(output);
    Bytes valid_report = fs::read_file(report);
    records[1][0] ^= 1;
    make_ipa(records);
    Bytes bad_input = fs::read_file(input);
    CHECK(fails([&] { decrypt_with_model(input, output, model_path, report, true); }));
    CHECK(fs::read_file(output) == valid_output);
    CHECK(fs::read_file(report) == valid_report);
    CHECK(fs::read_file(input) == bad_input);
    fs::remove_file(output);
    fs::remove_file(report);
    CHECK(fails([&] { decrypt_with_model(input, output, model_path, report, false); }));
    CHECK(!fs::exists(output));
    CHECK(!fs::exists(report));
    // Failed runs leave no staging files behind.
    for (const auto& name : fs::list_dir(directory)) CHECK(!name.starts_with(".tmp"));
}

TEST(fairplay_ipa_signed_supp_uses_file_origin_pages_and_preserves_outputs_after_authentication_failure) {
    Json vectors = load_vectors("fairplay-key-table-public-vectors.json");
    Trust trust = Trust::synthetic(bytes(vectors["authority_modulus"]), bytes(vectors["authority_exponent"]));
    Bytes table;
    for (const auto& control : *vectors["controls"].as_array()) {
        if (text(control["name"]) == "p too many records")
            table = bytes(control["files"]["Payload/A.app/SC_Info/A.v4.supp"]);
    }
    CHECK(!table.empty());
    // This signed three-record table exactly covers a two-page image plus its header.
    auto parsed = fairplay::detail::Supp::parse(table, trust);
    std::vector<Record> chosen(parsed.records.begin() + 1, parsed.records.end());
    auto [source, unused_records, plaintext] = pre_encryption_fixture(filled16(0x31), 12, chosen);
    (void)unused_records;
    std::string directory = test::temp_dir();
    std::string input = directory + "/synthetic.ipa", output = directory + "/decrypted.ipa",
                report = directory + "/report.json";
    auto [model, sinf_bytes] = model_and_sinf(filled16(0x31));
    std::string model_path = write_model(directory, model);
    auto make_ipa = [&](const Bytes& keyfile) {
        write_zip(input, {{"Payload/A.app/A", source},
                          {"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                          {"Payload/A.app/SC_Info/A.v4.supp", keyfile}});
    };
    make_ipa(table);
    Bytes original = fs::read_file(input);
    // There is no production trust override for this invented authority.
    CHECK(fails([&] { decrypt_with_model(input, output, model_path, report, false); }));
    CHECK(!fs::exists(output));
    CHECK(!fs::exists(report));
    IpaDecryptResult result = decrypt_with_model(input, output, model_path, report, false, trust);
    CHECK_EQ(result.encrypted_images, size_t(1));
    CHECK_EQ(result.decrypted_pages, size_t(2));
    Json data = Json::parse(fs::read_text(report));
    CHECK(data["plaintext_verified"] == Json(true));
    CHECK(data["signature_verified"] == Json(false));
    CHECK_EQ(number(data["images"][size_t(0)]["key_table_variant"]), uint64_t(4));
    CHECK(data["images"][size_t(0)]["key_table_envelope_verified"] == Json(true));
    CHECK_EQ(text(data["images"][size_t(0)]["key_table_signature_binding"]), std::string("not-present"));
    CHECK_EQ(text(data["images"][size_t(0)]["supf_member"]), std::string("Payload/A.app/SC_Info/A.v4.supp"));
    Bytes actual = read_member(output, "Payload/A.app/A");
    CHECK(equal(page_range(actual, 1, 3), plaintext));
    CHECK_EQ(le32(actual.data() + 48), 0u);
    CHECK(fs::read_file(input) == original);
    Bytes previous_output = fs::read_file(output);
    Bytes previous_report = fs::read_file(report);
    Bytes tampered = table;
    tampered.back() ^= 1;
    make_ipa(tampered);
    Bytes changed_input = fs::read_file(input);
    CHECK(fails([&] { decrypt_with_model(input, output, model_path, report, true, trust); }));
    CHECK(fs::read_file(output) == previous_output);
    CHECK(fs::read_file(report) == previous_report);
    CHECK(fs::read_file(input) == changed_input);
}

TEST(fairplay_ipa_decrypts_valid_nonprefix_and_local_only_zip_extras) {
    for (size_t central_payload : {size_t(8), size_t(0)}) {
        std::string directory = test::temp_dir();
        std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa";
        Key16 logical = filled16(0x31);
        auto [model, sinf_bytes] = model_and_sinf(logical);
        std::string model_path = write_model(directory, model);
        auto [encrypted, record, plaintext] = encrypted_fixture(logical);
        zip::FileOptions options = extra_options({{0x5855, Bytes(12, 0), false}});
        Member dir{"Payload/A.app/", {}, options, true};
        write_zip(input, {dir,
                          {"Payload/A.app/SC_Info/A.sinf", sinf_bytes, options},
                          {"Payload/A.app/SC_Info/A.v5.supf", supf_records({record}), options},
                          {"Payload/A.app/A", encrypted, options},
                          {"Payload/A.app/Info.plist", text_bytes("unchanged"), options},
                          {"Payload/A.app/tiny", text_bytes("x"), options}});
        std::vector<std::pair<size_t, size_t>> positions;
        {
            zip::Archive archive = zip::Archive::open_file(input);
            for (const auto& entry : archive.entries())
                positions.emplace_back(size_t(entry.central_header_start), entry.name.size());
        }
        // Info-ZIP Unix fields legitimately omit UID/GID in the central
        // directory. Other entries can omit local-only metadata entirely.
        Bytes data = fs::read_file(input);
        size_t removed = central_payload == 0 ? 16 : 4;
        for (auto it = positions.rbegin(); it != positions.rend(); ++it) {
            auto [start, name_len] = *it;
            size_t extra = start + 46 + name_len;
            uint16_t size = central_payload == 0 ? 0 : 12;
            store_le16(data.data() + start + 30, size);
            if (central_payload != 0) store_le16(data.data() + extra + 2, 8);
            data.erase(data.begin() + long(extra + 16 - removed), data.begin() + long(extra + 16));
        }
        size_t end = data.size() - 22;
        store_le32(data.data() + end + 12, le32(data.data() + end + 12) - uint32_t(removed * positions.size()));
        fs::write_file(input, data);
        auto original = extras(input, "Payload/A.app/A");
        CHECK(!(original.second.size() >= original.first.size() &&
                std::equal(original.first.begin(), original.first.end(), original.second.begin())));
        IpaDecryptResult result = decrypt_with_model(input, output, model_path, std::nullopt, false);
        CHECK_EQ(result.decrypted_pages, size_t(1));
        CHECK(fs::read_file(input) == data);
        CHECK(extras(output, "Payload/A.app/A") == std::make_pair(original.second, original.second));
        CHECK(equal(page_range(read_member(output, "Payload/A.app/A"), 1, 2), plaintext));
        CHECK(read_member(output, "Payload/A.app/Info.plist") == text_bytes("unchanged"));
        CHECK(read_member(output, "Payload/A.app/tiny") == text_bytes("x"));
    }
}

TEST(fairplay_ipa_decrypts_two_encrypted_slices_in_one_universal_macho) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa",
                report = directory + "/decrypted.json";
    Key16 logical = filled16(0x31);
    auto [model, sinf_bytes] = model_and_sinf(logical);
    std::string model_path = write_model(directory, model);
    auto [templ, record, plaintext] = encrypted_fixture(logical);
    Bytes fat(kPage * 7, 0);
    be32_at(fat, 0, 0xcafebabe);
    be32_at(fat, 4, 2);
    const size_t offsets[2] = {kPage, kPage * 4};
    for (size_t index = 0; index < 2; ++index) {
        size_t offset = offsets[index];
        Bytes thin = templ;
        std::memcpy(thin.data() + kPage, plaintext.data(), kPage);
        encrypt_page(thin, kPage, logical, record, offset + kPage);
        size_t slot = kPage * 2 + 20 + 44 + 32;
        auto page_hash = sha256(BytesView(thin).subspan(kPage, kPage));
        std::memcpy(thin.data() + slot, page_hash.data(), 32);
        size_t entry = 8 + index * 20;
        be32_at(fat, entry, 0x0100000c);
        be32_at(fat, entry + 4, 2);
        be32_at(fat, entry + 8, uint32_t(offset));
        be32_at(fat, entry + 12, uint32_t(thin.size()));
        be32_at(fat, entry + 16, 12);
        std::memcpy(fat.data() + offset, thin.data(), thin.size());
    }
    write_zip(input, {{"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                      {"Payload/A.app/SC_Info/A.v5.supf", supf_records({record})},
                      {"Payload/A.app/A", fat}});
    IpaDecryptResult result = decrypt_with_model(input, output, model_path, report, false);
    CHECK_EQ(result.encrypted_images, size_t(2));
    CHECK_EQ(result.decrypted_pages, size_t(2));
    Json data = Json::parse(fs::read_text(report));
    CHECK_EQ(data["images"].as_array()->size(), size_t(2));
    for (size_t index = 0; index < 2; ++index) {
        CHECK_EQ(number(data["images"][index]["slice_offset"]), uint64_t(offsets[index]));
        CHECK(data["images"][index]["exact_mutation_scope"] == Json(true));
    }
    Bytes decrypted = read_member(output, "Payload/A.app/A");
    for (size_t offset : offsets) {
        CHECK_EQ(le32(decrypted.data() + offset + 48), 0u);
        CHECK(std::equal(plaintext.begin(), plaintext.end(), decrypted.begin() + long(offset + kPage)));
    }
}

TEST(fairplay_ipa_publication_rolls_back_output_when_report_cannot_be_written) {
    std::string directory = test::temp_dir();
    fs::TempFile first = fs::TempFile::create_in(directory);
    fs::TempFile second = fs::TempFile::create_in(directory);
    std::string output = directory + "/output.ipa", report = directory + "/report.json";
    fs::create_dir(report);
    CHECK(fails([&] { fairplay::detail::publish_staged({{&first.path(), &output}, {&second.path(), &report}}, false); }));
    CHECK(!fs::exists(output));
    CHECK(fs::metadata(report)->is_dir());
}

TEST(fairplay_ipa_forced_publication_restores_previous_output_on_failure) {
    std::string directory = test::temp_dir();
    std::string output = directory + "/output.ipa", report = directory + "/missing/report.json";
    fs::write_file(output, text_bytes("previous"));
    fs::TempFile first = fs::TempFile::create_in(directory);
    first.file().write_all(reinterpret_cast<const uint8_t*>("replacement"), 11);
    fs::TempFile second = fs::TempFile::create_in(directory);
    CHECK(fails([&] { fairplay::detail::publish_staged({{&first.path(), &output}, {&second.path(), &report}}, true); }));
    CHECK(fs::read_file(output) == text_bytes("previous"));
    CHECK(!fs::exists(report));
    for (const auto& name : fs::list_dir(directory)) CHECK(!name.starts_with(".fairplay-backup-"));
}

TEST(fairplay_ipa_forced_publication_replaces_both_outputs) {
    std::string directory = test::temp_dir();
    std::string output = directory + "/output.ipa", report = directory + "/report.json";
    fs::write_file(output, text_bytes("old output"));
    fs::write_file(report, text_bytes("old report"));
    fs::TempFile first = fs::TempFile::create_in(directory);
    first.file().write_all(reinterpret_cast<const uint8_t*>("new output"), 10);
    fs::TempFile second = fs::TempFile::create_in(directory);
    second.file().write_all(reinterpret_cast<const uint8_t*>("new report"), 10);
    fairplay::detail::publish_staged({{&first.path(), &output}, {&second.path(), &report}}, true);
    first.keep();
    second.keep();
    CHECK(fs::read_file(output) == text_bytes("new output"));
    CHECK(fs::read_file(report) == text_bytes("new report"));
    for (const auto& name : fs::list_dir(directory)) CHECK(!name.starts_with(".fairplay-backup-"));
}

TEST(fairplay_ipa_repeated_empty_directory_markers_do_not_hide_duplicate_files_or_nonempty_directories) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa";
    auto [model, sinf_bytes] = model_and_sinf(filled16(0x31));
    auto [image, records, plaintext] = pre_encryption_fixture(filled16(0x31));
    std::string model_path = write_model(directory, model);
    write_zip(input, {{"Payload/A.app/", {}, {}, true},
                      {"Payload/B.app/", {}, {}, true},
                      {"Payload/A.app/A", image},
                      {"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                      {"Payload/A.app/SC_Info/A.v5.supf", supf_records(records)}});
    Bytes original = fs::read_file(input);
    const std::string old_name = "Payload/B.app/", new_name = "Payload/A.app/";
    size_t replaced = 0;
    for (size_t offset = 0; offset + old_name.size() <= original.size(); ++offset) {
        if (std::memcmp(original.data() + offset, old_name.data(), old_name.size()) == 0) {
            std::memcpy(original.data() + offset, new_name.data(), new_name.size());
            ++replaced;
        }
    }
    CHECK_EQ(replaced, size_t(2));
    fs::write_file(input, original);
    IpaDecryptResult result = decrypt_with_model(input, output, model_path, std::nullopt, false);
    CHECK(result.plaintext_verified);
    zip::Archive archive = zip::Archive::open_file(output);
    size_t markers_in_output = 0;
    for (const auto& entry : archive.entries()) markers_in_output += entry.name == new_name;
    CHECK_EQ(markers_in_output, size_t(1));
    CHECK(equal(page_range(read_member(output, "Payload/A.app/A"), 1, 3), plaintext));
    CHECK(fs::read_file(input) == original);
    // Both occurrences must be empty; reject the raw ambiguity before model resolution.
    std::vector<size_t> markers;
    for (size_t offset = 0; offset + 46 + new_name.size() <= original.size(); ++offset) {
        if (std::memcmp(original.data() + offset, "PK\x01\x02", 4) == 0 &&
            le16(original.data() + offset + 28) == new_name.size() &&
            std::memcmp(original.data() + offset + 46, new_name.data(), new_name.size()) == 0)
            markers.push_back(offset);
    }
    CHECK_EQ(markers.size(), size_t(2));
    Bytes preserved = fs::read_file(output);
    for (size_t marker : markers) {
        Bytes changed = original;
        store_le32(changed.data() + marker + 24, 1);
        fs::write_file(input, changed);
        expect_error([&] { decrypt_with_model(input, output, model_path, std::nullopt, true); },
                     "duplicate IPA member \"Payload/A.app/\"");
        CHECK(fs::read_file(output) == preserved);
        CHECK(fs::read_file(input) == changed);
    }
}

TEST(fairplay_ipa_directory_zip64_empty_size_is_explicit_and_unambiguous) {
    using fairplay::detail::empty_directory_marker;
    std::array<uint8_t, 42> header{};
    store_le32(header.data() + 20, 0xffffffffu);
    Bytes extra = {1, 0, 8, 0};
    extra.resize(12, 0);
    Bytes name = text_bytes("Payload/A.app/");
    CHECK(empty_directory_marker(name, header, extra));
    Bytes nonempty = extra;
    nonempty[4] = 1;
    CHECK(!empty_directory_marker(name, header, nonempty));
    CHECK_THROWS(empty_directory_marker(name, header, {}));
    CHECK_THROWS(empty_directory_marker(name, header, BytesView(extra).first(7)));
    Bytes duplicate = extra;
    append(duplicate, extra);
    CHECK_THROWS(empty_directory_marker(name, header, duplicate));
    CHECK(!empty_directory_marker(text_bytes("Payload/A.app/A"), header, extra));
}

TEST(fairplay_ipa_rejects_duplicate_raw_zip_members_before_model_requirement) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa";
    write_zip(input, {{"Payload/A.app/A", text_bytes("data")}, {"Payload/A.app/B", text_bytes("data")}});
    Bytes data = fs::read_file(input);
    const std::string old_name = "Payload/A.app/B", new_name = "Payload/A.app/A";
    size_t replacements = 0;
    for (size_t offset = 0; offset + old_name.size() <= data.size(); ++offset) {
        if (std::memcmp(data.data() + offset, old_name.data(), old_name.size()) == 0) {
            std::memcpy(data.data() + offset, new_name.data(), new_name.size());
            ++replacements;
        }
    }
    CHECK_EQ(replacements, size_t(2));
    fs::write_file(input, data);
    expect_error([&] { decrypt_with_model(input, output, directory, std::nullopt, false); },
                 "duplicate IPA member \"Payload/A.app/A\"");
    CHECK(!fs::exists(output));
}

TEST(fairplay_ipa_reports_missing_supf_and_unencrypted_ipas) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa";
    auto [model, sinf_bytes] = model_and_sinf(filled16(0x12));
    std::string model_path = write_model(directory, model);
    auto [encrypted, record, plaintext] = encrypted_fixture(filled16(0x12));
    (void)record;
    (void)plaintext;
    write_zip(input, {{"Payload/A.app/A", encrypted}});
    expect_error_chain([&] { decrypt_with_model(input, output, model_path, std::nullopt, false); },
                       "encrypted image has no adjacent SUPF or SUPP");
    write_zip(input, {{"Payload/A.app/Info.plist", text_bytes("plain")}});
    expect_error([&] { decrypt_with_model(input, output, model_path, std::nullopt, false); },
                 "IPA contains no supported encrypted Mach-O images");
    CHECK(!fs::exists(output));
}

TEST(fairplay_ipa_destination_rules_match_rust) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa";
    Key16 logical = filled16(0x31);
    auto [model, sinf_bytes] = model_and_sinf(logical);
    std::string model_path = write_model(directory, model);
    auto [encrypted, record, plaintext] = encrypted_fixture(logical);
    (void)plaintext;
    write_zip(input, {{"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                      {"Payload/A.app/SC_Info/A.v5.supf", supf_records({record})},
                      {"Payload/A.app/A", encrypted}});
    expect_error([&] { decrypt_with_model(input, input, model_path, std::nullopt, true); },
                 "refusing to overwrite FairPlay input or private authorization or model");
    expect_error([&] { decrypt_with_model(input, model_path, model_path, std::nullopt, true); },
                 "refusing to overwrite FairPlay input or private authorization or model");
    std::string same = directory + "/same";
    expect_error([&] { decrypt_with_model(input, same, model_path, same, false); },
                 "FairPlay output and report paths must be distinct");
    fs::create_dir(directory + "/folder");
    expect_error([&] { decrypt_with_model(input, directory + "/folder", model_path, std::nullopt, true); },
                 std::format("FairPlay destination is not a regular file: {}", directory + "/folder"));
    expect_error([&] { decrypt_with_model(directory + "/absent.ipa", directory + "/x.ipa", model_path, std::nullopt, false); },
                 "resolve FairPlay input IPA");
    // Missing parents are created like std::fs::create_dir_all.
    std::string nested = directory + "/a/b/out.ipa";
    decrypt_with_model(input, nested, model_path, std::nullopt, false);
    CHECK(fs::exists(nested));
}

TEST(fairplay_ipa_observes_cancellation_without_outputs) {
    std::string directory = test::temp_dir();
    std::string input = directory + "/source.ipa", output = directory + "/decrypted.ipa";
    Key16 logical = filled16(0x31);
    auto [model, sinf_bytes] = model_and_sinf(logical);
    std::string model_path = write_model(directory, model);
    auto [encrypted, record, plaintext] = encrypted_fixture(logical);
    (void)plaintext;
    write_zip(input, {{"Payload/A.app/SC_Info/A.sinf", sinf_bytes},
                      {"Payload/A.app/SC_Info/A.v5.supf", supf_records({record})},
                      {"Payload/A.app/A", encrypted}});
    expect_cancelled([&] { decrypt_with_model(input, output, model_path, std::nullopt, false); });
    CHECK(!fs::exists(output));
}
