// Port of store_login.rs tests (FixtureBackend, native backend, AMD provisioning).
#include "store/adi_protocol.h"
#include "store/store_login.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

Response fixture_response(int status, std::string_view body) {
    return text_response(status, body, {{"x-set-apple-store-front", "143441-1,29"}});
}

SapConfig fixture_config(const char* endpoint) {
    return SapConfig{Url::parse(endpoint), Url::parse(kDefaultFinishProvisioningUrl),
                     Url::parse("https://fpinit.itunes.apple.com/setup"), Url::parse("https://s.mzstatic.com/cert"), 200};
}

class FixtureBackend final : public AuthenticationBackend {
public:
    explicit FixtureBackend(std::vector<Response> responses) : responses_(std::move(responses)) {}
    HardwareId hardware_id() const override { return {0, 1, 2, 3, 4, 5}; }
    SapConfig sap_config() const override {
        return fixture_config("https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    }
    Response send_authentication(const BackendRequest& request, const ActionSigner&) const override {
        CHECK_EQ(request.method, "POST");
        CHECK(request.no_redirects);
        CHECK_EQ((*request.parameters)["guid"].str(), "000102030405");
        seen.emplace_back(request.url, (*request.parameters)["attempt"].str());
        Response response = responses_.front();
        responses_.erase(responses_.begin());
        return response;
    }
    mutable std::vector<std::pair<std::string, std::string>> seen;

private:
    mutable std::vector<Response> responses_;
};

LoginInput fixture_input(std::string code = "") { return LoginInput("test@example.com", "secret", std::move(code)); }

ActionSigner signer_returning(Bytes signature) {
    return [signature](BytesView) { return signature; };
}

const char* kSuccess =
    R"(<plist version="1.0"><dict><key>passwordToken</key><string>token</string><key>dsPersonId</key><string>123</string><key>accountInfo</key><dict><key>appleId</key><string>test@example.com</string></dict></dict></plist>)";

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

}  // namespace

TEST(login_retries_invalid_credentials_then_saves_account) {
    FixtureBackend backend({
        fixture_response(200, R"(<plist version="1.0"><dict><key>failureType</key><string>-5000</string></dict></plist>)"),
        fixture_response(
            200,
            R"(<plist version="1.0"><dict><key>passwordToken</key><string>token</string><key>dsPersonId</key><string>123</string><key>accountInfo</key><dict><key>appleId</key><string>test@example.com</string><key>address</key><dict><key>firstName</key><string>Test</string><key>lastName</key><string>User</string></dict></dict></dict></plist>)"),
    });
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore accounts(memory);
    Account account = login_with_signer(backend, accounts, fixture_input(), signer_returning({1}));
    CHECK_EQ(account.name, "Test User");
    CHECK_EQ(account.password_token, "token");
    CHECK_EQ(account.store_front, "143441-1,29");
    CHECK_EQ(account.password, "secret");
    CHECK_EQ_V(accounts.load().directory_services_id, "123");
    CHECK_EQ(backend.seen[0].second, "1");
    CHECK_EQ(backend.seen[1].second, "2");
}

TEST(login_reports_two_factor_challenge_without_saving) {
    FixtureBackend backend({fixture_response(
        200,
        R"(<plist version="1.0"><dict><key>customerMessage</key><string>MZFinance.BadLogin.Configurator_message</string></dict></plist>)")});
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore accounts(memory);
    try {
        login_with_signer(backend, accounts, fixture_input(), signer_returning({1}));
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthCodeRequired));
        CHECK_EQ(error.full(), "2FA code is required");
    }
    CHECK(!accounts.load_optional());
    FixtureBackend with_code({fixture_response(
        200,
        R"(<plist version="1.0"><dict><key>customerMessage</key><string>MZFinance.BadLogin.Configurator_message</string></dict></plist>)")});
    CHECK_EQ(error_of([&] { login_with_signer(with_code, accounts, fixture_input("123456"), signer_returning({1})); }),
             "Apple did not complete verification; try a fresh 2FA code");
}

TEST(login_follows_allowlisted_store_pod_without_incrementing_attempt) {
    Response redirect = fixture_response(302, "");
    redirect.headers["location"] = "https://p1-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/";
    FixtureBackend backend({redirect, fixture_response(200, kSuccess)});
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    login_with_signer(backend, accounts, fixture_input(), signer_returning({1}));
    CHECK_EQ(backend.seen[0].second, "1");
    CHECK_EQ(backend.seen[1].second, "1");
    CHECK(backend.seen[1].first.starts_with("https://p1-buy.itunes.apple.com/"));
}

TEST(login_decodes_populated_credential_error_without_retrying) {
    FixtureBackend backend({fixture_response(
        403,
        R"(<plist version="1.0"><dict><key>failureType</key><string>2034</string><key>customerMessage</key><string>credentials expired</string></dict></plist>)")});
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    CHECK_EQ(error_of([&] { login_with_signer(backend, accounts, fixture_input(), signer_returning({1})); }),
             "Apple authentication failed: credentials expired");
    CHECK_EQ(backend.seen.size(), size_t(1));
}

TEST(login_retries_retryable_status_then_reports_attempts) {
    FixtureBackend backend({fixture_response(503, "busy"), fixture_response(503, "busy"), fixture_response(503, "busy")});
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    std::vector<std::chrono::milliseconds> sleeps;
    CHECK_EQ(error_of([&] {
                 login_with_config(backend, accounts, fixture_input(), backend.sap_config(), signer_returning({1}),
                                   [&](std::chrono::milliseconds delay) { sleeps.push_back(delay); });
             }),
             "authentication request failed after 3 attempts (HTTP 503, HTTP 503, HTTP 503)");
    CHECK_EQ(sleeps.size(), size_t(2));
    CHECK_EQ(sleeps[0].count(), int64_t(10000));
    CHECK_EQ(sleeps[1].count(), int64_t(20000));
}

TEST(login_honors_bounded_retry_after_date) {
    Response response = fixture_response(429, "too many requests");
    response.headers["retry-after"] = "Wed, 21 Oct 2015 07:28:00 GMT";
    auto now = at("2015-10-21T07:27:57Z");
    CHECK_EQ(retry_delay_at(response, 0, now).count(), int64_t(3000));
    response.headers["retry-after"] = "31";
    CHECK_EQ(error_of([&] { retry_delay_at(response, 0, now); }),
             "Apple requested a wait longer than 30 seconds; try again later");
    response.headers["retry-after"] = "0";
    CHECK_EQ(retry_delay_at(response, 0, now).count(), int64_t(1000));
    response.headers.erase("retry-after");
    CHECK_EQ(retry_delay_at(response, 2, now).count(), int64_t(30000));
}

TEST(login_honors_legacy_http_retry_after_dates) {
    auto now = at("1994-11-06T08:49:17Z");
    for (const char* date : {"Sunday, 06-Nov-94 08:49:37 GMT", "Sun Nov  6 08:49:37 1994"}) {
        Response response = fixture_response(429, "too many requests");
        response.headers["retry-after"] = date;
        CHECK_EQ(retry_delay_at(response, 0, now).count(), int64_t(20000));
    }
    Response response = fixture_response(429, "too many requests");
    response.headers["retry-after"] = "Saturday, 01-Jan-00 00:00:20 GMT";
    CHECK_EQ(retry_delay_at(response, 0, at("2000-01-01T00:00:00Z")).count(), int64_t(20000));
}

TEST(login_native_backend_builds_signed_store_request) {
    std::vector<Request> seen;
    NativeAuthenticationBackend backend =
        NativeAuthenticationBackend::with_sender({0, 1, 2, 3, 4, 5}, [&](const Request& request) -> Response {
            if (request.url.host() == "init.itunes.apple.com") {
                CHECK_EQ(request.url.str(), "https://init.itunes.apple.com/bag.xml?ix=6&guid=000102030405");
                CHECK(request.no_redirects);
                CHECK_EQ(request.headers.get("Accept").value_or(""), "application/xml");
                return fixture_response(
                    200,
                    R"(<plist version="1.0"><dict><key>urlBag</key><dict><key>authenticateAccount</key><string>https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate</string></dict></dict></plist>)");
            }
            seen.push_back(request);
            return fixture_response(200, kSuccess);
        });
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    Bytes signed_body;
    Account account = login_with_signer(backend, accounts, fixture_input(), [&](BytesView body) {
        signed_body.assign(body.begin(), body.end());
        return Bytes{1, 2, 3};
    });
    CHECK_EQ(account.directory_services_id, "123");
    CHECK_EQ(seen.size(), size_t(1));
    const Request& request = seen[0];
    CHECK_EQ(request.method, "POST");
    CHECK_EQ(request.url.str(), "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    CHECK(request.no_redirects);
    CHECK_EQ(request.timeout.value_or(Milliseconds(0)).count(), int64_t(30000));
    CHECK_EQ(request.headers.get("x-apple-actionsignature").value_or(""), "AQID");
    CHECK_EQ(request.headers.get("Content-Type").value_or(""), "application/x-www-form-urlencoded");
    CHECK_EQ(request.headers.get("User-Agent").value_or(""), kDefaultUserAgent);
    CHECK_EQ(request.headers.get("X-Apple-Client-Application").value_or(""), "me.majd.ipatool");
    CHECK_EQ(request.headers.get("Content-Length").value_or(""), std::to_string(request.body->size()));
    CHECK(equal(*request.body, signed_body));
    Plist body = Plist::parse(*request.body);
    CHECK_EQ_V(*body.get("appleId")->as_string(), "test@example.com");
    CHECK_EQ_V(*body.get("guid")->as_string(), "000102030405");
    CHECK_EQ_V(*body.get("password")->as_string(), "secret");
    CHECK_EQ_V(*body.get("attempt")->as_string(), "1");
    CHECK(*body.get("createSession")->as_bool());
    CHECK_EQ_V(*body.get("credentialSource")->as_integer(), int64_t(0));
    CHECK_EQ_V(*body.get("passwordSettings")->get("free")->as_string(), "always");
    // Keys are sorted like the pinned Store guest.
    const auto& entries = *body.as_dictionary();
    for (size_t i = 1; i < entries.size(); ++i) CHECK(entries[i - 1].first < entries[i].first);
}

TEST(login_native_auth_provisions_store_adi_and_reads_dsid_from_cookie_and_request_storefront) {
    struct State {
        std::vector<Response> responses;
        std::vector<std::tuple<std::string, std::optional<std::string>, std::optional<std::string>>> seen;
        std::shared_ptr<FakeAmdState> amd = std::make_shared<FakeAmdState>();
        int finish_calls = 0;
    };
    class Backend final : public AuthenticationBackend {
    public:
        explicit Backend(State& state) : state_(state) {}
        HardwareId hardware_id() const override { return {0, 1, 2, 3, 4, 5}; }
        SapConfig sap_config() const override { return fixture_config("https://auth.itunes.apple.com/auth/v1/native"); }
        Response send_authentication(const BackendRequest& request, const ActionSigner&) const override {
            state_.seen.emplace_back(request.headers.get("Content-Type").value_or(""), request.headers.get(kAmdHeader),
                                     request.headers.get(kAmdMHeader));
            Response response = state_.responses.front();
            state_.responses.erase(state_.responses.begin());
            return response;
        }
        std::unique_ptr<adi::AmdProvider> open_amd_provider() const override {
            return std::make_unique<FakeAmdProvider>(state_.amd);
        }
        Response send_amd_request(const Request& request) const override {
            CHECK_EQ(request.url.str(), kDefaultFinishProvisioningUrl);
            Plist body = Plist::parse(*request.body);
            CHECK_EQ_V(*body.get("guid")->as_string(), "000102030405");
            CHECK_EQ_V(*body.get("clientData")->as_string(), base64_encode(view(std::string_view("cpim"))));
            state_.finish_calls++;
            return text_response(
                200, std::format(R"(<plist version="1.0"><dict><key>settingInfo</key><string>{}</string><key>transportKey</key><string>{}</string></dict></plist>)",
                                 base64_encode(view(std::string_view("ptm-bytes"))), base64_encode(view(std::string_view("tk-bytes")))));
        }

    private:
        State& state_;
    };
    State state;
    state.amd->provisioned = false;
    state.responses.push_back(text_response(200, "", {{"x-apple-amd-action", "SP"},
                                                      {"x-apple-amd-data", base64_encode(view(std::string_view("server-spim")))}}));
    state.responses.push_back(text_response(
        200, R"(<plist version="1.0"><dict><key>passwordToken</key><string>native-token</string></dict></plist>)",
        {{"set-cookie", "mz_at0-987654321=opaque-cookie; Path=/; Secure"}, {"x-apple-request-store-front", "143465-19,29"}}));
    Backend backend(state);
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    Account account = login_with_signer(backend, accounts, fixture_input(), signer_returning({1, 2, 3}));
    CHECK_EQ(account.email, "test@example.com");
    CHECK_EQ(account.directory_services_id, "987654321");
    CHECK_EQ(account.store_front, "143465-19,29");
    CHECK_EQ(account.password_token, "native-token");
    CHECK_EQ(state.seen.size(), size_t(2));
    CHECK_EQ(std::get<0>(state.seen[0]), "application/x-apple-plist");
    CHECK(!std::get<1>(state.seen[0]));
    CHECK_EQ(std::get<1>(state.seen[1]).value_or(""), "AMD");
    CHECK_EQ(std::get<2>(state.seen[1]).value_or(""), "AMDM");
    CHECK_EQ(to_string(state.amd->last_spim), "server-spim");
    CHECK_EQ(state.finish_calls, 1);
}

TEST(login_surfaces_apple_dialog_error_without_password_token) {
    FixtureBackend backend({fixture_response(
        200,
        R"(<plist version="1.0"><dict><key>dialog</key><dict><key>message</key><string>Verification Required</string><key>explanation</key><string>Review your account on an Apple device.</string></dict></dict></plist>)")});
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    CHECK_EQ(error_of([&] { login_with_signer(backend, accounts, fixture_input(), signer_returning({1})); }),
             "Apple authentication failed: Verification Required: Review your account on an Apple device.");
}

TEST(login_validation_and_unusable_responses) {
    AccountStore accounts(std::make_shared<MemoryCredentials>());
    FixtureBackend empty({});
    CHECK_EQ(error_of([&] { login_with_signer(empty, accounts, LoginInput(" ", "x", ""), signer_returning({1})); }),
             "Apple ID and password are required");
    CHECK_EQ(error_of([&] { login_with_signer(empty, accounts, fixture_input("12345"), signer_returning({1})); }),
             "2FA code must contain exactly six digits");
    FixtureBackend no_storefront({text_response(200, kSuccess)});
    CHECK_EQ(error_of([&] { login_with_signer(no_storefront, accounts, fixture_input(), signer_returning({1})); }),
             "authentication response has no storefront header");
    FixtureBackend no_token({fixture_response(200, R"(<plist version="1.0"><dict/></plist>)")});
    CHECK_EQ(error_of([&] { login_with_signer(no_token, accounts, fixture_input(), signer_returning({1})); }),
             "Apple returned no usable authentication response (HTTP 200): missing account credentials or unexpected status");
    FixtureBackend disabled({fixture_response(
        200, R"(<plist version="1.0"><dict><key>customerMessage</key><string>Your account is disabled.</string></dict></plist>)")});
    CHECK_EQ(error_of([&] { login_with_signer(disabled, accounts, fixture_input(), signer_returning({1})); }),
             "account is disabled");
    FixtureBackend malformed({fixture_response(200, R"(<plist version="1.0"><dict><key>passwordToken</key><integer>1</integer></dict></plist>)")});
    CHECK(error_of([&] { login_with_signer(malformed, accounts, fixture_input(), signer_returning({1})); })
              .starts_with("unexpected response from Apple (HTTP 200): malformed authentication plist"));
    CHECK_EQ(dsid_from_set_cookies({"other=1", "mz_at_ssl-42=x"}).value_or(""), "42");
    CHECK(!dsid_from_set_cookies({"mz_at0-=x", "mz_at0-12a=x"}));
}
