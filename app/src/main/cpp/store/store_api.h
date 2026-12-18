// Account-scoped App Store workflows used by the engine dispatcher: login,
// purchases, versions, downloads and the Store transport behind them.
//
// State lives under config().state_dir: the encrypted "account" and "kbsync-v1"
// credential items (credentials.h), the "cookies" jar (cookies.h) and adi/.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/json.h"
#include "core/sap_config.h"

namespace ipa::store {

struct Account {
    std::string email;
    std::string password_token;
    std::string directory_services_id;
    std::string name;
    std::string store_front;
    std::string password;
    std::string pod;
};

// {"email","name","directoryServicesId","storeFront","country","pod"} (engine account_json).
Json account_json(const Account& account);

// --- Account -------------------------------------------------------------------
// login_native: SAP-signed native authentication with Store ADI provisioning.
// Throws ErrorKind::AuthCodeRequired when a 2FA code is needed.
Account login(const std::string& email, const std::string& password, const std::string& code);
std::optional<Account> load_account();
// Removes the saved account (missing is not an error) and the cookie jar.
void logout();

// --- Library -------------------------------------------------------------------
// Returns true when the account already owned the app (LicenseAlreadyExists).
bool purchase(int64_t app_id, const std::string& bundle_id);
// OwnedAppsOutput: {"count","totalCount","page","apps":[App...]} (serde names).
Json purchases(size_t page, size_t limit);
// ListVersionsOutput: {"externalVersionIdentifiers":[..],"latestExternalVersionID":".."}.
Json versions(int64_t app_id, const std::string& bundle_id);
// VersionMetadata: {"displayVersion","releaseDate"}.
Json version_metadata(int64_t app_id, const std::string& bundle_id, const std::string& version_id);

// --- Download ------------------------------------------------------------------
struct DownloadRequest {
    int64_t app_id = 0;
    std::string bundle_id;
    std::string external_version_id;
    std::string output_dir;
    bool purchase = true;  // acquire a free license when required
};
struct DownloadResult {
    std::string output;
    bool purchased = false;
};
// application::download with platform iPhone, no FairPlay post-processing.
DownloadResult download(const DownloadRequest& request);

// Two-letter country code for a storefront id ("143465-19,29" -> "CN").
std::optional<std::string> country_code_from_storefront(const std::string& store_front);

// NativeAuthenticationBackend::open_in(state_dir).sap_config(): fetch Apple's URL
// bag (init.itunes.apple.com/bag.xml, no redirects, cookie-jar transport) and
// resolve the SAP configuration (used by the environment check).
SapConfig fetch_sap_config();

}  // namespace ipa::store
