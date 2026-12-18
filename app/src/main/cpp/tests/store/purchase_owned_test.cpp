// Port of store_purchase.rs, store_owned.rs and dmap.rs tests.
#include "store/dmap.h"
#include "store/store_owned.h"
#include "store/store_purchase.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

constexpr uint32_t kAppMedia = 131072;
constexpr uint32_t kMacMedia = 67108864;

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

Response plist_text(std::string_view body, int status = 200) {
    return text_response(status, body, {{"content-type", "application/x-apple-plist"}});
}

Account fixture_account() {
    Account account;
    account.directory_services_id = "123456";
    account.password_token = "token";
    account.store_front = "143441-1,29";
    return account;
}

App app_with(int64_t id, double price = 0) {
    App app;
    app.id = id;
    app.price = price;
    return app;
}

class PurchaseFixture final : public PurchaseBackend {
public:
    explicit PurchaseFixture(std::vector<Response> responses) : responses_(std::move(responses)) {}
    HardwareId hardware_id() const override { return {0, 1, 2, 3, 4, 5}; }
    Response send_purchase(const BackendRequest& request) const override {
        CHECK_EQ(request.method, "POST");
        CHECK_EQ(request.url, "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct");
        CHECK_EQ(request.headers.get("X-Dsid").value_or(""), "123456");
        CHECK_EQ(request.headers.get("X-Token").value_or(""), "token");
        CHECK_EQ(request.headers.get("X-Apple-Store-Front").value_or(""), "143441-1,29");
        CHECK(!request.no_redirects);
        CHECK_EQ((*request.parameters)["guid"].str(), "000102030405");
        CHECK_EQ((*request.parameters)["salableAdamId"].i64(), int64_t(1234));
        pricing.push_back((*request.parameters)["pricingParameters"].str());
        Response response = responses_.front();
        responses_.erase(responses_.begin());
        return response;
    }
    mutable std::vector<std::string> pricing;

private:
    mutable std::vector<Response> responses_;
};

const char* kPurchaseSuccess =
    R"(<plist version="1.0"><dict><key>jingleDocType</key><string>purchaseSuccess</string><key>status</key><integer>0</integer></dict></plist>)";

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}

Bytes item(uint32_t id, uint32_t media, uint8_t products, uint32_t timestamp) {
    return dmap::tag("mlit", concat({dmap::uint32("aeSI", id), dmap::uint32("aeMk", media), dmap::uint8("aeSS", products),
                                     dmap::uint32("asdp", timestamp)}));
}

}  // namespace

TEST(purchase_retries_arcade_pricing_after_temporary_unavailability) {
    PurchaseFixture backend({plist_text(R"(<plist version="1.0"><dict><key>failureType</key><string>2059</string></dict></plist>)"),
                             plist_text(kPurchaseSuccess)});
    purchase(backend, fixture_account(), app_with(1234), Platform::Iphone);
    CHECK_EQ(backend.pricing.size(), size_t(2));
    CHECK_EQ(backend.pricing[0], "STDQ");
    CHECK_EQ(backend.pricing[1], "GAME");
}

TEST(purchase_rejects_paid_apps_before_contacting_store) {
    PurchaseFixture backend({});
    try {
        purchase(backend, fixture_account(), app_with(1234, 1.0), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::PaidAppUnsupported));
        CHECK_EQ(error.field("price"), "1");
        CHECK_EQ(error.full(), "purchasing paid apps is not supported");
    }
    CHECK(backend.pricing.empty());
    CHECK_EQ(error_of([&] { purchase(backend, fixture_account(), app_with(0), std::nullopt); }),
             "an app ID is required to purchase a license");
}

TEST(purchase_exposes_expired_token_for_one_login_retry) {
    PurchaseFixture backend({plist_text(R"(<plist version="1.0"><dict><key>failureType</key><string>2034</string></dict></plist>)")});
    try {
        purchase(backend, fixture_account(), app_with(1234), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::PasswordTokenExpired));
        CHECK_EQ(error.full(), "failed to purchase item with param STDQ: password token is expired");
    }
    CHECK_EQ(backend.pricing.size(), size_t(1));
}

TEST(purchase_treats_plain_http_500_as_existing_license_after_other_errors) {
    PurchaseFixture backend({plist_text(R"(<plist version="1.0"><dict/></plist>)", 500)});
    try {
        purchase(backend, fixture_account(), app_with(1234), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseAlreadyExists));
    }
}

TEST(purchase_typed_failures) {
    PurchaseFixture subscription({plist_text(
        R"(<plist version="1.0"><dict><key>customerMessage</key><string>Subscription Required</string></dict></plist>)")});
    try {
        purchase(subscription, fixture_account(), app_with(1234), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::SubscriptionRequired));
    }
    PurchaseFixture failure({plist_text(
        R"(<plist version="1.0"><dict><key>failureType</key><string>1234</string><key>customerMessage</key><string>Nope</string></dict></plist>)")});
    try {
        purchase(failure, fixture_account(), app_with(1234), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::StorePurchaseError));
        CHECK_EQ(error.field("failure_type"), "1234");
        CHECK_EQ(error.field("customer_message"), "Nope");
        CHECK_EQ(error.full(), "failed to purchase item with param STDQ: Apple purchase failed: Nope");
    }
    PurchaseFixture owned({plist_text(R"(<plist version="1.0"><dict><key>failureType</key><string>5002</string></dict></plist>)")});
    try {
        purchase(owned, fixture_account(), app_with(1234), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseAlreadyExists));
    }
    PurchaseFixture unknown({plist_text(R"(<plist version="1.0"><dict><key>status</key><integer>1</integer></dict></plist>)")});
    CHECK_EQ(error_of([&] { purchase(unknown, fixture_account(), app_with(1234), std::nullopt); }),
             "failed to purchase item with param STDQ: failed to purchase app");
}

TEST(purchase_macos_does_not_retry_arcade_pricing) {
    PurchaseFixture backend({plist_text(R"(<plist version="1.0"><dict><key>failureType</key><string>2059</string></dict></plist>)")});
    CHECK(error_of([&] { purchase(backend, fixture_account(), app_with(1234), Platform::Macos); }) != "<no error>");
    CHECK_EQ(backend.pricing.size(), size_t(1));
}

TEST(purchase_native_wire_request) {
    std::vector<Request> seen;
    NativePurchaseBackend native = NativePurchaseBackend::with_sender({0, 1, 2, 3, 4, 5}, [&](const Request& request) {
        seen.push_back(request);
        return plist_text(kPurchaseSuccess);
    });
    purchase(native, fixture_account(), app_with(1234), Platform::Iphone);
    CHECK_EQ(seen.size(), size_t(1));
    const Request& request = seen[0];
    CHECK(!request.no_redirects);
    CHECK_EQ(request.method, "POST");
    CHECK_EQ(request.url.str(), "https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/buyProduct");
    std::vector<std::pair<std::string, std::string>> headers;
    for (const auto& [name, value] : request.headers.items()) headers.emplace_back(str::lower(name), value);
    std::sort(headers.begin(), headers.end());
    std::vector<std::pair<std::string, std::string>> expected = {
        {"accept-encoding", "br, gzip, deflate"},
        {"accept-language", "en"},
        {"content-length", std::to_string(request.body->size())},
        {"content-type", "application/x-apple-plist"},
        {"icloud-dsid", "123456"},
        {"user-agent", kPurchaseUserAgent},
        {"x-apple-client-application", "me.majd.ipatool"},
        {"x-apple-store-front", "143441-1,29"},
        {"x-apple-tz", "0"},
        {"x-dsid", "123456"},
        {"x-token", "token"},
    };
    CHECK(headers == expected);
    Plist body = Plist::parse(*request.body);
    std::string key = *body.get("clientCorrelationKey")->as_string();
    CHECK_EQ(key.size(), size_t(36));
    CHECK_EQ(key[14], '4');
    std::vector<std::string> keys;
    for (const auto& [name, value] : *body.as_dictionary()) keys.push_back(name);
    std::vector<std::string> expected_keys = {"appExtVrsId", "buyWithoutAuthorization", "clientCorrelationKey", "guid",
                                              "hasAskedToFulfillPreorder", "hasBeenAuthedForBuy", "hasDoneAgeCheck",
                                              "needDiv", "origPage", "origPageLocation", "price", "pricingParameters",
                                              "productType", "salableAdamId"};
    CHECK(keys == expected_keys);
    CHECK_EQ_V(*body.get("salableAdamId")->as_integer(), int64_t(1234));
    CHECK(*body.get("hasBeenAuthedForBuy")->as_bool());
    CHECK_EQ_V(*body.get("origPage")->as_string(), "Software-1234");
}

TEST(dmap_finds_nested_session_id_and_rejects_truncation) {
    Bytes body = dmap::tag("mlog", dmap::uint32("mlid", 42));
    CHECK_EQ(dmap::first_uint(body, "mlid").value_or(0), uint64_t(42));
    CHECK(error_of([&] { dmap::first_uint(BytesView(body.data(), body.size() - 1), "mlid"); }) != "<no error>");
}

TEST(dmap_does_not_recurse_into_unknown_binary_payloads) {
    Bytes body = dmap::tag("blob", Bytes{0, 1, 2, 3});
    CHECK(!dmap::first_uint(body, "mlid"));
}

TEST(owned_merges_storefront_platforms_and_keeps_latest_purchase) {
    Bytes body = concat({item(42, kAppMedia, 1, 100), item(42, kMacMedia, 0, 200), item(43, kAppMedia, 2, 150)});
    std::vector<App> apps = parse_owned_apps(dmap::tag("mlcl", body));
    CHECK_EQ(apps.size(), size_t(2));
    CHECK(*apps[0].platforms == (std::vector<Platform>{Platform::Iphone, Platform::Macos}));
    CHECK(*apps[0].purchase_date > *apps[1].purchase_date);
    OwnedAppsOutput selected = select_page(apps, 1, 1, Platform::Macos);
    CHECK_EQ(selected.count, size_t(1));
    CHECK_EQ(selected.total_count, size_t(1));
    CHECK_EQ(selected.apps[0].id, int64_t(42));
}

TEST(owned_rejects_bad_lengths_and_out_of_range_pages) {
    Bytes bad_item = dmap::tag("mlit", dmap::tag("aeSI", Bytes{1, 2, 3}));
    CHECK(error_of([&] { parse_owned_apps(bad_item); }) != "<no error>");
    OwnedAppsOutput page = select_page({}, SIZE_MAX, 10, std::nullopt);
    CHECK_EQ(page.count, size_t(0));
}

TEST(owned_zero_pagination_uses_go_owned_apps_defaults) {
    std::vector<App> apps;
    for (int64_t id = 0; id < 12; ++id) apps.push_back(app_with(id));
    OwnedAppsOutput output = select_page(apps, 0, 0, std::nullopt);
    CHECK_EQ(output.page, size_t(1));
    CHECK_EQ(output.count, size_t(10));
    CHECK_EQ(output.total_count, size_t(12));
    CHECK_EQ(output.apps[0].id, int64_t(0));
    CHECK_EQ(output.apps[9].id, int64_t(9));
}

TEST(owned_timezone_labels_follow_go_local_rules) {
    CHECK_EQ(resolve_timezone_label(std::nullopt), "Local");
    CHECK_EQ(resolve_timezone_label(std::string("")), "UTC");
    CHECK_EQ(resolve_timezone_label(std::string(":UTC")), "UTC");
    CHECK_EQ(resolve_timezone_label(std::string("Not/AZone")), "UTC");
    CHECK_EQ(resolve_timezone_label(std::string("PST8")), "UTC");
    CHECK_EQ(resolve_timezone_label(std::string("America/Los_Angeles")), "America/Los_Angeles");
    CHECK_EQ(resolve_timezone_label(std::string(":/etc/localtime")), "Local");
    std::string broken = fs::join(test::temp_dir(), "broken-tzfile");
    write_text(broken, "TZif");
    CHECK_EQ(resolve_timezone_label(broken), "UTC");
    CHECK(!valid_tzif_bytes(view(std::string_view("TZif"))));
    Bytes tzif(54, 0);
    std::memcpy(tzif.data(), "TZif", 4);
    tzif[39] = 1;
    tzif[43] = 4;
    std::memcpy(tzif.data() + 50, "UTC\0", 4);
    CHECK(valid_tzif_bytes(tzif));
    tzif[49] = 4;
    CHECK(!valid_tzif_bytes(tzif));
}

namespace {
class OwnedFixture final : public OwnedBackend {
public:
    HardwareId hardware_id() const override { return {0, 1, 2, 3, 4, 5}; }
    SapConfig sap_config() const override { throw Error("test supplies signer"); }
    Response send_history(const BackendRequest& request, const ActionSigner* signer) const override {
        size_t call = calls++;
        CHECK_EQ(request.method, "POST");
        CHECK(request.raw);
        CHECK_EQ(request.headers.get("X-Guid").value_or(""), "000102030405");
        CHECK_EQ(request.headers.get("X-Apple-Store-Front").value_or(""), call < 3 ? "143441-1,34" : "143441-1,13");
        Bytes body;
        if (call % 3 == 0) {
            CHECK(request.url.ends_with("/login"));
            CHECK(signer == nullptr);
            body = dmap::tag("mlog", dmap::uint32("mlid", 7));
        } else if (call % 3 == 1) {
            CHECK(request.url.ends_with("/update"));
            CHECK(to_string(*request.body).starts_with("session-id=7&revision-number=(null)&query="));
            CHECK_EQ(to_string((*signer)(*request.body)), "signed");
            body = dmap::tag("mupd", dmap::uint32("musr", 99));
        } else {
            CHECK(request.url.ends_with("/databases/99/items"));
            CHECK_EQ(dmap::first_uint(*request.body, "mlid").value_or(0), uint64_t(7));
            CHECK_EQ(to_string((*signer)(*request.body)), "signed");
            body = dmap::tag("mlcl", item(42, call == 2 ? kAppMedia : kMacMedia, call == 2 ? 1 : 0, 100));
        }
        Response response;
        response.status = 200;
        response.body = body;
        return response;
    }
    mutable size_t calls = 0;
};
}  // namespace

TEST(owned_fetches_both_storefronts_with_signed_update_and_items) {
    OwnedFixture backend;
    Account account;
    account.store_front = "143441-1,29";
    account.directory_services_id = "123";
    account.password_token = "token";
    int signatures = 0;
    OwnedAppsOutput output = owned_apps_with_signer(backend, account, 0, 0, std::nullopt, [&](BytesView) {
        ++signatures;
        return to_bytes("signed");
    });
    CHECK_EQ(output.page, size_t(1));
    CHECK_EQ(output.count, size_t(1));
    CHECK_EQ(output.total_count, size_t(1));
    CHECK_EQ(output.apps[0].id, int64_t(42));
    CHECK(*output.apps[0].platforms == (std::vector<Platform>{Platform::Iphone, Platform::Macos}));
    CHECK_EQ(backend.calls, size_t(6));
    CHECK_EQ(signatures, 4);
    CHECK_EQ(owned_apps_json(output).dump(),
             R"({"count":1,"totalCount":1,"page":1,"apps":[{"id":42,"bundleID":"","name":"","version":"","price":0.0,"purchaseDate":")" +
                 *output.apps[0].purchase_date + R"(","platforms":["iphone","macos"]}]})");
}

TEST(owned_native_history_wire_requests) {
    std::vector<Request> seen;
    NativeOwnedBackend native = NativeOwnedBackend::with_sender({0, 1, 2, 3, 4, 5}, [&](const Request& request) {
        size_t call = seen.size();
        seen.push_back(request);
        Response response;
        response.status = 200;
        if (call % 3 == 0) response.body = dmap::tag("mlog", dmap::uint32("mlid", 7));
        else if (call % 3 == 1) response.body = dmap::tag("mupd", dmap::uint32("musr", 99));
        else response.body = dmap::tag("mlcl", item(42, kAppMedia, 1, 100));
        return response;
    });
    Account account;
    account.store_front = "143441-1,29";
    account.directory_services_id = "123";
    account.password_token = "token";
    OwnedAppsOutput output = owned_apps_with_signer(native, account, 1, 10, std::nullopt, [](BytesView) { return Bytes{1, 2, 3}; });
    CHECK_EQ(output.total_count, size_t(1));
    CHECK_EQ(seen.size(), size_t(6));
    CHECK_EQ(seen[0].url.str(), "https://pd.itunes.apple.com/WebObjects/MZPurchaseDaap.woa/purchase/login");
    CHECK(!seen[0].headers.contains("X-Apple-ActionSignature"));
    CHECK_EQ(seen[1].headers.get("X-Apple-ActionSignature").value_or(""), "AQID");
    CHECK_EQ(seen[2].url.path(), "/WebObjects/MZPurchaseDaap.woa/purchase/databases/99/items");
    CHECK_EQ(seen[3].headers.get("X-Apple-Store-Front").value_or(""), "143441-1,13");
    for (const Request& request : seen) {
        CHECK_EQ(request.method, "POST");
        CHECK(!request.no_redirects);
        CHECK_EQ(request.headers.get("X-Dsid").value_or(""), "123");
        CHECK_EQ(request.headers.get("X-Token").value_or(""), "token");
    }
    Bytes items = *seen[2].body;
    CHECK_EQ(std::string(items.begin(), items.begin() + 4), "adsr");
    CHECK_EQ(std::string(items.begin() + 8, items.begin() + 12), "mstc");
}

TEST(owned_native_backend_reads_sap_config_without_store_guest) {
    NativeOwnedBackend backend = NativeOwnedBackend::with_sender({0, 1, 2, 3, 4, 5}, [](const Request& request) {
        CHECK_EQ(request.method, "GET");
        CHECK_EQ(request.url.str(), "https://init.itunes.apple.com/bag.xml?guid=000102030405");
        CHECK(request.no_redirects);
        return text_response(200, R"(<plist version="1.0"><dict><key>urlBag</key><dict/></dict></plist>)");
    });
    CHECK_EQ(backend.sap_config().version, 200u);
}
