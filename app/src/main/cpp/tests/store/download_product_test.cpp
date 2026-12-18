// Port of store_download_product.rs tests (iOS-family paths; mac/vision
// package capture and pinned-guest comparisons are not ported).
#include <atomic>

#include "core/compress.h"
#include "platform/host/host_platform.h"
#include "store/store_download_product.h"
#include "tests/assets/local_server.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;
using ipa::test::assets::LocalServer;

namespace {

constexpr const char* kRedownload = "https://downloaddispatch.itunes.apple.com/r/redownload";
constexpr const char* kUpdate = "https://downloaddispatch.itunes.apple.com/up/updateProduct";
constexpr const char* kEnt = "https://downloaddispatch.itunes.apple.com/WebObjects/DownloadDispatch.woa/wa/ent/download";

struct CurlScope {
    CurlScope() { http::set_client(host::make_curl_client()); }
    ~CurlScope() { http::set_client(nullptr); }
};

Response response(std::string_view json) {
    Response result;
    result.status = 200;
    result.body = Plist::from_json(Json::parse(json)).to_xml();
    return result;
}

Response item_response(const std::string& version) {
    return response(std::format(
        R"({{"songList": [{{"URL": "https://example.test/app.ipa", "metadata": {{"itemId": 42, "softwareVersionBundleId": "com.example.app", "softwareVersionExternalIdentifier": "{}", "softwareVersionExternalIdentifiers": [100, 101]}}}}]}})",
        version));
}

Response bag(std::string_view url_bag) { return response(std::format(R"({{"urlBag": {}}})", url_bag)); }

Response ent_sender(const Request& request) {
    if (request.url.path().ends_with("bag.xml")) return bag(std::format(R"({{"volumeStoreDownloadProduct": "{}"}})", kEnt));
    return item_response("101");
}

Account account() {
    Account value;
    value.directory_services_id = "123456";
    value.pod = "42";
    value.store_front = "143441-1,29";
    return value;
}

App app() {
    App value;
    value.id = 42;
    value.bundle_id = "com.example.app";
    return value;
}

constexpr HardwareId kHardware = {0, 1, 2, 3, 4, 5};

std::string unreachable_version() {
    CHECK(false);
    return "";
}

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

Json kbsync_entry(uint64_t dsid, std::string guid, std::string data) {
    return Json::object({{"dsid", Json(dsid)}, {"guid", Json(std::move(guid))}, {"data", Json(std::move(data))}});
}

Error version_lookup_not_found(const char* reason) {
    Error error("version lookup returned no version");
    error.set("version_lookup_not_found", reason);
    return error;
}

Bytes mobile_ipa(std::string_view platform) {
    std::string path = fs::join(test::temp_dir(), "fixture.ipa");
    write_zip(path, {{"Payload/App.app/Info.plist",
                      to_bytes(std::format(
                          R"(<plist version="1.0"><dict><key>CFBundleSupportedPlatforms</key><array><string>{}</string></array></dict></plist>)",
                          platform))}});
    return fs::read_file(path);
}

std::string serve_once(Bytes body) {
    return std::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.size()) + to_string(body);
}

}  // namespace

TEST(product_destination_uses_default_for_empty_output_and_preserves_explicit_file) {
    std::string expected_name = "com.example.app_42_1.2.3.ipa";
    char cwd[4096];
    CHECK(::getcwd(cwd, sizeof(cwd)) != nullptr);
    CHECK_EQ(package_destination(app(), "1.2.3", std::string(""), "ipa"), fs::join(cwd, expected_name));
    std::string directory = test::temp_dir();
    CHECK_EQ(package_destination(app(), "1.2.3", directory, "ipa"), fs::join(directory, expected_name));
    std::string explicit_path = fs::join(directory, "custom.ipa");
    write_text(explicit_path, "previous");
    CHECK_EQ(package_destination(app(), "1.2.3", explicit_path, "ipa"), explicit_path);
}

TEST(product_destination_propagates_metadata_errors) {
    CHECK(error_of([] { package_destination(app(), "1.2.3", std::string("bad\0path", 8), "ipa"); })
              .find("inspect package output") != std::string::npos);
}

TEST(product_download_retries_device_verification_and_existing_license_failures) {
    for (const char* code : {"1008", "5002"}) {
        DownloadProductResponse value;
        value.status = 200;
        value.data.failure_type = code;
        try {
            checked_download_item(value);
            CHECK(false);
        } catch (const Error& error) {
            CHECK(error.is(ErrorKind::PasswordTokenExpired));
        }
        try {
            checked_item(value);
            CHECK(false);
        } catch (const Error& error) {
            CHECK(!error.is(ErrorKind::PasswordTokenExpired));
        }
    }
}

TEST(product_strict_fallback_rejects_customer_message_even_with_an_item) {
    DownloadProductResponse value;
    value.status = 200;
    value.data = decode_download_product_result(item_response("101").plist(false));
    value.data.customer_message = "Store refused this endpoint";
    validate_fallback(value, app(), "101");
    for (const char* source : {"ent/download", "update", "redownload"}) {
        std::string error = error_of([&] { validate_strict_fallback(value, app(), "101", source); });
        CHECK(error.find(source) != std::string::npos);
        CHECK(error.find("Store refused this endpoint") != std::string::npos);
    }
    value.data.failure_type = "2034";
    validate_strict_fallback(value, app(), "101", "update");
}

TEST(product_whitespace_only_store_message_is_not_an_empty_response) {
    DownloadProductResponse value;
    value.status = 200;
    value.data.customer_message = "  \t  ";
    CHECK(!value.is_empty_or_unavailable());
}

TEST(product_download_filename_version_preserves_present_empty_and_numeric_metadata) {
    DownloadItem item;
    CHECK_EQ(display_version(item), "unknown");
    for (auto& [value, expected] : std::vector<std::pair<Plist, std::string>>{
             {Plist(std::string()), ""},
             {Plist(int64_t(42)), "42"},
             {Plist(2.5), "2.5"},
             {Plist(1e6), "1e+06"},
             {Plist(true), "true"},
             {Plist(Bytes{1, 2, 3}), "[1 2 3]"},
             {Plist(Plist::Array{Plist(std::string("1")), Plist(int64_t(2))}), "[1 2]"},
         }) {
        item.metadata.set("bundleShortVersionString", value);
        CHECK_EQ(display_version(item), expected);
    }
}

TEST(product_volume_request_wire_shape) {
    std::vector<Request> seen;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        seen.push_back(request);
        return item_response("101");
    });
    client.send_product(account(), app(), "101", unreachable_version);
    CHECK_EQ(seen.size(), size_t(1));
    const Request& request = seen[0];
    CHECK_EQ(request.method, "POST");
    CHECK_EQ(request.url.str(),
             "https://p42-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct?guid=000102030405");
    CHECK(!request.no_redirects);
    CHECK(!request.timeout);
    CHECK_EQ(request.headers.get("Content-Type").value_or(""), "application/x-apple-plist");
    CHECK_EQ(request.headers.get("iCloud-DSID").value_or(""), "123456");
    CHECK_EQ(request.headers.get("X-Dsid").value_or(""), "123456");
    CHECK_EQ(request.headers.get("User-Agent").value_or(""), kDefaultUserAgent);
    Plist body = Plist::parse(*request.body);
    CHECK_EQ_V(*body.get("creditDisplay")->as_string(), "");
    CHECK_EQ_V(*body.get("guid")->as_string(), "000102030405");
    CHECK_EQ_V(*body.get("salableAdamId")->as_integer(), int64_t(42));
    CHECK_EQ_V(*body.get("serialNumber")->as_string(), "0");
    CHECK_EQ_V(*body.get("externalVersionId")->as_string(), "101");
}

TEST(product_volume_download_follows_pod_redirect) {
    CurlScope curl;
    Bytes body = Plist::from_json(Json::parse(
                                      R"({"songList": [{"URL": "https://example.test/app.ipa", "metadata": {"itemId": 42, "softwareVersionBundleId": "com.example.app", "softwareVersionExternalIdentifier": "101"}}]})"))
                     .to_xml();
    std::atomic<int> failures{0};
    LocalServer server(2, [&, index = 0](const std::string& head, int fd) mutable {
        size_t at = head.find("content-length: ");
        size_t length = at == std::string::npos ? 0 : std::stoul(head.substr(at + 16));
        std::string request_body(length, '\0');
        size_t got = 0;
        while (got < length) {
            ssize_t n = ::read(fd, request_body.data() + got, length - got);
            if (n <= 0) break;
            got += size_t(n);
        }
        if (index++ == 0) {
            if (!head.starts_with("post /volume ") || request_body.empty()) failures++;
            return std::string("HTTP/1.1 302 Found\r\nLocation: /pod\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        }
        if (!head.starts_with("get /pod ") || length != 0) failures++;
        return std::format("HTTP/1.1 200 OK\r\nContent-Type: application/x-apple-plist\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                           body.size()) +
               to_string(body);
    });
    std::string volume = server.url("/volume");
    auto transport = Transport::with_cookies(test::temp_dir());
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        Request copy = request;
        copy.url = Url::parse(volume);
        return transport->send(copy);
    });
    DownloadProductResponse result = client.send_product(account(), app(), "101", unreachable_version);
    server.join();
    CHECK_EQ(result.status, 200);
    CHECK_EQ(result.data.items.size(), size_t(1));
    CHECK_EQ(failures.load(), 0);
}

TEST(product_falls_back_to_pinned_redownload_and_update) {
    struct Call {
        std::string url;
        std::optional<Plist> body;
        std::optional<Milliseconds> timeout;
    };
    std::vector<Call> calls;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string url = request.url.str();
        calls.push_back({url, request.body ? std::optional<Plist>(Plist::parse(*request.body)) : std::nullopt, request.timeout});
        if (url.find("volumeStoreDownloadProduct") != std::string::npos) return response("{}");
        if (url.find("/r/redownload") != std::string::npos) return text_response(500, "");
        if (url.find("bag.xml") != std::string::npos)
            return bag(std::format(R"({{"redownloadProduct": "{}", "updateProduct": "{}"}})", kRedownload, kUpdate));
        return item_response("101");
    });
    DownloadProductResponse result = client.send_product(account(), app(), "101", unreachable_version);
    CHECK_EQ(result.data.items.size(), size_t(1));
    CHECK_EQ(calls.size(), size_t(4));
    CHECK(calls[0].url.find("volumeStoreDownloadProduct") != std::string::npos);
    CHECK(calls[1].url.find("bag.xml") != std::string::npos);
    CHECK(calls[2].url.find("/r/redownload") != std::string::npos);
    CHECK(calls[3].url.find("/up/updateProduct") != std::string::npos);
    CHECK_EQ_V(*calls[0].body->get("externalVersionId")->as_string(), "101");
    CHECK_EQ_V(*calls[2].body->get("appExtVrsId")->as_string(), "101");
    CHECK(!calls[2].timeout);
    CHECK(!calls[3].timeout);
}

TEST(product_plist_http_500_does_not_trigger_update_fallback) {
    std::vector<std::string> paths;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string path = request.url.path();
        paths.push_back(path);
        if (path.ends_with("bag.xml"))
            return bag(std::format(R"({{"redownloadProduct": "{}", "updateProduct": "{}"}})", kRedownload, kUpdate));
        if (path.ends_with("/r/redownload")) {
            Response result = response("{}");
            result.status = 500;
            return result;
        }
        CHECK(!path.ends_with("/up/updateProduct"));
        return response("{}");
    });
    CHECK(error_of([&] { client.send_product(account(), app(), "101", unreachable_version); }).find("no unique app item") !=
          std::string::npos);
    CHECK_EQ(paths.size(), size_t(3));
}

TEST(product_visionos_does_not_use_update_product_fallback) {
    std::vector<std::string> paths;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string path = request.url.path();
        paths.push_back(path);
        if (path.ends_with("bag.xml"))
            return bag(std::format(R"({{"redownloadProduct": "{}", "updateProduct": "{}"}})", kRedownload, kUpdate));
        if (path.ends_with("/r/redownload")) return text_response(500, "");
        CHECK(!path.ends_with("/up/updateProduct"));
        return response("{}");
    });
    CHECK(error_of([&] {
              client.send_product_for_platform_with_mode(account(), app(), "101", Platform::Visionos, false,
                                                         unreachable_version);
          }).find("no unique app item") != std::string::npos);
    CHECK_EQ(paths.size(), size_t(3));
    CHECK(paths[0].ends_with("volumeStoreDownloadProduct"));
    CHECK(paths[1].ends_with("bag.xml"));
    CHECK(paths[2].ends_with("/r/redownload"));
}

TEST(product_delisted_owned_app_uses_checked_unpinned_redownload) {
    struct Call {
        std::string path;
        std::optional<Plist> body;
        std::optional<Milliseconds> timeout;
    };
    std::vector<Call> calls;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string path = request.url.path();
        calls.push_back({path, request.body ? std::optional<Plist>(Plist::parse(*request.body)) : std::nullopt, request.timeout});
        if (path.ends_with("bag.xml")) return bag(std::format(R"({{"redownloadProduct": "{}"}})", kRedownload));
        if (path.ends_with("/r/redownload")) return item_response("101");
        return response("{}");
    });
    DownloadProductResponse result =
        client.send_product(account(), app(), "", []() -> std::string { throw_app_not_found(); });
    CHECK_EQ(result.data.items.size(), size_t(1));
    CHECK_EQ(calls.size(), size_t(3));
    CHECK(calls[2].path.ends_with("/r/redownload"));
    CHECK(!calls[2].body->get("appExtVrsId"));
    CHECK(!calls[0].timeout);
    CHECK_EQ(calls[2].timeout.value_or(Milliseconds(0)).count(), int64_t(30000));
}

TEST(product_unpinned_non_ios_redownload_keeps_version_unselected) {
    for (Platform platform : {Platform::Appletv, Platform::Watchos, Platform::Visionos}) {
        std::vector<std::pair<std::string, Plist>> versions;
        auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
            std::string path = request.url.path();
            if (path.ends_with("bag.xml")) return bag(std::format(R"({{"redownloadProduct": "{}"}})", kRedownload));
            versions.emplace_back(path, Plist::parse(*request.body));
            if (path.ends_with("/r/redownload")) return item_response("101");
            return response("{}");
        });
        DownloadProductResponse result =
            client.send_product_for_platform_with_mode(account(), app(), "", platform, false, unreachable_version);
        CHECK_EQ(result.data.items.size(), size_t(1));
        CHECK_EQ(versions.size(), size_t(2));
        CHECK(versions[0].first.ends_with("volumeStoreDownloadProduct"));
        CHECK(!versions[0].second.get("externalVersionId"));
        CHECK(versions[1].first.ends_with("/r/redownload"));
        CHECK(!versions[1].second.get("appExtVrsId"));
    }
}

TEST(product_delisted_redownload_rejects_missing_package_url) {
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request& request) {
        std::string path = request.url.path();
        if (path.ends_with("bag.xml")) return bag(std::format(R"({{"redownloadProduct": "{}"}})", kRedownload));
        if (path.ends_with("/r/redownload"))
            return response(R"({"songList": [{"metadata": {"itemId": 42, "softwareVersionBundleId": "com.example.app"}}]})");
        return response("{}");
    });
    CHECK(error_of([&] { client.send_product(account(), app(), "", []() -> std::string { throw_app_not_found(); }); })
              .find("no package URL") != std::string::npos);
}

TEST(product_unpinned_fallback_requires_a_confirmed_missing_catalog_offer) {
    Error ios_missing = version_lookup_not_found("ios_catalog");
    CHECK(allows_unpinned_redownload(Platform::Iphone, ios_missing));
    CHECK(allows_unpinned_redownload(Platform::Ipad, ios_missing));
    CHECK(!allows_unpinned_redownload(Platform::Watchos, ios_missing));
    Error tv_missing = version_lookup_not_found("platform_offers");
    CHECK(allows_unpinned_redownload(Platform::Appletv, tv_missing));
    CHECK(!allows_unpinned_redownload(Platform::Iphone, tv_missing));
    CHECK(!allows_unpinned_redownload(Platform::Watchos, tv_missing));
    CHECK(!allows_unpinned_redownload(Platform::Appletv, Error("network failure")));
}

TEST(product_mobile_download_pins_platform_version_before_store_request) {
    for (Platform platform : {Platform::Appletv, Platform::Watchos, Platform::Visionos}) {
        CHECK_EQ(select_mobile_download_version("", platform, [] { return std::string("101"); }), "101");
    }
    CHECK_EQ(select_mobile_download_version("", Platform::Iphone, unreachable_version), "");
    CHECK_EQ(select_mobile_download_version("99", Platform::Watchos, unreachable_version), "99");
    for (const char* missing : {"platform_app", "platform_offers"}) {
        CHECK_EQ(select_mobile_download_version("", Platform::Appletv,
                                                [&]() -> std::string { throw version_lookup_not_found(missing); }),
                 "");
    }
    CHECK(error_of([] {
              select_mobile_download_version("", Platform::Watchos,
                                             []() -> std::string { throw version_lookup_not_found("platform_offers"); });
          }) != "<no error>");
    CHECK(error_of([] {
              select_mobile_download_version("", Platform::Appletv, []() -> std::string { throw Error("network failure"); });
          }) != "<no error>");
}

TEST(product_refuses_untrusted_pod_and_bag_endpoints) {
    Account bad = account();
    bad.pod = "42.evil.example";
    int calls = 0;
    auto counting = DownloadProductClient::with_sender(kHardware, [&](const Request&) {
        ++calls;
        return response("{}");
    });
    CHECK(error_of([&] { counting.send_product(bad, app(), "101", unreachable_version); }) != "<no error>");
    CHECK_EQ(calls, 0);
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request& request) {
        if (request.url.path().ends_with("bag.xml")) return bag(R"({"redownloadProduct": "https://evil.example/r/redownload"})");
        return response("{}");
    });
    CHECK(error_of([&] { client.send_product(account(), app(), "101", unreachable_version); }) != "<no error>");
}

TEST(product_list_versions_reads_store_metadata_and_surfaces_token_expiry) {
    CatalogClient catalog;
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request&) { return item_response("101"); });
    ListVersionsOutput versions = client.list_versions(catalog, account(), app(), Platform::Iphone);
    CHECK(versions.external_version_identifiers == (std::vector<std::string>{"100", "101"}));
    CHECK_EQ(versions.latest_external_version_id, "101");
    CHECK_EQ(list_versions_json(versions).dump(),
             R"({"externalVersionIdentifiers":["100","101"],"latestExternalVersionID":"101"})");

    auto odd = DownloadProductClient::with_sender(kHardware, [](const Request&) {
        return response(
            R"({"songList": [{"metadata": {"softwareVersionExternalIdentifiers": ["", true, false], "softwareVersionExternalIdentifier": false}}]})");
    });
    versions = odd.list_versions(catalog, account(), app(), Platform::Iphone);
    CHECK(versions.external_version_identifiers == (std::vector<std::string>{"", "true", "false"}));
    CHECK_EQ(versions.latest_external_version_id, "false");

    auto expired = DownloadProductClient::with_sender(kHardware, [](const Request&) { return response(R"({"failureType": "2034"})"); });
    try {
        expired.list_versions(catalog, account(), app(), Platform::Iphone);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::PasswordTokenExpired));
    }
}

TEST(product_list_versions_formats_plist_values_like_go) {
    CatalogClient catalog;
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request&) {
        return text_response(200, R"(<plist version="1.0"><dict><key>songList</key><array><dict>
                    <key>metadata</key><dict>
                    <key>softwareVersionExternalIdentifiers</key><array>
                    <data>AQID</data><array><string>v</string><true/></array>
                    <dict><key>id</key><integer>7</integer></dict>
                    <date>2024-01-02T03:04:05Z</date><real>1000000</real>
                    </array>
                    <key>softwareVersionExternalIdentifier</key><real>1000000</real>
                    </dict></dict></array></dict></plist>)");
    });
    ListVersionsOutput versions = client.list_versions(catalog, account(), app(), Platform::Iphone);
    CHECK(versions.external_version_identifiers ==
          (std::vector<std::string>{"[1 2 3]", "[v true]", "map[id:7]", "2024-01-02 03:04:05 +0000 UTC", "1e+06"}));
    CHECK_EQ(versions.latest_external_version_id, "1e+06");
}

TEST(product_version_metadata_reads_selected_ipa_url_and_rejects_mac) {
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request&) { return item_response("101"); });
    VersionMetadata metadata = client.get_version_metadata_with(
        account(), app(), "101", Platform::Iphone, [](Platform) -> std::string { return unreachable_version(); },
        [](const std::string& url) {
            CHECK_EQ(url, "https://example.test/app.ipa");
            return VersionMetadata{"1.0", "2025-01-01T00:00:00Z"};
        });
    CHECK_EQ(metadata.display_version, "1.0");
    CHECK(error_of([&] {
              client.get_version_metadata_with(account(), app(), "101", Platform::Macos,
                                               [](Platform) -> std::string { return unreachable_version(); },
                                               [](const std::string&) -> VersionMetadata { throw Error("unreachable"); });
          }) != "<no error>");
}

TEST(product_version_metadata_without_id_allows_unpinned_iphone_response) {
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request& request) {
        CHECK(!Plist::parse(*request.body).get("externalVersionId"));
        return item_response("101");
    });
    VersionMetadata metadata = client.get_version_metadata_with(
        account(), app(), "", Platform::Iphone, [](Platform) -> std::string { return unreachable_version(); },
        [](const std::string& url) {
            CHECK_EQ(url, "https://example.test/app.ipa");
            return VersionMetadata{"1.0", "2025-01-01T00:00:00Z"};
        });
    CHECK_EQ(metadata.display_version, "1.0");
}

TEST(product_ent_download_uses_kbsync_and_short_circuits_legacy_path) {
    std::vector<std::string> calls;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string url = request.url.str();
        calls.push_back(url);
        if (url.find("bag.xml") != std::string::npos) return bag(std::format(R"({{"volumeStoreDownloadProduct": "{}"}})", kEnt));
        CHECK(url.starts_with(kEnt));
        CHECK_EQ(request.headers.get("X-Token").value_or(""), "test-token");
        CHECK_EQ(request.headers.get("X-Apple-Store-Front").value_or(""), "143441-1,29");
        CHECK_EQ(request.headers.get("Content-Type").value_or(""), "application/x-www-form-urlencoded; charset=utf-8");
        CHECK(request.no_redirects);
        Plist body = Plist::parse(*request.body);
        CHECK_EQ_V(*body.get("kbsync")->as_string(), base64_encode(view(std::string_view("test-kbsync"))));
        CHECK_EQ_V(*body.get("salableAdamId")->as_string(), "42");
        Bytes serial = {0x54, 0xc8, 0xb0, 0xa9, 0x88, 2, 3, 4, 5};
        CHECK_EQ_V(*body.get("serialNumber")->as_string(), base64_encode(serial));
        CHECK_EQ_V(*body.get("externalVersionId")->as_string(), "101");
        return item_response("101");
    });
    client.with_kbsync_generator([](const HardwareId& hardware, uint64_t dsid) {
        CHECK(hardware == kHardware);
        CHECK_EQ(dsid, uint64_t(123456));
        return to_bytes("test-kbsync");
    });
    Account value = account();
    value.password_token = "test-token";
    DownloadProductResponse result = client.send_product(value, app(), "101", unreachable_version);
    CHECK_EQ(result.data.items.size(), size_t(1));
    CHECK_EQ(calls.size(), size_t(2));
}

TEST(product_failed_ent_generation_falls_back_to_legacy_volume_store) {
    std::vector<std::string> calls;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string url = request.url.str();
        calls.push_back(url);
        if (url.find("bag.xml") != std::string::npos) return bag(std::format(R"({{"volumeStoreDownloadProduct": "{}"}})", kEnt));
        CHECK(url.find("volumeStoreDownloadProduct") != std::string::npos);
        return item_response("101");
    });
    client.with_kbsync_generator([](const HardwareId&, uint64_t) -> Bytes { throw Error("test guest unavailable"); });
    DownloadProductResponse result = client.send_product(account(), app(), "101", unreachable_version);
    CHECK_EQ(result.data.items.size(), size_t(1));
    CHECK_EQ(calls.size(), size_t(2));
}

TEST(product_kbsync_cache_reused_across_clients_for_same_account_and_device) {
    auto credentials = std::make_shared<MemoryCredentials>();
    std::atomic<int> generated{0};
    auto build = [&] {
        auto client = DownloadProductClient::with_sender(kHardware, ent_sender);
        client.with_credential_store(credentials).with_kbsync_generator([&](const HardwareId&, uint64_t) {
            generated++;
            return to_bytes("cached-kbsync");
        });
        return client;
    };
    build().send_product(account(), app(), "101", unreachable_version);
    build().send_product(account(), app(), "101", unreachable_version);
    CHECK_EQ(generated.load(), 1);
    std::string saved = to_string(*credentials->get(kKbsyncCacheKey));
    CHECK_EQ(saved, kbsync_entry(123456, "000102030405", base64_encode(view(std::string_view("cached-kbsync")))).dump());
}

TEST(product_rejected_cached_kbsync_is_replaced_after_fresh_request_succeeds) {
    auto credentials = std::make_shared<MemoryCredentials>();
    credentials->set(kKbsyncCacheKey,
                     view(kbsync_entry(123456, "000102030405", base64_encode(view(std::string_view("rejected")))).dump()));
    std::vector<std::string> sent;
    std::atomic<int> generated{0};
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        if (request.url.path().ends_with("bag.xml")) return ent_sender(request);
        std::string kbsync = *Plist::parse(*request.body).get("kbsync")->as_string();
        sent.push_back(kbsync);
        if (kbsync == base64_encode(view(std::string_view("rejected")))) throw Error("Store rejected cached blob");
        return item_response("101");
    });
    client.with_credential_store(credentials).with_kbsync_generator([&](const HardwareId&, uint64_t) {
        generated++;
        return to_bytes("fresh");
    });
    client.send_product(account(), app(), "101", unreachable_version);
    CHECK_EQ(generated.load(), 1);
    CHECK(sent == (std::vector<std::string>{base64_encode(view(std::string_view("rejected"))),
                                            base64_encode(view(std::string_view("fresh")))}));
    Json saved = Json::parse(to_string(*credentials->get(kKbsyncCacheKey)));
    CHECK_EQ(saved["data"].str(), base64_encode(view(std::string_view("fresh"))));
}

TEST(product_kbsync_cache_ignores_wrong_account_and_malformed_data) {
    for (const Json& entry : {kbsync_entry(7, "000102030405", base64_encode(view(std::string_view("old")))),
                              kbsync_entry(123456, "wrong", base64_encode(view(std::string_view("old")))),
                              kbsync_entry(123456, "000102030405", "bad!")}) {
        auto credentials = std::make_shared<MemoryCredentials>();
        credentials->set(kKbsyncCacheKey, view(entry.dump()));
        std::vector<std::string> sent;
        int generated = 0;
        auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
            if (request.url.path().ends_with("bag.xml")) return ent_sender(request);
            sent.push_back(*Plist::parse(*request.body).get("kbsync")->as_string());
            return item_response("101");
        });
        client.with_credential_store(credentials).with_kbsync_generator([&](const HardwareId&, uint64_t) {
            ++generated;
            return to_bytes("fresh");
        });
        client.send_product(account(), app(), "101", unreachable_version);
        CHECK_EQ(generated, 1);
        CHECK(sent == std::vector<std::string>{base64_encode(view(std::string_view("fresh")))});
    }
}

TEST(product_downloads_artwork_larger_than_previous_limit) {
    CurlScope curl;
    constexpr size_t kSize = 32 * 1024 * 1024 + 1;
    LocalServer server(1, [&](const std::string&, int) {
        return std::format("HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", kSize) +
               std::string(kSize, '\x5a');
    });
    Bytes artwork = fetch_artwork_with_transport(server.url("/artwork"), nullptr);
    server.join();
    CHECK_EQ(artwork.size(), kSize);
    CHECK(std::all_of(artwork.begin(), artwork.end(), [](uint8_t byte) { return byte == 0x5a; }));
}

TEST(product_authenticated_artwork_transfer_decodes_gzip_response) {
    CurlScope curl;
    Bytes compressed = compress::deflate(view(std::string_view("fixture artwork")), compress::Format::Gzip);
    LocalServer server(1, [&](const std::string&, int) {
        return std::format("HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                           compressed.size()) +
               to_string(compressed);
    });
    auto transport = Transport::with_cookies(test::temp_dir());
    Bytes artwork = fetch_artwork_with_transport(server.url("/artwork"), transport.get());
    server.join();
    CHECK_EQ(to_string(artwork), "fixture artwork");
}

TEST(product_invalid_mobile_ipa_removes_partial_staging) {
    CurlScope curl;
    Bytes ipa = mobile_ipa("WatchOS");
    LocalServer server(1, [&](const std::string&, int) { return serve_once(ipa); });
    std::string url = server.url("/app.ipa");
    std::string directory = test::temp_dir();
    std::string destination = fs::join(directory, "failed.ipa");
    std::string temporary = destination + ".tmp";
    write_text(temporary, "stale partial");
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request&) {
        return response(std::format(R"({{"songList": [{{"URL": "{}", "metadata": {{"itemId": 42, "softwareVersionBundleId": "com.example.app", "softwareVersionExternalIdentifier": "101"}}}}]}})",
                                    url));
    });
    CatalogClient catalog;
    std::string error =
        error_of([&] { client.download_ipa(catalog, account(), app(), "101", Platform::Iphone, destination); });
    server.join();
    CHECK(error.find("validate downloaded IPA platform") != std::string::npos);
    CHECK(!fs::exists(temporary));
    CHECK(!fs::exists(destination));
}

TEST(product_downloads_validates_and_patches_mobile_ipa) {
    CurlScope curl;
    Bytes ipa = mobile_ipa("iPhoneOS");
    LocalServer server(1, [&](const std::string&, int) { return serve_once(ipa); });
    Plist product = Plist::from_json(Json::parse(std::format(
        R"({{"songList": [{{"URL": "{}", "metadata": {{"itemId": 42, "softwareVersionBundleId": "com.example.app", "softwareVersionExternalIdentifier": "101", "bundleShortVersionString": "1.2.3"}}}}]}})",
        server.url("/app.ipa"))));
    Plist* metadata = (*product.get("songList")->as_array())[0].get("metadata");
    auto release_date = *timeutil::parse_rfc3339("2024-05-01T00:00:00Z");
    Plist::Date date{double(release_date.seconds) - 978307200.0};
    metadata->set("assetToken", Plist(Bytes{1, 2, 3}));
    metadata->set("releaseDate", Plist(date));
    Bytes body = product.to_binary();
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request&) {
        Response result;
        result.status = 200;
        result.body = body;
        return result;
    });
    std::string directory = test::temp_dir();
    Account value = account();
    value.email = "person@example.test";
    CatalogClient catalog;
    std::string path = client.download_ipa(catalog, value, app(), "101", Platform::Iphone, directory);
    server.join();
    CHECK_EQ(fs::file_name(path), "com.example.app_42_1.2.3.ipa");
    CHECK(!fs::exists(path + ".tmp"));
    zip::Archive archive = zip::Archive::open_file(path);
    Plist written = Plist::parse(archive.read("iTunesMetadata.plist"));
    CHECK_EQ_V(*written.get("apple-id")->as_string(), "person@example.test");
    CHECK(*written.get("assetToken")->as_data() == (Bytes{1, 2, 3}));
    CHECK_EQ_V(written.get("releaseDate")->as_date()->seconds_since_2001, date.seconds_since_2001);
}

TEST(product_ent_download_license_required_preserves_kbsync_and_surfaces_on_ipa_download) {
    auto credentials = std::make_shared<MemoryCredentials>();
    credentials->set(kKbsyncCacheKey,
                     view(kbsync_entry(123456, "000102030405", base64_encode(view(std::string_view("valid-kbsync")))).dump()));
    std::vector<std::string> calls;
    int generated = 0;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        std::string url = request.url.str();
        calls.push_back(url);
        if (request.url.path().ends_with("bag.xml"))
            return bag(std::format(R"({{"volumeStoreDownloadProduct": "{}", "redownloadProduct": "{}", "updateProduct": "{}"}})",
                                   kEnt, kRedownload, kUpdate));
        if (url.starts_with(kEnt)) return response(R"({"failureType": "9610", "customerMessage": "License Not Found"})");
        CHECK(false);
        return response("{}");
    });
    client.with_credential_store(credentials).with_kbsync_generator([&](const HardwareId&, uint64_t) {
        ++generated;
        return to_bytes("regenerated");
    });
    CatalogClient catalog;
    try {
        client.download_ipa(catalog, account(), app(), "101", Platform::Iphone, std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseRequired));
    }
    CHECK_EQ(generated, 0);
    CHECK_EQ(calls.size(), size_t(2));
    CHECK_EQ(Json::parse(to_string(*credentials->get(kKbsyncCacheKey)))["data"].str(),
             base64_encode(view(std::string_view("valid-kbsync"))));
}

TEST(product_ent_download_token_expired_preserves_kbsync_and_surfaces_on_ipa_download) {
    auto credentials = std::make_shared<MemoryCredentials>();
    credentials->set(kKbsyncCacheKey,
                     view(kbsync_entry(123456, "000102030405", base64_encode(view(std::string_view("valid-kbsync")))).dump()));
    int generated = 0;
    auto client = DownloadProductClient::with_sender(kHardware, [&](const Request& request) {
        if (request.url.path().ends_with("bag.xml")) return bag(std::format(R"({{"volumeStoreDownloadProduct": "{}"}})", kEnt));
        return response(R"({"failureType": "2034", "customerMessage": "Your session has timed out."})");
    });
    client.with_credential_store(credentials).with_kbsync_generator([&](const HardwareId&, uint64_t) {
        ++generated;
        return to_bytes("regenerated");
    });
    CatalogClient catalog;
    try {
        client.download_ipa(catalog, account(), app(), "101", Platform::Iphone, std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::PasswordTokenExpired));
    }
    CHECK_EQ(generated, 0);
    CHECK_EQ(Json::parse(to_string(*credentials->get(kKbsyncCacheKey)))["data"].str(),
             base64_encode(view(std::string_view("valid-kbsync"))));
}

TEST(product_download_ipa_rejects_update_endpoint_response_without_sinf) {
    auto client = DownloadProductClient::with_sender(kHardware, [](const Request& request) {
        std::string url = request.url.str();
        if (request.url.path().ends_with("bag.xml"))
            return bag(std::format(R"({{"redownloadProduct": "{}", "updateProduct": "{}"}})", kRedownload, kUpdate));
        if (url.starts_with(kUpdate)) return item_response("101");
        return response("{}");
    });
    CatalogClient catalog;
    try {
        client.download_ipa(catalog, account(), app(), "101", Platform::Iphone, std::nullopt);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseRequired));
    }
}
