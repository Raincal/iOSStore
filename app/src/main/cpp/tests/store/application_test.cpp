// Port of application/{account,library}.rs tests plus store_api workflows
// (account JSON, logout, SAP bag, end-to-end download with fake HTTP + ADI).
#include <atomic>

#include "adi/adi_machine.h"
#include "core/config.h"
#include "core/operation.h"
#include "store/adi_protocol.h"
#include "store/application.h"
#include "store/state.h"
#include "store/store_api.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

constexpr const char* kPassphrase = "fixture-passphrase-0123456789";

std::string configure() {
    std::string state = test::temp_dir();
    EngineConfig engine;
    engine.state_dir = state;
    engine.cache_dir = test::temp_dir();
    engine.hardware_mac = "00:01:02:03:04:05";
    engine.passphrase = kPassphrase;
    set_config(engine);
    return state;
}

Account fixture(std::string email, std::string dsid, std::string storefront, std::string token) {
    Account account;
    account.email = std::move(email);
    account.directory_services_id = std::move(dsid);
    account.store_front = std::move(storefront);
    account.password_token = std::move(token);
    return account;
}

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

FakeResponse plist_reply(std::string_view json) {
    FakeResponse reply;
    reply.status = 200;
    reply.headers = {{"Content-Type", "application/x-apple-plist"}};
    reply.body = Plist::from_json(Json::parse(json)).to_xml();
    return reply;
}

}  // namespace

TEST(application_missing_account_does_not_start_backend_resource_preparation) {
    configure();
    ScopedClient client([](const RecordedRequest&) { return respond(500, ""); });
    CHECK_EQ(error_of([] { purchases(1, 10); }), "account not found in keychain");
    CHECK_EQ(error_of([] { versions(42, ""); }), "account not found in keychain");
    CHECK_EQ(error_of([] { purchase(42, ""); }), "account not found in keychain");
    CHECK(client->requests().empty());
    CHECK(!load_account());
}

TEST(application_desktop_refresh_pins_account_and_storefront_while_allowing_token_rotation) {
    Account before = fixture("fixture@example.invalid", "123", "143441", "");
    Account after = fixture("FIXTURE@example.invalid", "123", "143441", "rotated-fixture-token");
    op::Operation().run([&] { require_same_identity(before, after); });
    after.store_front = "143444";
    try {
        op::Operation().run([&] { require_same_identity(before, after); });
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AccountChanged));
    }
    require_same_identity(before, after);
}

TEST(application_refresh_reuses_token_rotated_by_concurrent_caller) {
    configure();
    ApplicationContext context = application_context();
    AccountStore accounts = context.accounts();
    Account stale = fixture("fixture@example.invalid", "123", "143441", "old-token");
    accounts.save(fixture("fixture@example.invalid", "123", "143441", "fresh-token"));
    int login_calls = 0;
    Account result = refresh_with(accounts, stale, [&] {
        ++login_calls;
        return Account();
    });
    CHECK_EQ(login_calls, 0);
    CHECK_EQ(result.password_token, "fresh-token");
}

TEST(application_refresh_aborts_if_stored_account_identity_changed) {
    configure();
    AccountStore accounts = application_context().accounts();
    Account before = fixture("first@example.invalid", "123", "143441", "old-token");
    accounts.save(fixture("second@example.invalid", "999", "143441", "other-token"));
    int login_calls = 0;
    try {
        op::Operation().run([&] {
            refresh_with(accounts, before, [&] {
                ++login_calls;
                return Account();
            });
        });
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AccountChanged));
    }
    CHECK_EQ(login_calls, 0);
}

TEST(application_identity_validation_keeps_identifier_precedence_without_accepting_missing_ids) {
    CHECK(error_of([] { AppIdentity().validate(); }) != "<no error>");
    CHECK(error_of([] { AppIdentity{0, std::nullopt, std::nullopt}.validate(); }) != "<no error>");
    AppIdentity{42, std::nullopt, std::nullopt}.validate();
    AppIdentity{-1, std::string("com.example.app"), std::nullopt}.validate();
}

TEST(application_retry_download_refreshes_once_and_purchases_when_licensing) {
    Account account = fixture("a@example.invalid", "1", "143441", "old");
    int refreshes = 0, attempts = 0;
    auto refresh = [&](const Account& current) {
        ++refreshes;
        Account next = current;
        next.password_token = "new";
        return next;
    };
    auto [output, purchased] = retry_download<std::string>(
        account, true, refresh, [&](const Account& current, bool& purchase_required, bool& purchased_flag) -> std::string {
            ++attempts;
            if (attempts == 1) bail(ErrorKind::PasswordTokenExpired, "password token is expired");
            CHECK_EQ(current.password_token, "new");
            if (attempts == 2) bail(ErrorKind::LicenseRequired, "a license is required for this app");
            CHECK(purchase_required);
            purchase_required = false;
            purchased_flag = true;
            return "done";
        });
    CHECK_EQ(output, "done");
    CHECK(purchased);
    CHECK_EQ(refreshes, 1);
    CHECK_EQ(attempts, 3);
    // Without licensing, LicenseRequired surfaces immediately.
    int tries = 0;
    try {
        retry_download<std::string>(account, false, refresh, [&](const Account&, bool&, bool&) -> std::string {
            ++tries;
            bail(ErrorKind::LicenseRequired, "a license is required for this app");
        });
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseRequired));
    }
    CHECK_EQ(tries, 1);
}

TEST(application_account_json_and_storefront_country) {
    Account account = fixture("person@example.test", "123", "143465-19,29", "secret-token");
    account.name = "Person";
    account.pod = "42";
    CHECK_EQ(account_json(account).dump(),
             R"({"country":"CN","directoryServicesId":"123","email":"person@example.test","name":"Person","pod":"42","storeFront":"143465-19,29"})");
    account.store_front = "999999";
    CHECK(account_json(account).dump().find(R"("country":null)") != std::string::npos);
    CHECK_EQ(country_code_from_storefront("143441-1,29").value_or(""), "US");
    CHECK(!country_code_from_storefront("999999"));
}

TEST(application_logout_removes_account_and_cookie_jar) {
    std::string state = configure();
    logout();  // missing account is fine
    application_context().accounts().save(fixture("person@example.test", "123", "143441-1,29", "token"));
    write_text(fs::join(state, kCookieJarFileName), "[]");
    CHECK_EQ_V(load_account()->email, "person@example.test");
    logout();
    CHECK(!load_account());
    CHECK(!fs::exists(fs::join(state, kCookieJarFileName)));
    CHECK(!fs::exists(fs::join(state, "account")));
}

TEST(application_credential_unlock_required_without_passphrase) {
    std::string state = configure();
    EngineConfig engine = config();
    engine.passphrase.clear();
    set_config(engine);
    try {
        load_account();
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::CredentialUnlockRequired));
    }
    configure();
}

TEST(application_fetch_sap_config_reads_ix6_bag) {
    configure();
    ScopedClient client([](const RecordedRequest& request) {
        CHECK_EQ(request.url, "https://init.itunes.apple.com/bag.xml?ix=6&guid=000102030405");
        CHECK(!request.follow_redirects);
        CHECK_EQ(request.headers.get("Accept").value_or(""), "application/xml");
        return respond(
            200,
            R"(<plist version="1.0"><dict><key>authenticateAccount</key><string>https://auth.itunes.apple.com/auth/v1/native</string><key>sign-sap-version</key><string>200</string></dict></plist>)");
    });
    SapConfig sap = fetch_sap_config();
    CHECK_EQ(sap.auth_endpoint.str(), "https://auth.itunes.apple.com/auth/v1/native");
    CHECK_EQ(sap.version, 200u);
    CHECK_EQ(client->requests().size(), size_t(1));
}

TEST(application_download_end_to_end_with_fake_store) {
    std::string state = configure();
    application_context().accounts().save([] {
        Account account = fixture("person@example.test", "123456", "143441-1,29", "token");
        account.pod = "42";
        return account;
    }());
    auto amd = std::make_shared<FakeAmdState>();
    set_amd_provider_factory([amd](const std::string&) { return std::make_unique<FakeAmdProvider>(amd); });

    std::string ipa_path = fs::join(test::temp_dir(), "store.ipa");
    write_zip(ipa_path,
              {{"Payload/App.app/Info.plist",
                to_bytes(R"(<plist version="1.0"><dict><key>CFBundleExecutable</key><string>App</string><key>CFBundleSupportedPlatforms</key><array><string>iPhoneOS</string></array></dict></plist>)")},
               {"Payload/App.app/App", to_bytes("executable")}});
    Bytes ipa = fs::read_file(ipa_path);
    std::atomic<int> product_calls{0};
    ScopedClient client([&](const RecordedRequest& request) -> FakeResponse {
        const std::string& url = request.url;
        if (url.starts_with("https://itunes.apple.com/lookup?")) {
            return respond(200,
                           R"({"resultCount":1,"results":[{"trackId":42,"bundleId":"com.example.app","trackName":"Fixture","version":"1.2.3","price":0,"supportedDevices":["iPhone6"]}]})");
        }
        if (url.starts_with("https://init.itunes.apple.com/bag.xml")) return plist_reply(R"({"urlBag": {}})");
        if (url.starts_with("https://p42-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct")) {
            product_calls++;
            CHECK_EQ(request.headers.get("X-Apple-AMD").value_or(""), "AMD");
            CHECK_EQ(request.headers.get("X-Apple-AMD-M").value_or(""), "AMDM");
            FakeResponse reply = plist_reply(
                R"({"songList": [{"URL": "https://iosapps.itunes.apple.com/app.ipa", "sinfs": [{"id": 0, "sinf": "AQID"}], "metadata": {"itemId": 42, "softwareVersionBundleId": "com.example.app", "softwareVersionExternalIdentifier": "101", "bundleShortVersionString": "1.2.3"}}]})");
            // "sinf" must be data, not a string: rewrite via Plist.
            Plist value = Plist::parse(reply.body);
            Plist* item = &(*value.get("songList")->as_array())[0];
            Plist sinf = Plist::dictionary();
            sinf.set("id", Plist(int64_t(0)));
            sinf.set("sinf", Plist(to_bytes("sinf-bytes")));
            item->set("sinfs", Plist(Plist::Array{sinf}));
            reply.body = value.to_xml();
            return reply;
        }
        if (url == "https://iosapps.itunes.apple.com/app.ipa") {
            FakeResponse reply;
            reply.status = 200;
            reply.body = ipa;
            return reply;
        }
        CHECK(false);
        return respond(404, "");
    });
    std::string output_dir = test::temp_dir();
    DownloadRequest request;
    request.app_id = 42;
    request.external_version_id = "101";
    request.output_dir = output_dir;
    std::vector<op::Stage> stages;
    op::Operation operation([&](const op::Progress& progress) {
        if (stages.empty() || stages.back() != progress.stage) stages.push_back(progress.stage);
    });
    DownloadResult result = operation.run([&] { return download(request); });
    set_amd_provider_factory(nullptr);
    CHECK_EQ(result.output, fs::join(output_dir, "com.example.app_42_1.2.3.ipa"));
    CHECK(!result.purchased);
    CHECK_EQ(product_calls.load(), 1);
    zip::Archive archive = zip::Archive::open_file(result.output);
    CHECK_EQ(to_string(archive.read("Payload/App.app/App")), "executable");
    CHECK_EQ(to_string(archive.read("Payload/App.app/SC_Info/App.sinf")), "sinf-bytes");
    Plist metadata = Plist::parse(archive.read("iTunesMetadata.plist"));
    CHECK_EQ_V(*metadata.get("apple-id")->as_string(), "person@example.test");
    CHECK(std::find(stages.begin(), stages.end(), op::Stage::Downloading) != stages.end());
    // No partial files or checkpoints left behind.
    for (const std::string& name : fs::list_dir(output_dir)) CHECK_EQ(name, "com.example.app_42_1.2.3.ipa");
    // A second download refuses to replace the published IPA under a transfer identity.
    CHECK(error_of([&] {
              set_amd_provider_factory([amd](const std::string&) { return std::make_unique<FakeAmdProvider>(amd); });
              op::Operation().run([&] { download(request); });
          }) != "<no error>");
    set_amd_provider_factory(nullptr);
}
