// Ports of the fairplay_authorization, fairplay (SINF / model inspection) and
// fairplay_recovery_output unit tests, plus fairplay_api.h authorization checks.
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

#include "core/fs.h"
#include "core/json.h"
#include "core/zip.h"
#include "fairplay/current/current.h"
#include "fairplay/fairplay.h"
#include "fairplay/fairplay_api.h"
#include "fairplay/fairplay_authorization.h"
#include "fairplay/fairplay_key.h"
#include "fairplay/fairplay_recovery_output.h"
#include "tests/fairplay/builders.h"
#include "tests/fairplay/fixtures.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace {

struct Control {
    Bytes container;
    std::array<uint8_t, 6> hardware;
    Bytes sinf;
    Bytes trap_sinf;
};

std::vector<Control> controls() {
    Json vectors = load_vectors("fairplay-current-recovery-public-vectors.json");
    std::vector<Control> result;
    for (const auto& item : *vectors["controls"].as_array()) {
        Control control;
        control.container = bytes(item["container"]);
        Bytes hardware = bytes(item["hardware"]);
        std::memcpy(control.hardware.data(), hardware.data(), 6);
        control.sinf = bytes(item["sinf"]);
        control.trap_sinf = bytes(item["trap_sinf"]);
        result.push_back(std::move(control));
    }
    return result;
}

std::string private_dir() {
    std::string directory = test::temp_dir() + "/private";
    fs::create_dir(directory, 0700);
    return directory;
}

void write_zip(const std::string& path, const std::vector<std::pair<std::string, Bytes>>& members) {
    fs::File file = fs::File::create(path);
    zip::Writer writer(file);
    for (const auto& [name, data] : members) {
        writer.start_file(name, {});
        writer.write(data);
    }
    writer.finish();
}

std::vector<std::pair<std::string, Bytes>> make_ipa(const std::string& path,
                                                    const std::vector<std::pair<Bytes, Key16>>& licenses) {
    std::vector<std::pair<std::string, Bytes>> members, plaintexts;
    for (size_t index = 0; index < licenses.size(); ++index) {
        std::string name = std::format("App{}", index);
        std::string root = std::format("Payload/{}.app", name);
        std::string image_path = std::format("{}/{}", root, name);
        auto [encrypted, records, plaintext] = pre_encryption_fixture(licenses[index].second);
        members.emplace_back(image_path, encrypted);
        members.emplace_back(std::format("{}/SC_Info/{}.sinf", root, name), licenses[index].first);
        members.emplace_back(std::format("{}/SC_Info/{}.v5.supf", root, name), supf_records(records));
        plaintexts.emplace_back(image_path, plaintext);
    }
    write_zip(path, members);
    return plaintexts;
}

std::vector<std::pair<Bytes, Key16>> reference_licenses(const std::vector<Control>& items) {
    std::vector<std::pair<Bytes, Key16>> result;
    for (const auto& control : items) {
        auto recovered = current::recover(control.container, control.hardware, control.sinf);
        Key16 key = CurrentSinfModel::parse(recovered.model).logical_key(control.sinf);
        result.emplace_back(control.sinf, key);
    }
    return result;
}

Bytes model_v2(uint32_t user, uint32_t key) {
    constexpr size_t kBytes = 8 + 4 + 4 + 32 + 4 + 4 + 16 + 16 + kTableBytes;
    Bytes bytes(kBytes, 0);
    std::memcpy(bytes.data(), "FPSENR2\0", 8);
    store_le32(bytes.data() + 8, 2);
    store_le32(bytes.data() + 12, uint32_t(kBytes));
    store_le32(bytes.data() + 48, user);
    store_le32(bytes.data() + 52, key);
    identity_tables(bytes.data() + 88, bytes.size() - 88);
    return bytes;
}

Bytes text_of(std::string_view text) { return Bytes(text.begin(), text.end()); }

Bytes zero_sinf(uint32_t user, uint32_t key, size_t private_size) { return sinf(user, key, Bytes(private_size, 0)); }

}  // namespace

// --- fairplay.rs -------------------------------------------------------------------

TEST(fairplay_sinf_parses_selector_and_current_layout) {
    Bytes data = zero_sinf(0x12345678, 2, 448);
    CHECK(parse_sinf_selector(data) == (SinfSelector{0x12345678, 2}));
    SinfDiagnostic diagnostic = inspect_sinf(data);
    CHECK(diagnostic.current_layout);
    CHECK_EQ(diagnostic.selector_id, std::string("12345678:00000002"));
    CHECK_EQ(diagnostic.private_bytes, size_t(448));
    CHECK(!diagnostic.legacy_markers);
}

TEST(fairplay_sinf_rejects_truncated_and_duplicate_atoms) {
    Bytes data = zero_sinf(1, 2, 440);
    data.pop_back();
    CHECK_THROWS(inspect_sinf(data));
    Bytes fields = atom("user", be32_bytes(1));
    append(fields, atom("user", be32_bytes(1)));
    append(fields, atom("key ", be32_bytes(2)));
    expect_error([&] { parse_sinf_selector(atom("sinf", atom("schi", fields))); },
                 "SINF requires one \"user\" atom, found multiple");
}

TEST(fairplay_sinf_matches_go_unicode_lowercase_for_sinf_extension) {
    CHECK(has_sinf_extension("A.S\u0130NF"));
    CHECK(!has_sinf_extension("A.\u017Finf"));
    CHECK(has_sinf_extension("Payload/A.app/SC_Info/A.sinf"));
    CHECK(has_sinf_extension("A.SINF"));
    CHECK(!has_sinf_extension("A.Si\u0307nf"));
    CHECK(!has_sinf_extension("sinf"));
}

TEST(fairplay_model_checks_selector_permutations_and_permissions) {
    std::string directory = private_dir();
    std::string path = directory + "/model.bin";
    fs::write_file(path, model_v2(0x12345678, 2), 0600);
    EnrollmentModelDiagnostic diagnostic = inspect_enrollment_model(path);
    CHECK(diagnostic.selector == (SinfSelector{0x12345678, 2}));
    CHECK_EQ(diagnostic.version, 2u);
    Bytes invalid = model_v2(0x12345678, 2);
    invalid[89] = invalid[88];
    fs::write_file(path, invalid, 0600);
    CHECK_THROWS(inspect_enrollment_model(path));
    fs::write_file(path, model_v2(0x12345678, 2), 0600);
    fs::set_permissions(path, 0644);
    CHECK_THROWS(inspect_enrollment_model(path));
}

TEST(fairplay_model_directory_diagnostics_are_sorted_by_path) {
    std::string directory = private_dir();
    for (auto [name, user] : {std::pair{"z.bin", 2u}, std::pair{"a.bin", 1u}})
        fs::write_file(directory + "/" + name, model_v2(user, 3), 0600);
    auto diagnostics = inspect_model_path(directory, true);
    CHECK_EQ(diagnostics.size(), size_t(2));
    CHECK_EQ(fs::file_name(diagnostics[0].path), std::string("a.bin"));
    CHECK_EQ(fs::file_name(diagnostics[1].path), std::string("z.bin"));
}

TEST(fairplay_model_registry_rejects_symlinks_and_more_than_256_models) {
    std::string directory = private_dir();
    std::string model_path = directory + "/model.bin";
    fs::write_file(model_path, model_v2(1, 2), 0600);
    std::string link_path = directory + "/linked.bin";
    CHECK_EQ(::symlink(model_path.c_str(), link_path.c_str()), 0);
    CHECK_EQ(inspect_model_path(directory, false).size(), size_t(2));
    try {
        inspect_model_path(directory, true);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.message().find("symlink") != std::string::npos);
    }
    fs::remove_file(link_path);
    Bytes model = model_v2(1, 2);
    for (int index = 0; index < 256; ++index) fs::write_file(directory + std::format("/{}.bin", index), model, 0600);
    try {
        inspect_model_path(directory, true);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.message().find("more than 256 models") != std::string::npos);
    }
}

// --- fairplay_recovery_output.rs ---------------------------------------------------

TEST(fairplay_recovery_output_reads_only_private_bounded_inputs) {
    std::string directory = private_dir();
    std::string path = directory + "/block.bin";
    Bytes block(432, 0x5a);
    fs::write_file(path, block, 0600);
    CHECK(read_private_bytes(path, 432).get() == block);
    expect_error([&] { read_private_bytes(path, 431); }, "private recovery input has an invalid file type or size");
    fs::set_permissions(path, 0644);
    expect_error([&] { read_private_bytes(path, 432); }, "private recovery input must be mode 0600 or stricter");
    fs::set_permissions(path, 0600);
    std::string link = directory + "/link.bin";
    CHECK_EQ(::symlink(path.c_str(), link.c_str()), 0);
    expect_error([&] { read_private_bytes(link, 432); }, std::format("open private recovery input {}", link));
    expect_error([&] { open_private_file(path, 431, 432); }, "private recovery input has an invalid file type or size");
    (void)open_private_file(path, 432, 432);
    expect_error([&] { read_private_bytes(directory, 432); },
                 "private recovery input has an invalid file type or size");
}

// --- fairplay_authorization.rs -----------------------------------------------------

TEST(fairplay_authorization_offline_authorization_prepares_without_an_app_and_decrypts_independent_licenses) {
    auto items = controls();
    CHECK(items[0].hardware == items[1].hardware);
    std::string directory = private_dir();
    std::string source = directory + "/exported.fpauth";
    fairplay::detail::export_containers(source, items[0].hardware, {items[0].container, items[1].container});
    CHECK_EQ(fs::metadata(source)->mode & 0777, 0600u);

    std::string state = private_dir() + "/state";
    fs::create_dir(state, 0700);
    CHECK(!authorization_saved_available(state));
    std::string saved = authorization_import_saved(state, source);
    CHECK_EQ(saved, state + "/fairplay/authorization.fpauth");
    CHECK_EQ(authorization_saved_path(state), saved);
    CHECK(authorization_saved_available(state));
    CHECK_EQ(fs::metadata(state + "/fairplay")->mode & 0777, 0700u);
    CHECK_EQ(fs::metadata(saved)->mode & 0777, 0600u);
    CHECK(!fs::exists(state + "/fairplay-models"));

    std::string input = directory + "/sample.ipa";
    auto expected = make_ipa(input, reference_licenses(items));
    Bytes original = fs::read_file(input);
    std::string output = directory + "/sample.decrypted.ipa", report = directory + "/sample.decrypted.json";
    IpaDecryptResult result = decrypt_ipa_with_authorization(input, output, saved, report, false);
    CHECK_EQ(result.encrypted_images, size_t(2));
    CHECK(result.plaintext_verified);
    zip::Archive archive = zip::Archive::open_file(output);
    for (const auto& [member, plaintext] : expected) {
        Bytes image = archive.read(member);
        CHECK_EQ(le32(image.data() + 48), 0u);
        CHECK(std::equal(plaintext.begin(), plaintext.end(), image.begin() + long(kPage)));
    }
    Json data = Json::parse(fs::read_text(report));
    CHECK(data["plaintext_verified"] == Json(true));
    CHECK_EQ(number(data["encrypted_image_count"]), uint64_t(2));
    for (const auto& license : *data["licenses"].as_array()) {
        CHECK_EQ(text(license["oracle"]["state_origin"]), std::string("offline-authorization"));
        CHECK(license["oracle"]["device_state_imported"] == Json(true));
    }
    // Two licenses: the oracle collapses to the request digest only.
    CHECK_EQ(data["oracle"].as_object()->size(), size_t(1));
    CHECK(fs::read_file(input) == original);
}

TEST(fairplay_authorization_rejects_bad_exports_and_mismatched_ipa_without_writes) {
    std::string directory = private_dir();
    std::string auth = directory + "/authorization.fpauth";
    Control control = controls()[0];
    fairplay::detail::export_containers(auth, control.hardware, {control.container, control.container});
    Bytes original = fs::read_file(auth);
    CHECK_EQ(original[14], uint8_t(1));  // identical databases are saved once
    try {
        fairplay::detail::export_containers(auth, control.hardware, {control.container, control.container});
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationExists));
    }
    CHECK(fs::read_file(auth) == original);
    Bytes tampered = original;
    tampered.back() ^= 1;
    CHECK_THROWS(Authorization::parse(tampered));
    CHECK_THROWS(Authorization::parse(BytesView(original).first(original.size() - 1)));
    std::string alias = directory + "/alias.fpauth";
    CHECK_EQ(::symlink(auth.c_str(), alias.c_str()), 0);
    CHECK_THROWS(Authorization::load(alias));
    fs::set_permissions(auth, 0644);
    CHECK_THROWS(Authorization::load(auth));
    fs::set_permissions(auth, 0600);
    (void)Authorization::load(auth);

    std::string input = directory + "/mismatch.ipa", output = directory + "/decrypted.ipa",
                report = directory + "/decrypted.json";
    make_ipa(input, {{control.trap_sinf, Key16{}}});
    Bytes encrypted = fs::read_file(input);
    try {
        decrypt_ipa_with_authorization(input, output, auth, report, false);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationNoMatch));
        CHECK(error.chain_contains("No saved FairPlay authorization matches an IPA license."));
    }
    CHECK(!fs::exists(output));
    CHECK(!fs::exists(report));
    CHECK(fs::read_file(input) == encrypted);
}

TEST(fairplay_authorization_problem_texts_and_kinds_match_rust) {
    std::string state = private_dir();
    // Missing.
    CHECK(!authorization_saved_available(state));
    try {
        Authorization::load(authorization_saved_path(state));
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationMissing));
        CHECK_EQ(error.message(),
                 std::string("No saved FairPlay authorization. Export it on the Mac signed in to the App Store."));
    }
    // Invalid content keeps the Rust context layering.
    std::string directory = private_dir();
    std::string garbage = directory + "/garbage.fpauth";
    fs::write_file(garbage, view(std::string_view("IPATFPA0 not an export")), 0600);
    try {
        authorization_import_saved(state, garbage);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationInvalid));
        CHECK_EQ(error.message(), std::string("FairPlay authorization could not be read or authenticated."));
        CHECK_EQ(error.root(), std::string("Unknown authorization format."));
    }
    CHECK(!fs::exists(authorization_saved_path(state)));
    // Group-readable parent directory.
    std::string open_dir = test::temp_dir() + "/open";
    fs::create_dir(open_dir, 0755);
    ::chmod(open_dir.c_str(), 0755);
    auto items = controls();
    std::string good = directory + "/good.fpauth";
    fairplay::detail::export_containers(good, items[0].hardware, {items[0].container});
    std::string exposed = open_dir + "/authorization.fpauth";
    fs::write_file(exposed, fs::read_file(good), 0600);
    try {
        Authorization::load(exposed);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationInvalid));
        CHECK_EQ(error.root(), std::string("Authorization directory must be mode 0700 or stricter."));
    }
    // Exists: a second import never replaces the saved file.
    std::string saved = authorization_import_saved(state, good);
    Bytes first = fs::read_file(saved);
    try {
        authorization_import_saved(state, good);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationExists));
        CHECK(error.chain_contains(
            "FairPlay authorization already exists. Move the existing file before exporting or importing again."));
    }
    CHECK(fs::read_file(saved) == first);
    CHECK(authorization_saved_available(state));
    // A present but corrupt saved file is an error, not "unavailable".
    fs::write_file(saved, view(std::string_view("corrupt")), 0600);
    CHECK_THROWS(authorization_saved_available(state));
    // Format errors.
    expect_error([] { Authorization::parse(view(std::string_view("IPATFPA1"))); }, "Missing hardware binding.");
    expect_error([] { Authorization::parse(view(std::string_view("IPATFPA1abcdef"))); }, "Missing database count.");
    Bytes three = text_of("IPATFPA1abcdef");
    three.push_back(3);
    expect_error([&] { Authorization::parse(three); }, "Invalid authorization database count.");
    Bytes one = text_of("IPATFPA1abcdef");
    one.push_back(1);
    expect_error([&] { Authorization::parse(one); }, "Missing database length.");
    Bytes huge = one;
    put_le32(huge, uint32_t(kMaxStateBytes + 1));
    expect_error([&] { Authorization::parse(huge); }, "Authorization database exceeds its size limit.");
    Bytes truncated = one;
    put_le32(truncated, 10);
    expect_error([&] { Authorization::parse(truncated); }, "Truncated authorization database.");
}

TEST(fairplay_authorization_license_observes_cancellation) {
    auto items = controls();
    std::string directory = private_dir();
    std::string path = directory + "/authorization.fpauth";
    fairplay::detail::export_containers(path, items[0].hardware, {items[0].container, items[1].container});
    Authorization authorization = Authorization::load(path);
    (void)authorization.license(items[0].sinf);
    expect_cancelled([&] { (void)authorization.license(items[0].sinf); });
    try {
        (void)authorization.license(items[0].trap_sinf);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationNoMatch));
    }
}
