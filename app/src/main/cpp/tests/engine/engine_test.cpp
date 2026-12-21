// Engine layer: envelopes, failure classification, dispatcher basics and IPA
// inspection (using the private local test IPA when present).
#include <cerrno>

#include "core/bytes.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/zip.h"
#include "engine/engine.h"
#include "engine/failure.h"
#include "fairplay/fairplay_api.h"
#include "tests/test.h"

using namespace ipa;

namespace {
std::string field_of(const Error& error, std::string_view name) {
    Json envelope = engine::error_envelope(error);
    return *envelope["error"][name].as_string();
}
std::string kind_of(const Error& error) { return field_of(error, "kind"); }
}  // namespace

TEST(envelope_kinds_classify_failures) {
    CHECK_EQ(kind_of(Error(ErrorKind::AuthCodeRequired, "code")), std::string("VerificationRequired"));
    Error region(ErrorKind::AccountRegionUnavailable, "region");
    region.set("country", "CN");
    CHECK_EQ(kind_of(region), std::string("RegionUnavailable"));
    CHECK_EQ(field_of(region, "title"), std::string("Application unavailable in CN"));
    CHECK_EQ(kind_of(Error(ErrorKind::PaidAppUnsupported, "paid")), std::string("PaidAppRequired"));
    CHECK_EQ(kind_of(Error(ErrorKind::SubscriptionRequired, "sub")), std::string("SubscriptionRequired"));
    CHECK_EQ(kind_of(Error::io("write", ENOSPC)), std::string("StorageFull"));
    CHECK_EQ(kind_of(Error::io("open", EEXIST)), std::string("OutputExists"));
    CHECK_EQ(kind_of(Error::io("open", EACCES)), std::string("PermissionDenied"));
    CHECK_EQ(kind_of(Error(ErrorKind::LicenseRequired, "license")), std::string("LicenseRequired"));
    CHECK_EQ(kind_of(Error(ErrorKind::AppNotFound, "nf")), std::string("NotFound"));
    CHECK_EQ(kind_of(Error(ErrorKind::PasswordTokenExpired, "x")), std::string("AuthenticationRequired"));
    CHECK_EQ(kind_of(Error(ErrorKind::Cancelled, "operation cancelled")), std::string("Cancelled"));
    CHECK_EQ(kind_of(Error(ErrorKind::AuthorizationMissing, "m")), std::string("ModelRequired"));
    CHECK_EQ(kind_of(Error(ErrorKind::Network, "n")), std::string("NetworkUnavailable"));
    CHECK_EQ(kind_of(Error("Apple authentication failed: bad")), std::string("AuthenticationRejected"));
    CHECK_EQ(kind_of(Error("something else")), std::string("Unavailable"));
    Error store(ErrorKind::StoreDownloadError, "store");
    store.set("customer_message", "This item is temporarily unavailable.");
    CHECK_EQ(field_of(store, "title"), std::string("Temporarily unavailable"));
    Error wrapped = Error("root").context("outer");
    CHECK_EQ(field_of(wrapped, "detail"), std::string("outer: root"));
}

TEST(dispatcher_init_and_basic_methods) {
    std::string dir = test::temp_dir();
    Json config = Json::object({{"stateDir", fs::join(dir, "state")},
                                {"cacheDir", fs::join(dir, "cache")},
                                {"hardwareMac", "02:11:22:33:44:55"},
                                {"passphrase", "0123456789abcdef-test"}});
    Json init = Json::parse(engine::init(config.dump()));
    CHECK(init["ok"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(*init["value"]["hardwareId"].as_string(), std::string("021122334455"));
    Json bad = Json::parse(engine::init(R"({"stateDir":"rel","cacheDir":"/tmp","hardwareMac":"","passphrase":""})"));
    CHECK(bad["ok"].as_bool() == std::optional<bool>(false));
    CHECK_EQ(*bad["error"]["detail"].as_string(), std::string("engine directories must be absolute paths"));
    CHECK(Json::parse(engine::init(config.dump()))["ok"].as_bool() == std::optional<bool>(true));

    Json unknown = Json::parse(engine::call("nope", "", 1, nullptr));
    CHECK_EQ(*unknown["error"]["detail"].as_string(), std::string("unknown engine method nope"));
    Json account = Json::parse(engine::call("account", "{}", 2, nullptr));
    CHECK(account["ok"].as_bool() == std::optional<bool>(true));
    CHECK(account["value"].is_null());
    Json status = Json::parse(engine::call("authorizationStatus", "", 3, nullptr));
    CHECK(status["value"]["available"].as_bool() == std::optional<bool>(false));
    Json removed = Json::parse(engine::call("removeAuthorization", "", 4, nullptr));
    CHECK(removed["value"]["removed"].as_bool() == std::optional<bool>(false));
    Json environment = Json::parse(engine::call("environmentStatus", "", 5, nullptr));
    CHECK(environment["value"]["unicorn"]["ok"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(*environment["value"]["hardware"]["id"].as_string(), std::string("021122334455"));
    CHECK(!engine::cancel(99));
}

TEST(dispatcher_treats_unreadable_saved_state_as_signed_out) {
    std::string dir = test::temp_dir();
    std::string state = fs::join(dir, "state");
    fs::create_dir_all(state, 0700);
    // Files in a foreign format (e.g. written by an older engine) are not migrated.
    fs::write_file(fs::join(state, "account"), view(std::string_view("eyJhbGciOiJQQkVTMi1IUzI1NitBMTI4S1ciLCJlbmMiOiJBMjU2R0NNIn0.a.b.c.d")), 0600);
    fs::write_file(fs::join(state, "cookies"), view(std::string_view(R"([{"Name":"a","Value":"b","Domain":"apple.com"}])")), 0600);
    Json config = Json::object({{"stateDir", state},
                                {"cacheDir", fs::join(dir, "cache")},
                                {"hardwareMac", "02:11:22:33:44:55"},
                                {"passphrase", "0123456789abcdef-test"}});
    CHECK(Json::parse(engine::init(config.dump()))["ok"].as_bool() == std::optional<bool>(true));
    Json account = Json::parse(engine::call("account", "{}", 1, nullptr));
    CHECK(account["ok"].as_bool() == std::optional<bool>(true));
    CHECK(account["value"].is_null());
    Json purchases = Json::parse(engine::call("purchases", "{}", 2, nullptr));
    CHECK_EQ(*purchases["error"]["kind"].as_string(), std::string("AuthenticationRequired"));
    Json logout = Json::parse(engine::call("logout", "{}", 3, nullptr));
    CHECK(logout["ok"].as_bool() == std::optional<bool>(true));
    CHECK(!fs::exists(fs::join(state, "account")));
    CHECK(!fs::exists(fs::join(state, "cookies")));
}

TEST(inspect_ipa_reports_encryption_of_private_test_ipa) {
    std::string base = test::fairplay_sample_base();
    std::string encrypted = base + ".ipa";
    std::string decrypted = base + ".decrypted.ipa";
    if (base.empty() || !fs::exists(encrypted)) return;
    Json info = engine::inspect_ipa(encrypted);
    const std::string* bundle_id = info["bundleId"].as_string();
    CHECK(bundle_id != nullptr && !bundle_id->empty());
    CHECK(info["encrypted"].as_bool() == std::optional<bool>(true));
    CHECK(info["machOImages"].as_u64().value_or(0) >= 1);
    CHECK(info["hasSinf"].as_bool() == std::optional<bool>(true));
    CHECK(info["encryption"]["slices"].as_array() != nullptr);
    if (fs::exists(decrypted)) {
        Json plain = engine::inspect_ipa(decrypted);
        CHECK(plain["encrypted"].as_bool() == std::optional<bool>(false));
        CHECK(plain["encryptedImages"].as_array()->empty());
    }
    CHECK_THROWS(engine::inspect_ipa(test::repo_path("README.md")));
}

TEST(import_authorization_preserves_existing_file_when_new_file_is_invalid) {
    std::string dir = test::temp_dir();
    std::string state = fs::join(dir, "state");
    Json config = Json::object({{"stateDir", state},
                                {"cacheDir", fs::join(dir, "cache")},
                                {"hardwareMac", "02:11:22:33:44:55"},
                                {"passphrase", "0123456789abcdef-test"}});
    CHECK(Json::parse(engine::init(config.dump()))["ok"].as_bool() == std::optional<bool>(true));

    std::string saved = fairplay::authorization_saved_path(state);
    fs::create_dir_all(fs::parent(saved), 0700);
    fs::write_file(saved, view(std::string_view("existing-valid-sentinel")), 0600);

    std::string bad_source = fs::join(dir, "bad.fpauth");
    fs::write_file(bad_source, view(std::string_view("not-a-valid-fpauth")), 0600);
    Json args = Json::object({{"path", Json(bad_source)}, {"replace", Json(true)}});
    Json reply = Json::parse(engine::call("importAuthorization", args.dump(), 10, nullptr));
    CHECK(reply["ok"].as_bool() == std::optional<bool>(false));
    CHECK_EQ(to_string(fs::read_file(saved)), std::string("existing-valid-sentinel"));
}

TEST(inspect_ipa_handles_fat_macho_slice_inside_prefix_and_overflow_offset) {
    auto write_synthetic_ipa = [](const std::string& path, const Bytes& macho_bytes) {
        std::string_view info_xml =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>"
            "<key>CFBundleIdentifier</key><string>com.test.fat</string>"
            "<key>CFBundleExecutable</key><string>FatApp</string>"
            "</dict></plist>\n";
        fs::File file = fs::File::create(path, 0600);
        zip::Writer writer(file);
        zip::FileOptions opts;
        opts.method = zip::kStored;
        writer.start_file("Payload/FatApp.app/Info.plist", opts);
        writer.write(view(info_xml));
        writer.start_file("Payload/FatApp.app/FatApp", opts);
        writer.write(macho_bytes);
        writer.finish();
    };

    // Case 1: Fat Mach-O with slice starting at offset 0x200 (< 4096 prefix) containing LC_ENCRYPTION_INFO_64 cryptid=1.
    Bytes fat_ok(0x2000, 0);
    // FAT_MAGIC (big-endian 0xcafebabe), nfat_arch = 1
    store_be32(fat_ok.data() + 0, 0xcafebabeu);
    store_be32(fat_ok.data() + 4, 1u);
    // fat_arch: cputype = CPU_TYPE_ARM64 (0x0100000c), cpusubtype = 0, offset = 0x200, size = 0x200, align = 9
    store_be32(fat_ok.data() + 8, 0x0100000cu);
    store_be32(fat_ok.data() + 16, 0x200u);
    store_be32(fat_ok.data() + 20, 0x200u);
    // Mach-O 64-bit little-endian header at 0x200: MH_MAGIC_64, ncmds=1, sizeofcmds=24
    store_le32(fat_ok.data() + 0x200, 0xfeedfacfu);
    store_le32(fat_ok.data() + 0x200 + 4, 0x0100000cu);
    store_le32(fat_ok.data() + 0x200 + 16, 1u);
    store_le32(fat_ok.data() + 0x200 + 20, 24u);
    // LC_ENCRYPTION_INFO_64 (0x2c) at 0x220: cmdsize=24, cryptoff=0x100, cryptsize=0x100, cryptid=1
    store_le32(fat_ok.data() + 0x220, 0x2cu);
    store_le32(fat_ok.data() + 0x224, 24u);
    store_le32(fat_ok.data() + 0x228, 0x100u);
    store_le32(fat_ok.data() + 0x22c, 0x100u);
    store_le32(fat_ok.data() + 0x230, 1u);

    std::string dir = test::temp_dir();
    std::string ok_ipa = fs::join(dir, "fat_prefix.ipa");
    write_synthetic_ipa(ok_ipa, fat_ok);
    Json ok_info = engine::inspect_ipa(ok_ipa);
    CHECK(ok_info["encrypted"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(ok_info["encryptedImages"].as_array()->size(), size_t(1));

    // Case 2: Fat Mach-O with two slices whose headers overlap in the 64 KiB read window
    // (slice 0 at 0x1000 with cryptid=0, slice 1 at 0x1400 with cryptid=1).
    Bytes fat_overlap(0x2000, 0);
    store_be32(fat_overlap.data() + 0, 0xcafebabeu);
    store_be32(fat_overlap.data() + 4, 2u);
    store_be32(fat_overlap.data() + 8, 0x0100000cu);
    store_be32(fat_overlap.data() + 16, 0x1000u);
    store_be32(fat_overlap.data() + 20, 0x400u);
    store_be32(fat_overlap.data() + 28, 0x0100000cu);
    store_be32(fat_overlap.data() + 36, 0x1400u);
    store_be32(fat_overlap.data() + 40, 0x400u);
    // Slice 0: decrypted (cryptid=0)
    store_le32(fat_overlap.data() + 0x1000, 0xfeedfacfu);
    store_le32(fat_overlap.data() + 0x1004, 0x0100000cu);
    store_le32(fat_overlap.data() + 0x1010, 1u);
    store_le32(fat_overlap.data() + 0x1014, 24u);
    store_le32(fat_overlap.data() + 0x1020, 0x2cu);
    store_le32(fat_overlap.data() + 0x1024, 24u);
    store_le32(fat_overlap.data() + 0x1030, 0u);
    // Slice 1: encrypted (cryptid=1)
    store_le32(fat_overlap.data() + 0x1400, 0xfeedfacfu);
    store_le32(fat_overlap.data() + 0x1404, 0x0100000cu);
    store_le32(fat_overlap.data() + 0x1410, 1u);
    store_le32(fat_overlap.data() + 0x1414, 24u);
    store_le32(fat_overlap.data() + 0x1420, 0x2cu);
    store_le32(fat_overlap.data() + 0x1424, 24u);
    store_le32(fat_overlap.data() + 0x1430, 1u);
    std::string overlap_ipa = fs::join(dir, "fat_overlap.ipa");
    write_synthetic_ipa(overlap_ipa, fat_overlap);
    Json overlap_info = engine::inspect_ipa(overlap_ipa);
    CHECK(overlap_info["encrypted"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(overlap_info["encryption"]["slices"].as_array()->size(), size_t(2));

    // Case 3: Malformed Fat Mach-O with out-of-range huge slice offset (must not wrap or crash).
    Bytes fat_bad(0x2000, 0);
    store_be32(fat_bad.data() + 0, 0xcafebabeu);
    store_be32(fat_bad.data() + 4, 1u);
    store_be32(fat_bad.data() + 8, 0x0100000cu);
    store_be32(fat_bad.data() + 16, 0xffffff00u);
    store_be32(fat_bad.data() + 20, 0x200u);
    std::string bad_ipa = fs::join(dir, "fat_overflow.ipa");
    write_synthetic_ipa(bad_ipa, fat_bad);
    Json bad_info = engine::inspect_ipa(bad_ipa);
    CHECK(bad_info["encrypted"].is_null());
    CHECK(bad_info["encryptedImages"].as_array()->empty());
}

TEST(dispatcher_manages_iphone_keys_and_preserves_non_auth_decrypt_errors) {
    std::string dir = test::temp_dir();
    std::string state = fs::join(dir, "state");
    Json config = Json::object({{"stateDir", state},
                                {"cacheDir", fs::join(dir, "cache")},
                                {"hardwareMac", "02:11:22:33:44:55"},
                                {"passphrase", "0123456789abcdef-test"}});
    CHECK(Json::parse(engine::init(config.dump()))["ok"].as_bool() == std::optional<bool>(true));

    // Import 16-byte iPhone key.
    std::string key_file = fs::join(dir, "iphone.bin");
    Bytes key(16, 0x5a);
    fs::write_file(key_file, key, 0600);
    Json import_args = Json::object({{"path", Json(key_file)}, {"replace", Json(true)}});
    Json imported = Json::parse(engine::call("importAuthorization", import_args.dump(), 20, nullptr));
    CHECK(imported["ok"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(*imported["value"]["kind"].as_string(), std::string("iphone"));

    Json status = Json::parse(engine::call("authorizationStatus", "", 21, nullptr));
    CHECK(status["value"]["available"].as_bool() == std::optional<bool>(true));
    CHECK(status["value"]["mac"].as_bool() == std::optional<bool>(false));
    CHECK_EQ(status["value"]["iphoneKeys"].as_u64().value_or(0), uint64_t(1));
    CHECK(status["value"]["bytes"].is_null());

    // Even if a corrupt Mac authorization file exists, environmentStatus still reports authorization ok.
    std::string mac_saved = fairplay::authorization_saved_path(state);
    fs::create_dir_all(fs::parent(mac_saved), 0700);
    fs::write_file(mac_saved, view(std::string_view("corrupt-mac-auth")), 0600);
    Json env = Json::parse(engine::call("environmentStatus", "", 22, nullptr));
    CHECK(env["value"]["authorization"]["ok"].as_bool() == std::optional<bool>(true));

    // Non-auth decrypt failure (missing input IPA) must not be masked by fallback to iPhone key.
    Json dec_args = Json::object({{"input", fs::join(dir, "does-not-exist.ipa")},
                                  {"output", fs::join(dir, "out.ipa")}});
    Json dec_reply = Json::parse(engine::call("decrypt", dec_args.dump(), 23, nullptr));
    CHECK(dec_reply["ok"].as_bool() == std::optional<bool>(false));
    CHECK(*dec_reply["error"]["kind"].as_string() != "ModelRequired");

    Json removed = Json::parse(engine::call("removeAuthorization", "", 24, nullptr));
    CHECK(removed["value"]["removed"].as_bool() == std::optional<bool>(true));
    CHECK_EQ(removed["value"]["iphoneKeys"].as_u64().value_or(0), uint64_t(1));
    Json after = Json::parse(engine::call("authorizationStatus", "", 25, nullptr));
    CHECK(after["value"]["available"].as_bool() == std::optional<bool>(false));
}
