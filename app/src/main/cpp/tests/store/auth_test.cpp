// Port of auth.rs and adi/mod.rs tests plus fake-sender provisioning checks.
#include "store/adi_protocol.h"
#include "store/auth.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {
std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}
Response bag_response(std::string_view xml) { return text_response(200, xml); }
}  // namespace

TEST(auth_missing_legacy_bag_keys_use_validated_endpoints) {
    SapConfig config = sap_config_from_bag_response(bag_response(R"(<plist version="1.0"><dict><key>urlBag</key><dict/></dict></plist>)"));
    CHECK_EQ(config.setup_url.str(), "https://fpinit.itunes.apple.com/v1/signSapSetup/legacy");
    CHECK_EQ(config.certificate_url.str(), "https://s.mzstatic.com/sap/setupCert.plist");
    CHECK_EQ(config.version, 200u);
    CHECK_EQ(config.auth_endpoint.path(), "/WebObjects/MZFinance.woa/wa/authenticate/");
    CHECK_EQ(config.amd_finish_url.str(), "https://auth.itunes.apple.com/auth/v1/otp/1.5/finish");
    CHECK(error_of([] {
              sap_config_from_bag_response(bag_response(
                  R"(<plist version="1.0"><dict><key>urlBag</key><dict><key>sign-sap-setup</key><string>http://invalid.test</string></dict></dict></plist>)"));
          }) != "<no error>");
    CHECK_EQ(error_of([] {
                 sap_config_from_bag_response(bag_response(
                     R"(<plist version="1.0"><dict><key>sign-sap-version</key><string>x</string></dict></plist>)"));
             }),
             "invalid SAP version in bag: invalid digit found in string");
}

TEST(auth_bag_ignores_unrelated_binary_values) {
    SapConfig config = sap_config_from_bag_response(bag_response(
        R"(<plist version="1.0"><dict><key>urlBag</key><dict/><key>unrelatedCertificate</key><data>AQID</data></dict></plist>)"));
    CHECK_EQ(config.version, 200u);
}

TEST(auth_normalizes_pasted_codes_and_rejects_non_ascii_digits) {
    CHECK_EQ(normalize_auth_code(" \x1b[200~123 456\n\x1b[201~ "), "123456");
    CHECK_EQ(normalize_auth_code(""), "");
    CHECK_EQ(error_of([] { normalize_auth_code("\xEF\xBC\x91\xEF\xBC\x92\xEF\xBC\x93\xEF\xBC\x94\xEF\xBC\x95\xEF\xBC\x96"); }),
             "2FA code must contain exactly six digits");
    CHECK(error_of([] { normalize_auth_code("\x1b[200~123456"); }) != "<no error>");
    CHECK_EQ(normalize_auth_code("12\xE3\x80\x80" "3456"), "123456");  // ideographic space
}

TEST(auth_routes_phone_ids_without_rewriting_them) {
    CHECK_EQ(std::string(phone_number_storefront(" +86 139-1234-5678 ")), "143465");
    CHECK_EQ(std::string(phone_number_storefront("+919123456789")), "143467");
    CHECK_EQ(std::string(phone_number_storefront("9123456789")), "143467");
    CHECK(phone_number_storefront("person@example.test") == nullptr);
    CHECK(phone_number_storefront("+13912345678") == nullptr);
}

TEST(auth_redirect_rejects_foreign_hosts_and_downgrades) {
    Url base = Url::parse("https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    validate_auth_endpoint(base);
    resolve_auth_redirect(base, "https://p45-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    CHECK(error_of([&] { resolve_auth_redirect(base, "https://evil.example/WebObjects/MZFinance.woa/wa/authenticate/"); }) ==
          "invalid authentication redirect: unsupported authentication endpoint");
    CHECK(error_of([&] { resolve_auth_redirect(base, "http://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/"); }) ==
          "invalid authentication redirect: invalid authentication endpoint");
    CHECK(error_of([&] {
              resolve_auth_redirect(base, "https://buy.itunes.apple.com:444/WebObjects/MZFinance.woa/wa/authenticate/");
          }) != "<no error>");
    CHECK_EQ(error_of([&] { resolve_auth_redirect(base, "  "); }), "invalid authentication redirect location");
}

TEST(auth_bag_fields_decode_from_plist_names) {
    SapConfig config = sap_config_from_bag_response(bag_response(
        R"(<plist version="1.0"><dict><key>urlBag</key><dict><key>authenticateAccount</key><string>https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate</string><key>sign-sap-setup</key><string>https://fpinit.itunes.apple.com/v1/signSapSetup/legacy</string><key>sign-sap-setup-cert</key><string>https://s.mzstatic.com/sap/setupCert.plist</string><key>sign-sap-version</key><string>200</string></dict></dict></plist>)"));
    CHECK_EQ(config.auth_endpoint.str(), "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
}

TEST(auth_flat_ix6_bag_preserves_native_auth_endpoint_and_amd_finish_url) {
    SapConfig config = sap_config_from_bag_response(bag_response(
        R"(<plist version="1.0"><dict><key>authenticateAccount</key><string>https://auth.itunes.apple.com/auth/v1/native</string><key>amd-finish-provisioning</key><string>https://auth.itunes.apple.com/auth/v1/otp/1.5/finish</string><key>sign-sap-setup</key><string>https://fpinit.itunes.apple.com/v1/signSapSetup/legacy</string><key>sign-sap-setup-cert</key><string>https://s.mzstatic.com/sap/setupCert.plist</string><key>sign-sap-version</key><string>200</string><key>unrelatedData</key><data>AQID</data></dict></plist>)"));
    CHECK_EQ(config.auth_endpoint.str(), "https://auth.itunes.apple.com/auth/v1/native");
    CHECK_EQ(config.amd_finish_url.str(), "https://auth.itunes.apple.com/auth/v1/otp/1.5/finish");
    validate_auth_endpoint(Url::parse("https://auth.itunes.apple.com/auth/v1/native/fast"));
    CHECK(error_of([] { validate_auth_endpoint(Url::parse("https://auth.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate")); }) !=
          "<no error>");
    CHECK(error_of([] { validate_auth_endpoint(Url::parse("https://buy.itunes.apple.com/auth/v1/native")); }) != "<no error>");
}

TEST(auth_bag_type_errors_are_reported_like_serde) {
    CHECK(error_of([] {
              sap_config_from_bag_response(bag_response(
                  R"(<plist version="1.0"><dict><key>authenticateAccount</key><integer>1</integer></dict></plist>)"));
          }).starts_with("failed to decode property list: "));
    CHECK(error_of([] { sap_config_from_bag_response(bag_response("<html>down</html>")); }) ==
          "unexpected response from Apple (HTTP 200): down");
}

TEST(adi_validates_finish_provisioning_urls) {
    validate_finish_url(Url::parse(kDefaultFinishProvisioningUrl));
    CHECK_EQ(error_of([] { validate_finish_url(Url::parse("http://auth.itunes.apple.com/auth/v1/otp/1.5/finish")); }),
             "unsupported ADI provisioning endpoint: invalid HTTPS URL");
    CHECK_EQ(error_of([] { validate_finish_url(Url::parse("https://evil.example/auth/v1/otp/1.5/finish")); }),
             "unsupported ADI provisioning host evil.example");
}

TEST(adi_parses_customer_message_amd_actions) {
    CHECK_EQ_V(std::string(amd_action_from_customer_message("AMD-Action:SP").value_or("")), "SP");
    CHECK_EQ_V(std::string(amd_action_from_customer_message("AMD-Action:RP").value_or("")), "RP");
    CHECK_EQ_V(std::string(amd_action_from_customer_message("AMD-Action:volumeStoreDownloadProduct:SP").value_or("")), "SP");
    CHECK(!amd_action_from_customer_message("MZFinance.BadLogin.Configurator_message"));
}

TEST(adi_matches_only_store_amd_origins) {
    for (const char* valid : {"https://auth.itunes.apple.com/auth/v1/native",
                              "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct",
                              "https://p36-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct",
                              "https://downloaddispatch.itunes.apple.com/WebObjects/DownloadDispatch.woa/wa/ent/download"}) {
        CHECK(is_store_amd_url(Url::parse(valid)));
    }
    for (const char* invalid : {"http://auth.itunes.apple.com/auth/v1/native", "https://init.itunes.apple.com/bag.xml?ix=6",
                                "https://itunes.apple.com/search?term=test",
                                "https://pxx-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct"}) {
        CHECK(!is_store_amd_url(Url::parse(invalid)));
    }
}

TEST(adi_send_store_request_services_sp_challenge_and_retries_with_fresh_proof) {
    auto state = std::make_shared<FakeAmdState>();
    state->provisioned = false;
    set_amd_provider_factory([state](const std::string&) { return std::make_unique<FakeAmdProvider>(state); });
    std::vector<Request> sent;
    Sender sender = [&](const Request& request) -> Response {
        sent.push_back(request);
        if (request.url.path().ends_with("/finish")) {
            Plist body = Plist::parse(*request.body);
            CHECK_EQ_V(*body.get("clientData")->as_string(), base64_encode(view(std::string_view("cpim"))));
            CHECK_EQ_V(*body.get("guid")->as_string(), "AABBCCDDEEFF");
            return plist_response(200, dict({{"settingInfo", Plist(base64_encode(view(std::string_view("ptm"))))},
                                             {"transportKey", Plist(to_bytes("tk"))}}));
        }
        if (sent.size() == 1) {
            return text_response(200, "", {{"X-Apple-AMD-Action", "SP"}, {"X-Apple-AMD-Data", base64_encode(view(std::string_view("spim")))}});
        }
        return plist_response(200, dict({{"status", Plist(0)}}));
    };
    Request request;
    request.method = "POST";
    request.url = Url::parse("https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct");
    request.headers.set(kAmdHeader, "stale");
    Response response =
        send_store_request_with_amd(std::string("/unused"), {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF}, sender, request);
    set_amd_provider_factory(nullptr);
    CHECK_EQ(response.status, 200);
    CHECK_EQ(sent.size(), size_t(3));
    CHECK(!sent[0].headers.contains(kAmdHeader));  // unprovisioned: stale header removed
    CHECK_EQ(sent[1].url.str(), kDefaultFinishProvisioningUrl);
    CHECK_EQ_V(sent[2].headers.get(kAmdHeader).value_or(""), "AMD");
    CHECK_EQ_V(sent[2].headers.get(kAmdMHeader).value_or(""), "AMDM");
    CHECK_EQ(to_string(state->last_spim), "spim");
    CHECK_EQ(state->end_calls, 1);
}

TEST(adi_repeated_actions_are_bounded) {
    auto state = std::make_shared<FakeAmdState>();
    set_amd_provider_factory([state](const std::string&) { return std::make_unique<FakeAmdProvider>(state); });
    int calls = 0;
    Sender sender = [&](const Request&) -> Response {
        ++calls;
        return plist_response(200, dict({{"customerMessage", Plist("AMD-Action:RP")}}));
    };
    Request request;
    request.method = "POST";
    request.url = Url::parse("https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct");
    try {
        send_store_request_with_amd(std::string("/unused"), {}, sender, request);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::DeviceProvisioningRequired));
        CHECK_EQ(error.field("action"), "RP");
        CHECK_EQ(error.full(), "Apple requested an unhandled or repeated Store AMD action (X-Apple-AMD-Action: RP)");
    }
    set_amd_provider_factory(nullptr);
    CHECK_EQ(calls, 3);
    CHECK_EQ(state->erase_calls, 2);
}

TEST(adi_without_state_directory_or_store_origin_sends_once) {
    int calls = 0;
    Sender sender = [&](const Request& request) -> Response {
        ++calls;
        CHECK(!request.headers.contains(kAmdHeader));
        return text_response(200, "");
    };
    Request request = Request::get(Url::parse("https://init.itunes.apple.com/bag.xml"));
    send_store_request_with_amd(std::string("/unused"), {}, sender, request);
    request.url = Url::parse("https://buy.itunes.apple.com/x");
    send_store_request_with_amd(std::nullopt, {}, sender, request);
    CHECK_EQ(calls, 2);
}

TEST(adi_provisioning_failure_destroys_session) {
    auto state = std::make_shared<FakeAmdState>();
    FakeAmdProvider provider(state);
    Sender sender = [](const Request&) { return text_response(503, ""); };
    CHECK_EQ(error_of([&] {
                 provision_store(sender, "GUID", provider, Url::parse(kDefaultFinishProvisioningUrl),
                                 base64_encode(view(std::string_view("spim"))));
             }),
             "Store ADI provisioning endpoint returned HTTP 503");
    CHECK_EQ(state->destroy_calls, 1);
    Sender missing = [](const Request&) { return plist_response(200, dict({{"settingInfo", Plist("")}})); };
    CHECK_EQ(error_of([&] {
                 provision_store(missing, "GUID", provider, Url::parse(kDefaultFinishProvisioningUrl),
                                 base64_encode(view(std::string_view("spim"))));
             }),
             "settingInfo decoded to empty bytes");
    CHECK_EQ(error_of([&] { provision_store(missing, "GUID", provider, Url::parse(kDefaultFinishProvisioningUrl), " "); }),
             "invalid Store provisioning challenge length");
}
