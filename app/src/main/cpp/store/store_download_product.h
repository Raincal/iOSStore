// Native Store download-product requests, version history metadata and IPA
// download/patching (store_download_product.rs; iOS-family platforms only).
#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/plist.h"
#include "store/backend.h"
#include "store/catalog.h"
#include "store/credentials.h"
#include "store/ipa_metadata.h"
#include "store/serde.h"
#include "store/store_api.h"

namespace ipa::store {

[[noreturn]] void throw_license_required();

struct DownloadItem {
    std::string url;
    std::string preflight_package_url;
    std::string artwork_url;
    std::vector<Plist> sinfs;
    Plist metadata = Plist::dictionary();

    const Plist* metadata_field(std::string_view key) const;
};

struct DownloadProductResult {
    std::string failure_type;
    std::string customer_message;
    std::vector<DownloadItem> items;
};
DownloadProductResult decode_download_product_result(const Plist& value);

struct DownloadProductResponse {
    int status = 0;
    DownloadProductResult data;
    bool empty_http_500 = false;
    bool from_update_endpoint = false;

    bool is_empty_server_error() const { return empty_http_500; }
    bool is_empty_or_unavailable() const;
};

struct ListVersionsOutput {
    std::vector<std::string> external_version_identifiers;
    std::string latest_external_version_id;
};
Json list_versions_json(const ListVersionsOutput& output);

// (hardware id, dsid) -> KBSync blob.
using KbsyncGenerator = std::function<Bytes(const HardwareId&, uint64_t)>;

class DownloadProductClient {
public:
    static DownloadProductClient open_in(const std::string& state_directory, SharedCredentials credentials);
    static DownloadProductClient with_sender(HardwareId hardware_id, Sender sender);
    DownloadProductClient& with_transfer_transport(std::shared_ptr<Transport> transport);
    DownloadProductClient& with_credential_store(SharedCredentials credentials);
    DownloadProductClient& with_kbsync_generator(KbsyncGenerator generator);
    DownloadProductClient& with_state_directory(std::string state_directory);

    // Download an owned mobile app, validate its platform and publish a patched IPA.
    std::string download_ipa(const CatalogClient& catalog, const Account& account, const App& app,
                             const std::string& version, Platform platform,
                             const std::optional<std::string>& output) const;
    ListVersionsOutput list_versions(const CatalogClient& catalog, const Account& account, const App& app,
                                     Platform platform) const;
    VersionMetadata get_version_metadata(const Account& account, const App& app, const std::string& version,
                                         std::optional<Platform> platform) const;

    using FallbackVersion = std::function<std::string()>;
    using IpaMetadataReader = std::function<VersionMetadata(const std::string& url)>;
    VersionMetadata get_version_metadata_with(const Account& account, const App& app, const std::string& version,
                                              std::optional<Platform> platform,
                                              const std::function<std::string(Platform)>& resolve_version,
                                              const IpaMetadataReader& read_ipa) const;
    DownloadProductResponse send_product(const Account& account, const App& app, const std::string& version,
                                         const FallbackVersion& fallback_version) const;
    DownloadProductResponse send_product_for_platform_with_mode(const Account& account, const App& app,
                                                                const std::string& version, Platform platform,
                                                                bool require_entitlement,
                                                                const FallbackVersion& fallback_version) const;

private:
    struct KbsyncEntry {
        uint64_t dsid = 0;
        std::string guid;
        std::string data;
        KbsyncEntry() = default;
        KbsyncEntry(uint64_t dsid, std::string guid, std::string data)
            : dsid(dsid), guid(std::move(guid)), data(std::move(data)) {}
        KbsyncEntry(const KbsyncEntry&) = default;
        KbsyncEntry& operator=(const KbsyncEntry&) = default;
        ~KbsyncEntry();
        bool operator==(const KbsyncEntry& other) const {
            return dsid == other.dsid && guid == other.guid && data == other.data;
        }
    };
    struct Shared {
        std::mutex mutex;
        std::optional<KbsyncEntry> cache;
    };
    enum class Endpoint { Volume, Redownload, Update };
    struct DownloadBag {
        std::optional<std::string> ent_download, redownload, update;
        std::optional<Url> finish_provisioning;
    };

    std::string download_mobile_item(const Account& account, const App& app, const DownloadItem& item,
                                     Platform platform, const std::optional<std::string>& output) const;
    DownloadBag fetch_bag() const;
    DownloadProductResponse send_ent_download(const std::string& endpoint, const Account& account, const App& app,
                                              const std::string& version,
                                              const std::optional<Url>& finish_url = std::nullopt) const;
    DownloadProductResponse send_ent_download_request(const Account& account, const App& app,
                                                      const std::string& version, const std::string& guid,
                                                      const std::string& kbsync,
                                                      const std::optional<Url>& finish_url = std::nullopt) const;
    std::optional<std::string> cached_kbsync(uint64_t dsid, const std::string& guid) const;
    void store_kbsync(uint64_t dsid, const std::string& guid, const std::string& data) const;
    void invalidate_kbsync(uint64_t dsid, const std::string& guid, const std::string& data) const;
    DownloadProductResponse send_request(Endpoint endpoint, const Account& account, const App& app,
                                         const std::string& version,
                                         std::optional<Milliseconds> timeout = std::nullopt,
                                         const std::optional<Url>& finish_url = std::nullopt) const;
    std::string guid() const { return guid_for(hardware_id_); }

    HardwareId hardware_id_{};
    Sender sender_;
    std::optional<std::string> state_directory_;
    std::shared_ptr<Transport> transfer_;
    KbsyncGenerator kbsync_generator_;
    SharedCredentials credentials_;
    std::shared_ptr<Shared> shared_ = std::make_shared<Shared>();
};

// Exposed helpers (tests).
const DownloadItem& checked_item(const DownloadProductResponse& response);
const DownloadItem& checked_download_item(const DownloadProductResponse& response);
void validate_fallback(const DownloadProductResponse& response, const App& app, const std::string& version);
void validate_strict_fallback(const DownloadProductResponse& response, const App& app, const std::string& version,
                              std::string_view source);
std::string display_version(const DownloadItem& item);
std::string package_destination(const App& app, const std::string& version, const std::optional<std::string>& output,
                                std::string_view extension);
std::string safe_filename_part(std::string_view value);
Bytes fetch_artwork_with_transport(const std::string& url, Transport* transport);
std::string select_mobile_download_version(const std::string& version, Platform platform,
                                           const std::function<std::string()>& lookup);
bool allows_unpinned_redownload(Platform platform, const Error& error);
std::string http_status_display(int status);

}  // namespace ipa::store
