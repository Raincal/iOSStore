// Port of catalog.rs (lookup), version.rs, buy_params.rs, storefront.rs and
// platform.rs tests, plus fake-client lookup and version-fallback checks.
#include "platform/host/host_platform.h"
#include "store/catalog.h"
#include "store/storefront.h"
#include "tests/assets/local_server.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;
using ipa::test::assets::LocalServer;

namespace {
std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

std::map<std::string, std::string> query_of(const Url& url) {
    std::map<std::string, std::string> out;
    for (auto& [key, value] : form_urldecode(url.query().value_or(""))) out.emplace(key, value);
    return out;
}

App app_from(std::string_view json) { return catalog_app_from_json(Json::parse(json)); }
}  // namespace

TEST(catalog_public_artwork_is_available_without_changing_cli_json_fields) {
    App app = app_from(R"({"trackId": 42, "trackName": "Fixture", "artworkUrl100": "https://is1-ssl.mzstatic.com/image.png"})");
    CHECK(!app.artwork_url.empty());
    Json json = app_json(app);
    CHECK(!json.get("artwork_url"));
    CHECK(!json.get("artworkUrl100"));
    CHECK_EQ(json["id"].i64(), int64_t(42));
    CHECK_EQ(json.dump(), R"({"id":42,"bundleID":"","name":"Fixture","version":"","price":0.0,"platforms":["unknown"]})");
}

TEST(catalog_requires_http_200_but_preserves_not_found_fallback) {
    http::set_client(host::make_curl_client());
    LocalServer server(2, [n = 0](const std::string&, int) mutable {
        return n++ == 0 ? std::string("HTTP/1.1 201 Created\r\nContent-Length: 2\r\nConnection: close\r\n\r\n{}")
                        : std::string("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    CatalogClient client;
    Url url = Url::parse(server.url("/lookup"));
    CHECK(error_of([&] { client.get_allow_not_found(url); }).find("HTTP 201") != std::string::npos);
    CHECK(!client.get_allow_not_found(url));
    server.join();
    http::set_client(nullptr);
}

TEST(catalog_null_fields_keep_go_zero_values) {
    App app = app_from(
        R"({"trackId":null,"bundleId":null,"trackName":null,"version":null,"price":null,"kind":null,"supportedDevices":null,"platforms":null})");
    CHECK_EQ(app.id, int64_t(0));
    CHECK_EQ(app.bundle_id, "");
    CHECK_EQ(app.price, 0.0);
    CHECK(*app.platforms == std::vector<Platform>{Platform::Unknown});
}

TEST(catalog_keeps_catalog_platforms_and_purchase_date) {
    App app = app_from(
        R"({"trackId":7,"platforms":["visionos"],"supportedDevices":["RealityDevice","iPadAir"],"purchaseDate":"2026-01-01T00:00:00Z"})");
    CHECK(*app.platforms == (std::vector<Platform>{Platform::Visionos, Platform::Ipad}));
    CHECK_EQ(app.purchase_date.value_or(""), "2026-01-01T00:00:00Z");
    App derived = app_from(R"({"trackId":42,"supportedDevices":["iPadAir","iPhone5s","iPhone6","iPodTouch"]})");
    CHECK(*derived.platforms == (std::vector<Platform>{Platform::Iphone, Platform::Ipad}));
}

TEST(catalog_lookup_selects_expected_query_shape) {
    auto query = query_of(lookup_url(nullptr, "com.example.test", "GB", std::nullopt));
    CHECK_EQ(query["bundleId"], "com.example.test");
    CHECK_EQ(query["limit"], "1");
    CHECK(!query.contains("id"));
    CHECK(error_of([] { lookup_url(nullptr, std::nullopt, "US", std::nullopt); }) != "<no error>");
    std::vector<int64_t> ids = {42};
    Url url = lookup_url(&ids, std::nullopt, "US", Platform::Appletv);
    auto pairs = query_of(url);
    CHECK_EQ(pairs["id"], "42");
    CHECK_EQ(pairs["entity"], "tvSoftware");
    CHECK_EQ(error_of([] { validate_country("USA"); }), "country must be a two-letter country code");
}

TEST(catalog_lookup_returns_typed_not_found_only_for_missing_app) {
    try {
        select_lookup_app(Json::parse(R"({"resultCount":0,"results":[]})"), std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AppNotFound));
    }
    try {
        select_lookup_app(Json::parse(R"({"resultCount":1,"results":[{"trackId":42,"supportedDevices":["iPhone6"]}]})"),
                          Platform::Watchos);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AppNotFound));
    }
    CHECK_EQ(select_lookup_app(Json::parse(R"({"resultCount":1,"results":[{"trackId":42,"supportedDevices":["iPhone6"]}]})"),
                               std::nullopt)
                 .id,
             int64_t(42));
}

TEST(catalog_lookup_for_account_marks_region_unavailable) {
    ScopedClient client([](const RecordedRequest& request) {
        CHECK(request.url.starts_with("https://itunes.apple.com/lookup?"));
        return respond(200, R"({"resultCount":0,"results":[]})");
    });
    CatalogClient catalog;
    try {
        lookup_for_account(catalog, 42, std::nullopt, "CN", std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AppNotFound));
        CHECK(error.is(ErrorKind::AccountRegionUnavailable));
        CHECK_EQ(error.field("country"), "CN");
        CHECK_EQ(error.message(), "application unavailable in account region CN");
    }
}

TEST(version_mdm_url_uses_account_country_and_platform) {
    auto params = query_of(mdm_lookup_url(42, "GB", "atv9"));
    CHECK_EQ(params["cc"], "gb");
    CHECK_EQ(params["platform"], "atv9");
    CHECK_EQ(params["id"], "42");
}

TEST(version_mdm_version_accepts_numeric_and_buy_param_ids) {
    CHECK_EQ(mdm_version_id(Json::parse(R"({"results":{"42":{"offers":[{"version":{"externalId":123}}]}}})"), 42).value_or(""),
             "123");
    Json data = Json::parse(R"({"results":{"42":{"offers":[{"buyParams":"salableAdamId=42&appExtVrsId=456"}]}}})");
    CHECK_EQ(mdm_version_id(data, 42).value_or(""), "456");
    CHECK(error_of([] { mdm_version_id(Json::parse(R"({"results":{"42":{"offers":[{"buyParams":"appExtVrsId=%zz"}]}}})"), 42); })
              .starts_with("failed to parse buy params"));
    CHECK_EQ(mdm_version_id(Json::parse(R"({"results":{"42":{"offers":[{"buyParams":"appExtVrsId=456&appExtVrsId=789"}]}}})"), 42)
                 .value_or(""),
             "456");
    CHECK(!mdm_version_id(data, 43));
    CHECK(!mdm_version_id(Json::parse(R"({"results":{"42":{"offers":[]}}})"), 42));
}

TEST(version_ios_fallback_validates_identity_and_device_family) {
    App app;
    app.id = 42;
    app.bundle_id = "com.example.app";
    Json data = Json::parse(
        R"({"data":[{"id":"42","type":"apps","attributes":{"deviceFamilies":["iphone","ipad"],"platformAttributes":{"ios":{"bundleId":"com.example.app","externalVersionId":"12345"}}}}]})");
    CHECK_EQ(ios_catalog_version_id(data, app, Platform::Ipad), "12345");
    App wrong = app;
    wrong.bundle_id = "com.other.app";
    CHECK_EQ(error_of([&] { ios_catalog_version_id(data, wrong, Platform::Ipad); }),
             "iOS catalog lookup returned a different bundle identifier");
}

TEST(version_latest_external_version_falls_back_through_catalogs) {
    std::vector<std::string> urls;
    ScopedClient client([&](const RecordedRequest& request) {
        urls.push_back(request.url);
        if (request.url.find("platform=enterprisestore") != std::string::npos)
            return respond(200, R"({"results":{}})");
        if (request.url.find("platform=iphone&") != std::string::npos && request.url.find("uncached") != std::string::npos)
            return respond(200, R"({"results":{"42":{"offers":[]}}})");
        if (request.url.find("platform=ipad&") != std::string::npos) return respond(200, R"({"results":{"42":{"offers":[]}}})");
        if (request.url.starts_with("https://apps.apple.com/api/apps/v1/catalog/us/apps/42?platform=iphone"))
            return respond(404, "");
        return respond(200, R"({"results":{"42":{"offers":[]}}})");
    });
    CatalogClient catalog;
    App app;
    app.id = 42;
    try {
        catalog.latest_external_version_id(app, "US", Platform::Iphone);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), "iOS catalog lookup returned HTTP 404");
        CHECK_EQ(error.field("version_lookup_not_found"), "ios_catalog");
    }
    CHECK_EQ(urls.size(), size_t(4));
    try {
        catalog.latest_external_version_id(app, "US", Platform::Appletv);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), "app 42 in storefront US (catalogs: atv9): platform version lookup returned no offers");
        CHECK_EQ(error.field("version_lookup_not_found"), "platform_offers");
    }
}

TEST(buy_params_rejects_malformed_query_and_preserves_first_duplicate) {
    CHECK(error_of([] { parse_buy_params("appExtVrsId=%zz"); }) != "<no error>");
    CHECK(error_of([] { parse_buy_params("appExtVrsId=1&other=%"); }) != "<no error>");
    CHECK(error_of([] { parse_buy_params("appExtVrsId=1;other=2"); }) != "<no error>");
    auto values = parse_buy_params("appExtVrsId=1&appExtVrsId=2&title=A+B&escaped=%3B");
    CHECK_EQ(values["appExtVrsId"], "1");
    CHECK_EQ(values["title"], "A B");
    CHECK_EQ(values["escaped"], ";");
}

TEST(storefront_resolves_account_storefront_suffixes) {
    CHECK_EQ(std::string(storefront_country("143441-1,29")), "US");
    CHECK_EQ(std::string(storefront_country("143444-2,29")), "GB");
    CHECK_EQ(error_of([] { storefront_country("999999-1,29"); }),
             "country code mapping for store front (999999-1,29) was not found");
}

TEST(platform_source_aliases_and_entities) {
    CHECK(parse_platform("iOS") == Platform::Iphone);
    CHECK(parse_platform("xros") == Platform::Visionos);
    CHECK(parse_platform("apple-watch") == Platform::Watchos);
    CHECK_EQ(std::string(search_entity_for(std::nullopt)), "software,iPadSoftware");
    CHECK_EQ(std::string(search_entity(Platform::Appletv)), "software,tvSoftware");
    CHECK_EQ(std::string(lookup_entity(Platform::Appletv)), "tvSoftware");
    CHECK(error_of([] { parse_platform("android"); }) != "<no error>");
}
