// Unit tests for iPhone FairPlay credential unwrapping, storage and IPA decryption.
#include <unistd.h>

#include <cstring>

#include "core/crypto.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/zip.h"
#include "fairplay/fairplay_api.h"
#include "fairplay/fairplay_credential.h"
#include "fairplay/fairplay_page.h"
#include "tests/fairplay/builders.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace {

constexpr Key16 kFixedPageAesKey = {0xf5, 0x88, 0xff, 0xe1, 0x89, 0xf9, 0x89, 0xf8,
                                    0xe1, 0xf8, 0x89, 0xfe, 0x8a, 0xe1, 0xf4, 0xfe};

Key16 effective_work_key_for_logical(const Key16& logical) {
    Key16 mask = app_mask_from_logical_key(logical);
    Key16 work{};
    for (size_t i = 0; i < 16; ++i) work[i] = kFixedPageAesKey[i] ^ mask[i];
    return work;
}

Bytes credential_sinf(const Key16& credential, const Key16& work_key, size_t priv_size,
                      BytesView name_bytes = view(std::string_view("Test User\0\0\0", 12))) {
    Key16 iviv{};
    for (size_t i = 0; i < 16; ++i) iviv[i] = uint8_t(0xa0 + i);

    BytesView trimmed = name_bytes;
    if (auto nul = std::find(trimmed.begin(), trimmed.end(), uint8_t(0)); nul != trimmed.end())
        trimmed = trimmed.first(size_t(nul - trimmed.begin()));
    Bytes seed(trimmed.begin(), trimmed.end());
    seed.insert(seed.end(), iviv.begin(), iviv.end());
    auto iv = crypto::md5(seed);

    size_t enc_len = priv_size == 440 ? 432 : priv_size;
    Bytes plain(enc_len, 0x55);
    std::memcpy(plain.data(), "itun", 4);
    std::memcpy(plain.data() + 20, "key ", 4);
    std::memcpy(plain.data() + 24, work_key.data(), 16);
    std::memcpy(plain.data() + 44, "iviv", 4);

    Key16 aes_key = credential;
    for (auto& byte : aes_key) byte ^= uint8_t('0');
    crypto::aes_cbc_encrypt(aes_key, iv, plain);
    if (priv_size == 440) plain.resize(440, 0);

    Bytes fields;
    append(fields, atom("user", be32_bytes(0x11223344)));
    append(fields, atom("key ", be32_bytes(1)));
    append(fields, atom("name", name_bytes));
    append(fields, atom("iviv", iviv));
    append(fields, atom("priv", plain));
    return atom("sinf", atom("schi", fields));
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

}  // namespace

TEST(fairplay_credential_unwraps_448_and_440_priv_records) {
    Key16 cred = filled16(0x3a);
    Key16 work = {0x10, 0x21, 0x32, 0x43, 0x54, 0x65, 0x76, 0x87, 0x98, 0xa9, 0xba, 0xcb, 0xdc, 0xed, 0xfe, 0x0f};

    Bytes sinf448 = credential_sinf(cred, work, 448);
    auto unwrapped448 = credential_work_key(cred, sinf448);
    CHECK(unwrapped448.has_value());
    CHECK(*unwrapped448 == work);

    Bytes sinf440 = credential_sinf(cred, work, 440);
    auto unwrapped440 = credential_work_key(cred, sinf440);
    CHECK(unwrapped440.has_value());
    CHECK(*unwrapped440 == work);

    // Wrong credential returns nullopt.
    Key16 wrong = filled16(0x3b);
    CHECK(!credential_work_key(wrong, sinf448).has_value());

    // 440-byte priv with non-zero trailer is rejected.
    Bytes bad_trailer = sinf440;
    bad_trailer.back() = 1;
    CHECK(!credential_work_key(cred, bad_trailer).has_value());
}

TEST(fairplay_credential_storage_is_idempotent_and_skips_stray_files) {
    std::string state = test::temp_dir() + "/state";
    fs::create_dir(state, 0700);
    CHECK(!credentials_saved_available(state));

    Key16 zero{};
    try {
        credential_import_saved(state, zero);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationInvalid));
    }

    Bytes short_bytes(15, 0x11);
    try {
        credential_import_saved(state, short_bytes);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationInvalid));
    }

    Key16 cred1 = filled16(0x41);
    Key16 cred2 = filled16(0x42);
    std::string p1 = credential_import_saved(state, cred1);
    std::string p1_again = credential_import_saved(state, cred1);
    CHECK_EQ(p1, p1_again);
    (void)credential_import_saved(state, cred2);
    CHECK_EQ(credentials_saved_load(state).size(), size_t(2));
    CHECK(credentials_saved_available(state));

    // Stray oversized hex file and symlink must not crash loading.
    std::string dir = credentials_saved_dir(state);
    std::string oversized = fs::join(dir, "00000000000000000000000000000001.bin");
    fs::write_file(oversized, Bytes(64, 0xee), 0600);
    std::string link = fs::join(dir, "00000000000000000000000000000002.bin");
    CHECK_EQ(::symlink(p1.c_str(), link.c_str()), 0);
    CHECK_EQ(credentials_saved_load(state).size(), size_t(2));

    CHECK_EQ(credentials_remove_saved(state), size_t(4));
    CHECK(!credentials_saved_available(state));
}

TEST(fairplay_credential_decrypts_ipa_and_verifies_plaintext) {
    std::string dir = test::temp_dir();
    std::string state = dir + "/state";
    fs::create_dir(state, 0700);

    Key16 logical = filled16(0x27);
    Key16 work = effective_work_key_for_logical(logical);
    Key16 cred = filled16(0x7c);

    // Missing credentials directory reports AuthorizationMissing.
    auto [encrypted, records, plaintext] = pre_encryption_fixture(logical);
    Bytes sinf_bytes = credential_sinf(cred, work, 448);
    std::string input = dir + "/sample.ipa";
    write_zip(input, {
                         {"Payload/App0.app/App0", encrypted},
                         {"Payload/App0.app/SC_Info/App0.sinf", sinf_bytes},
                         {"Payload/App0.app/SC_Info/App0.v5.supf", supf_records(records)},
                     });
    std::string output = dir + "/sample.decrypted.ipa";
    std::string report = dir + "/sample.decrypted.json";
    try {
        decrypt_ipa_with_credentials(input, output, state, report, false);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationMissing));
    }

    // Import wrong credential + matching credential: selects matching one.
    (void)credential_import_saved(state, filled16(0x99));
    (void)credential_import_saved(state, cred);

    IpaDecryptResult result = decrypt_ipa_with_credentials(input, output, state, report, false);
    CHECK_EQ(result.encrypted_images, size_t(1));
    CHECK(result.plaintext_verified);

    zip::Archive archive = zip::Archive::open_file(output);
    Bytes decrypted = archive.read("Payload/App0.app/App0");
    CHECK_EQ(le32(decrypted.data() + 48), 0u);
    CHECK(std::equal(plaintext.begin(), plaintext.end(), decrypted.begin() + long(kPage)));

    Json report_json = Json::parse(fs::read_text(report));
    CHECK_EQ(*report_json["provider"].as_string(), std::string("iphone-credential"));
    CHECK(report_json["plaintext_verified"] == Json(true));
}
