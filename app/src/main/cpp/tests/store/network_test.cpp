// Optional public-endpoint checks (no Apple account): IPA_NETWORK_TESTS=1.
#include <cstdlib>

#include "platform/host/host_platform.h"
#include "store/catalog.h"
#include "store/store_login.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {
bool network_enabled() {
    const char* value = std::getenv("IPA_NETWORK_TESTS");
    return value && std::string_view(value) == "1";
}
struct CurlScope {
    CurlScope() { http::set_client(host::make_curl_client()); }
    ~CurlScope() { http::set_client(nullptr); }
};
}  // namespace

TEST(network_fetches_current_apple_bag_with_legacy_endpoint_fallbacks) {
    if (!network_enabled()) return;
    CurlScope curl;
    auto transport = Transport::create();
    NativeAuthenticationBackend backend = NativeAuthenticationBackend::with_sender(
        {0x02, 0, 0, 0, 0, 0x01}, [transport](const Request& request) { return transport->send(request); });
    SapConfig config = backend.sap_config();
    CHECK_EQ(config.version, 200u);
    CHECK_EQ(config.setup_url.scheme(), "https");
    CHECK_EQ(config.amd_finish_url.scheme(), "https");
}

TEST(network_public_catalog_lookup_and_version_id) {
    if (!network_enabled()) return;
    CurlScope curl;
    CatalogClient catalog;
    // Apple Pages (public catalog entry).
    App app = catalog.lookup(361309726, std::nullopt, "US", Platform::Iphone);
    CHECK_EQ(app.id, int64_t(361309726));
    CHECK_EQ(app.bundle_id, "com.apple.Pages");
    CHECK(!app.version.empty());
    App by_bundle = catalog.lookup(std::nullopt, "com.apple.Pages", "US", Platform::Iphone);
    CHECK_EQ(by_bundle.id, app.id);
    std::string version = catalog.latest_external_version_id(app, "US", Platform::Iphone);
    CHECK(!version.empty());
    CHECK(str::all_digits(version));
    try {
        catalog.lookup(1, std::nullopt, "US", Platform::Iphone);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AppNotFound));
    }
}
