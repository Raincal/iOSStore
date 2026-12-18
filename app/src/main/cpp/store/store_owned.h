// Purchase history (store_owned.rs): DAAP login/update/items flow, DMAP record
// parsing, merge and page selection.
#pragma once

#include <ctime>
#include <optional>
#include <string>
#include <vector>

#include "core/timeutil.h"
#include "sap/sap_signer.h"
#include "store/backend.h"
#include "store/catalog.h"
#include "store/store_api.h"

namespace ipa::store {

inline constexpr size_t kOwnedDefaultLimit = 10;
inline constexpr size_t kOwnedMaxLimit = 100;

class OwnedBackend {
public:
    virtual ~OwnedBackend() = default;
    virtual HardwareId hardware_id() const = 0;
    virtual SapConfig sap_config() const = 0;
    virtual Response send_history(const BackendRequest& request, const ActionSigner* signer) const = 0;
};

class NativeOwnedBackend final : public OwnedBackend {
public:
    static NativeOwnedBackend open_in(const std::string& state_directory);
    static NativeOwnedBackend with_sender(HardwareId hardware_id, Sender sender);

    HardwareId hardware_id() const override { return hardware_id_; }
    SapConfig sap_config() const override;
    Response send_history(const BackendRequest& request, const ActionSigner* signer) const override;

private:
    HardwareId hardware_id_{};
    Sender sender_;
};

struct OwnedAppsOutput {
    size_t count = 0;
    size_t total_count = 0;
    size_t page = 0;
    std::vector<App> apps;
};
Json owned_apps_json(const OwnedAppsOutput& output);

OwnedAppsOutput owned_apps(const OwnedBackend& backend, const Account& account, size_t page, size_t limit,
                           std::optional<Platform> platform);
OwnedAppsOutput owned_apps_with_signer(const OwnedBackend& backend, const Account& account, size_t page,
                                       size_t limit, std::optional<Platform> platform, const ActionSigner& signer);

std::vector<App> parse_owned_apps(BytesView data);
std::vector<App> merge_owned_apps(std::vector<App> apps);
OwnedAppsOutput select_page(std::vector<App> apps, size_t page, size_t limit, std::optional<Platform> platform);
void check_history_response(std::string_view label, const Response& response);
Bytes items_body(uint32_t session, uint32_t revision, timeutil::Timestamp now);
http::Headers history_headers(const Account& account, const std::string& storefront, const std::string& guid,
                              timeutil::Timestamp now);
bool valid_history_path(std::string_view path);
std::string resolve_timezone_label(const std::optional<std::string>& value);
bool valid_tzif_bytes(BytesView bytes);

// Closes `signer`, combining errors like the Rust match on (result, close).
template <typename T, typename F>
T with_sap_signer(const SapConfig& config, const HardwareId& hardware_id, const char* open_context,
                  const char* close_context, F&& work);

}  // namespace ipa::store

#include "store/sap_scope.inl"
