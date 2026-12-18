#include "store/store_download_product.h"

#include <unistd.h>

#include <cstring>

#include "core/fmt.h"

#include "assets/sap_assets.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/operation.h"
#include "core/strings.h"
#include "sap/store_agent.h"
#include "store/adi_protocol.h"
#include "store/download_file.h"
#include "store/ipa_patch.h"
#include "store/ipa_zip.h"
#include "store/serde.h"
#include "store/storefront.h"
#include "store/store_purchase.h"

namespace ipa::store {

namespace {

constexpr std::string_view kVolumePath = "/WebObjects/MZFinance.woa/wa/volumeStoreDownloadProduct";
constexpr std::string_view kRedownloadUrl = "https://downloaddispatch.itunes.apple.com/r/redownload";
constexpr std::string_view kUpdateUrl = "https://downloaddispatch.itunes.apple.com/up/updateProduct";
constexpr std::string_view kEntDownloadUrl =
    "https://downloaddispatch.itunes.apple.com/WebObjects/DownloadDispatch.woa/wa/ent/download";

std::mutex& kbsync_generation_lock() {
    static std::mutex lock;
    return lock;
}

DownloadItem decode_download_item(const Plist& value) {
    serde::map(value);
    DownloadItem item;
    item.url = serde::string_field(value, "URL");
    item.preflight_package_url = serde::string_field(value, "preflightPackageURL");
    item.artwork_url = serde::string_field(value, "artworkURL");
    if (const Plist* sinfs = value.get("sinfs")) {
        const Plist::Array* array = sinfs->as_array();
        if (!array) serde::invalid_type(serde::type_name(*sinfs), "a sequence");
        item.sinfs = *array;
    }
    if (const Plist* metadata = value.get("metadata")) item.metadata = *metadata;
    return item;
}

[[noreturn]] void throw_store_download_error(const std::string& failure_type, const std::string& customer_message) {
    const std::string& reason = customer_message.empty() ? failure_type : customer_message;
    Error error(ErrorKind::StoreDownloadError, ipa::fmt("App Store download metadata failed: {}", reason));
    error.set("failure_type", failure_type);
    error.set("customer_message", customer_message);
    throw error;
}

bool is_ent_account_error(const Error& error) {
    return error.is(ErrorKind::LicenseRequired) || error.is(ErrorKind::PasswordTokenExpired);
}

bool item_has_sinf(const DownloadItem& item) {
    for (const Plist& entry : item.sinfs) {
        const Plist* sinf = entry.as_dictionary() ? entry.get("sinf") : nullptr;
        if (sinf && sinf->as_data() && !sinf->as_data()->empty()) return true;
    }
    return false;
}

Url volume_url(const Account& account) {
    std::string host;
    if (account.pod.empty()) {
        host = "buy.itunes.apple.com";
    } else {
        if (!std::all_of(account.pod.begin(), account.pod.end(), [](char c) { return c >= '0' && c <= '9'; }))
            bail("invalid Store pod identifier");
        host = ipa::fmt("p{}-buy.itunes.apple.com", account.pod);
    }
    return with_context("invalid Store volume URL", [&] { return Url::parse(ipa::fmt("https://{}{}", host, kVolumePath)); });
}

void put_header(http::Headers& headers, const char* name, const std::string& value) {
    if (!valid_header_value(value)) bail("failed to parse header value");
    headers.set(name, value);
}

struct KbsyncJson {
    uint64_t dsid = 0;
    std::string guid;
    std::string data;
    ~KbsyncJson() { secure_zero(data); }
};

std::optional<KbsyncJson> decode_kbsync_entry(BytesView encoded) {
    try {
        Json value = Json::parse(std::string_view(reinterpret_cast<const char*>(encoded.data()), encoded.size()));
        serde::object(value);
        KbsyncJson entry;
        entry.dsid = serde::required_u64(value, "dsid");
        entry.guid = serde::required_string(value, "guid");
        entry.data = serde::required_string(value, "data");
        return entry;
    } catch (const Error&) {
        return std::nullopt;
    }
}

// serde_json::to_vec(&KbsyncCacheEntry): struct field order.
std::string encode_kbsync_entry(uint64_t dsid, const std::string& guid, const std::string& data) {
    return ipa::fmt("{{\"dsid\":{},\"guid\":{},\"data\":{}}}", dsid, json_quote(guid), json_quote(data));
}

}  // namespace

void throw_license_required() { bail(ErrorKind::LicenseRequired, "a license is required for this app"); }

DownloadProductClient::KbsyncEntry::~KbsyncEntry() { secure_zero(data); }

const Plist* DownloadItem::metadata_field(std::string_view key) const {
    if (!metadata.as_dictionary()) return nullptr;
    return metadata.get(key);
}

DownloadProductResult decode_download_product_result(const Plist& value) {
    serde::map(value);
    DownloadProductResult result;
    result.failure_type = serde::string_field(value, "failureType");
    result.customer_message = serde::string_field(value, "customerMessage");
    if (const Plist* songs = value.get("songList")) {
        const Plist::Array* array = songs->as_array();
        if (!array) serde::invalid_type(serde::type_name(*songs), "a sequence");
        for (const Plist& item : *array) result.items.push_back(decode_download_item(item));
    }
    return result;
}

bool DownloadProductResponse::is_empty_or_unavailable() const {
    if (status != 200 || !data.failure_type.empty() || !data.items.empty()) return false;
    if (data.customer_message.empty()) return true;
    std::string message = str::lower(trim_unicode(data.customer_message));
    return message == "no longer available" || message.ends_with(" no longer available");
}

Json list_versions_json(const ListVersionsOutput& output) {
    Json identifiers = Json::array();
    for (const std::string& id : output.external_version_identifiers) identifiers.push(Json(id));
    return Json::object({{"externalVersionIdentifiers", std::move(identifiers)},
                         {"latestExternalVersionID", Json(output.latest_external_version_id)}});
}

// --- construction --------------------------------------------------------------

DownloadProductClient DownloadProductClient::open_in(const std::string& state_directory,
                                                     SharedCredentials credentials) {
    HardwareId hardware_id = store_hardware_id();
    std::shared_ptr<Transport> transport = Transport::with_cookies(state_directory);
    DownloadProductClient client =
        with_sender(hardware_id, [transport](const Request& request) { return transport->send_store(request); });
    client.with_transfer_transport(transport)
        .with_credential_store(std::move(credentials))
        .with_kbsync_generator([](const HardwareId& hardware, uint64_t dsid) {
            std::shared_ptr<const assets::SapAssetBundle> bundle =
                with_context("load StoreAgent assets", [] { return assets::SapAssetBundle::load_or_download(); });
            return with_context("generate download KBSync", [&] {
                return sap::create_kbsync(*bundle, BytesView(hardware.data(), hardware.size()), dsid);
            });
        })
        .with_state_directory(state_directory);
    return client;
}

DownloadProductClient DownloadProductClient::with_sender(HardwareId hardware_id, Sender sender) {
    DownloadProductClient client;
    client.hardware_id_ = hardware_id;
    client.sender_ = std::move(sender);
    return client;
}

DownloadProductClient& DownloadProductClient::with_transfer_transport(std::shared_ptr<Transport> transport) {
    transfer_ = std::move(transport);
    return *this;
}

DownloadProductClient& DownloadProductClient::with_credential_store(SharedCredentials credentials) {
    credentials_ = std::move(credentials);
    return *this;
}

DownloadProductClient& DownloadProductClient::with_kbsync_generator(KbsyncGenerator generator) {
    kbsync_generator_ = std::move(generator);
    return *this;
}

DownloadProductClient& DownloadProductClient::with_state_directory(std::string state_directory) {
    state_directory_ = std::move(state_directory);
    return *this;
}

// --- downloads -------------------------------------------------------------------

std::string DownloadProductClient::download_ipa(const CatalogClient& catalog, const Account& account, const App& app,
                                                const std::string& version, Platform platform,
                                                const std::optional<std::string>& output) const {
    if (platform == Platform::Macos || platform == Platform::Unknown) {
        bail("mobile IPA download requires an iOS, iPadOS, tvOS, watchOS, or visionOS platform");
    }
    std::string country = storefront_country(account.store_front);
    std::string selected_version = select_mobile_download_version(
        version, platform, [&] { return catalog.latest_external_version_id(app, country, platform); });
    DownloadProductResponse response = send_product_for_platform_with_mode(
        account, app, selected_version, platform, true, [&]() -> std::string {
            if (platform == Platform::Appletv && selected_version.empty()) throw_app_not_found();
            try {
                return catalog.latest_external_version_id(app, country, platform);
            } catch (const Error& error) {
                if (allows_unpinned_redownload(platform, error)) throw_app_not_found();
                throw;
            }
        });
    const DownloadItem& item = checked_download_item(response);
    if (response.from_update_endpoint && !item_has_sinf(item)) throw_license_required();
    return download_mobile_item(account, app, item, platform, output);
}

std::string DownloadProductClient::download_mobile_item(const Account& account, const App& app,
                                                        const DownloadItem& item, Platform platform,
                                                        const std::optional<std::string>& output) const {
    if (item.url.empty()) bail("App Store download response has no IPA URL");
    std::string destination = package_destination(app, display_version(item), output, "ipa");
    std::string temporary = destination + ".tmp";
    with_context("download IPA package", [&] {
        if (transfer_) {
            download_file_with_transport(*transfer_, item.url, temporary);
        } else {
            download_file(item.url, temporary);
        }
    });
    try {
        with_context("validate downloaded IPA platform", [&] { validate_ipa_platform(temporary, platform); });
    } catch (Error& error) {
        if (::unlink(temporary.c_str()) != 0) {
            int err = errno;
            error.context(ipa::fmt("failed to remove invalid IPA {}: {} (os error {})", temporary,
                                      std::strerror(err), err));
        }
        throw;
    }
    Bytes artwork = fetch_artwork_with_transport(item.artwork_url, transfer_.get());
    try {
        patch_ipa(temporary, destination, item.metadata, account.email, artwork, item.sinfs);
    } catch (Error& error) {
        if (error.is(ErrorKind::LicenseRequired)) {
            ::unlink(temporary.c_str());
            ::unlink(resume_checkpoint_path(temporary).c_str());
            throw;
        }
        error.context("patch downloaded IPA");
        throw;
    }
    with_context("remove temporary IPA", [&] {
        if (::unlink(temporary.c_str()) != 0) throw Error::io(ipa::fmt("remove {}", temporary), errno);
    });
    ::unlink(resume_checkpoint_path(temporary).c_str());
    return destination;
}

ListVersionsOutput DownloadProductClient::list_versions(const CatalogClient& catalog, const Account& account,
                                                        const App& app, Platform platform) const {
    if (app.id <= 0 || platform == Platform::Unknown) bail("a valid app ID and platform are required");
    std::string country = storefront_country(account.store_front);
    std::string version;
    if (platform == Platform::Macos || platform == Platform::Appletv || platform == Platform::Watchos ||
        platform == Platform::Visionos) {
        version = catalog.latest_external_version_id(app, country, platform);
    }
    DownloadProductResponse response = send_product_for_platform_with_mode(
        account, app, version, platform, false,
        [&] { return catalog.latest_external_version_id(app, country, platform); });
    const DownloadItem& item = checked_item(response);
    const Plist* identifiers = item.metadata_field("softwareVersionExternalIdentifiers");
    if (!identifiers || !identifiers->as_array()) bail("download metadata has no version identifiers");
    ListVersionsOutput output;
    for (const Plist& value : *identifiers->as_array()) output.external_version_identifiers.push_back(go_display_value(value));
    const Plist* latest = item.metadata_field("softwareVersionExternalIdentifier");
    if (!latest) bail("download metadata has no latest version");
    output.latest_external_version_id = go_display_value(*latest);
    return output;
}

VersionMetadata DownloadProductClient::get_version_metadata(const Account& account, const App& app,
                                                            const std::string& version,
                                                            std::optional<Platform> platform) const {
    return get_version_metadata_with(
        account, app, version, platform,
        [&](Platform selected_platform) {
            std::string country = storefront_country(account.store_front);
            return CatalogClient().latest_external_version_id(app, country, selected_platform);
        },
        [&](const std::string& url) {
            if (transfer_) {
                std::shared_ptr<Transport> transport = transfer_;
                return read_version_metadata_with_sender(url, [transport](const Request& request) { return transport->send(request); });
            }
            return read_version_metadata_from_ipa(url);
        });
}

VersionMetadata DownloadProductClient::get_version_metadata_with(
    const Account& account, const App& app, const std::string& version, std::optional<Platform> platform,
    const std::function<std::string(Platform)>& resolve_version, const IpaMetadataReader& read_ipa) const {
    if (platform == Platform::Unknown) bail("a valid platform is required");
    Platform requested_platform = platform.value_or(Platform::Iphone);
    std::string selected_version = version;
    if (version.empty() && requested_platform == Platform::Macos) {
        selected_version = with_context("resolve latest macOS version for metadata",
                                        [&] { return resolve_version(Platform::Macos); });
    }
    DownloadProductResponse response = send_product_for_platform_with_mode(
        account, app, selected_version, requested_platform, false, [&]() -> std::string {
            if (selected_version.empty()) return resolve_version(requested_platform);
            return selected_version;
        });
    const DownloadItem& item = checked_item(response);
    auto metadata_string = [&](const char* key) {
        const Plist* value = item.metadata_field(key);
        const std::string* text = value ? value->as_string() : nullptr;
        return text ? *text : std::string();
    };
    std::string software_platform = metadata_string("software-platform");
    std::string product_type = metadata_string("product-type");
    bool response_is_mac = str::iequals(software_platform, "macos") ||
                           (software_platform.empty() && str::iequals(product_type, "mac-os-app"));
    Platform selected_platform = platform.value_or(response_is_mac ? Platform::Macos : Platform::Iphone);
    if (selected_platform == Platform::Macos) {
        // Mac packages (preflight / decrypted .pkg readers) are not part of the Android engine.
        bail("macOS package metadata is not supported");
    }
    if (item.url.empty()) bail("App Store download response has no IPA URL");
    return with_context("read version metadata from IPA", [&] { return read_ipa(item.url); });
}

DownloadProductResponse DownloadProductClient::send_product(const Account& account, const App& app,
                                                            const std::string& version,
                                                            const FallbackVersion& fallback_version) const {
    return send_product_for_platform_with_mode(account, app, version, Platform::Iphone, false, fallback_version);
}

DownloadProductResponse DownloadProductClient::send_product_for_platform_with_mode(
    const Account& account, const App& app, const std::string& version, Platform platform, bool require_entitlement,
    const FallbackVersion& fallback_version) const {
    if (app.id <= 0) bail("app ID is required for download metadata");
    std::optional<DownloadBag> bag;
    if (kbsync_generator_) {
        std::optional<DownloadBag> fetched;
        try {
            fetched = fetch_bag();
        } catch (const Error&) {
        }
        if (fetched) {
            if (fetched->ent_download) {
                std::optional<std::string> selected;
                if (version.empty()) {
                    try {
                        selected = fallback_version();
                    } catch (const Error&) {
                    }
                } else {
                    selected = version;
                }
                if (selected) {
                    try {
                        return send_ent_download(*fetched->ent_download, account, app, *selected,
                                                 fetched->finish_provisioning);
                    } catch (const Error& error) {
                        if (require_entitlement && is_ent_account_error(error)) throw;
                    }
                }
            }
            bag = std::move(fetched);
        }
    }
    const std::optional<Url> finish_url = bag ? bag->finish_provisioning : std::nullopt;
    DownloadProductResponse primary = send_request(Endpoint::Volume, account, app, version, std::nullopt, finish_url);
    if (!primary.is_empty_or_unavailable()) return primary;
    if (!bag) bag = fetch_bag();
    if (!bag->redownload) return primary;
    if (*bag->redownload != kRedownloadUrl) bail("invalid redownload endpoint in Store bag");
    std::string selected_version;
    if (version.empty() && (platform == Platform::Iphone || platform == Platform::Ipad)) {
        try {
            selected_version = fallback_version();
        } catch (Error& error) {
            if (!error.is(ErrorKind::AppNotFound)) {
                error.context("resolve version for redownload");
                throw;
            }
            selected_version.clear();
        }
    } else {
        selected_version = version;
    }
    DownloadProductResponse redownload =
        send_request(Endpoint::Redownload, account, app, selected_version,
                     selected_version.empty() ? std::optional<Milliseconds>(kDefaultAuthenticationTimeout)
                                              : std::nullopt,
                     bag->finish_provisioning);
    if (platform != Platform::Visionos &&
        (redownload.is_empty_or_unavailable() || redownload.is_empty_server_error()) && !selected_version.empty() &&
        bag->update) {
        if (*bag->update != kUpdateUrl) bail("invalid update endpoint in Store bag");
        DownloadProductResponse update =
            send_request(Endpoint::Update, account, app, selected_version, std::nullopt, bag->finish_provisioning);
        validate_strict_fallback(update, app, selected_version, "update");
        return update;
    }
    if (selected_version.empty()) {
        validate_strict_fallback(redownload, app, selected_version, "redownload");
    } else {
        validate_fallback(redownload, app, selected_version);
    }
    if (selected_version.empty() && redownload.data.failure_type.empty() &&
        (redownload.data.items.empty() || redownload.data.items.front().url.empty())) {
        bail("unpinned redownload response has no package URL");
    }
    return redownload;
}

DownloadProductClient::DownloadBag DownloadProductClient::fetch_bag() const {
    Request request = Request::get(Url::parse(ipa::fmt("https://init.itunes.apple.com/bag.xml?guid={}", guid())));
    request.headers.set("Accept", "application/xml");
    request.headers.set("User-Agent", kDefaultUserAgent);
    request.no_redirects = true;
    request.timeout = kDefaultAuthenticationTimeout;
    Response response = with_context("request Store URL bag", [&] { return sender_(request); });
    response.ensure_success();
    Plist value = response.plist(false);
    const Plist* bag = value.as_dictionary() ? value.get("urlBag") : nullptr;
    if (!bag || !bag->as_dictionary()) bail("Store URL bag is missing urlBag");
    auto string_of = [&](const char* key) -> std::optional<std::string> {
        const Plist* field = bag->get(key);
        if (field && field->as_string()) return *field->as_string();
        return std::nullopt;
    };
    std::optional<Url> finish_provisioning;
    if (auto finish = string_of("amd-finish-provisioning")) {
        try {
            Url parsed = Url::parse(*finish);
            validate_finish_url(parsed);
            finish_provisioning = std::move(parsed);
        } catch (const Error&) {
        }
    }
    return DownloadBag{string_of("volumeStoreDownloadProduct"), string_of("redownloadProduct"),
                       string_of("updateProduct"), std::move(finish_provisioning)};
}

DownloadProductResponse DownloadProductClient::send_ent_download(const std::string& endpoint, const Account& account,
                                                                 const App& app, const std::string& version,
                                                                 const std::optional<Url>& finish_url) const {
    if (endpoint != kEntDownloadUrl) bail("invalid ent/download endpoint in Store bag");
    auto parsed = parse_rust_u64(account.directory_services_id);
    if (!parsed) {
        Error error(account.directory_services_id.empty() ? "cannot parse integer from empty string"
                                                          : "invalid digit found in string");
        throw error.context("ent/download requires a numeric account DSID");
    }
    uint64_t dsid = *parsed;
    if (dsid == 0 || version.empty()) bail("ent/download requires an account DSID and version ID");
    std::string guid_text = guid();
    auto attempt_cached = [&]() -> std::optional<DownloadProductResponse> {
        std::optional<std::string> cached = cached_kbsync(dsid, guid_text);
        if (!cached) return std::nullopt;
        try {
            DownloadProductResponse response =
                send_ent_download_request(account, app, version, guid_text, *cached, finish_url);
            secure_zero(*cached);
            return response;
        } catch (const Error& error) {
            if (is_ent_account_error(error)) {
                secure_zero(*cached);
                throw;
            }
            invalidate_kbsync(dsid, guid_text, *cached);
            secure_zero(*cached);
            return std::nullopt;
        }
    };
    if (auto response = attempt_cached()) return std::move(*response);
    std::lock_guard guard(kbsync_generation_lock());
    if (auto response = attempt_cached()) return std::move(*response);
    SecretBytes blob(kbsync_generator_(hardware_id_, dsid));
    if (blob.empty()) bail("KBSync generator returned an empty blob");
    std::string data = base64_encode(blob);
    try {
        DownloadProductResponse response = send_ent_download_request(account, app, version, guid_text, data, finish_url);
        store_kbsync(dsid, guid_text, data);
        secure_zero(data);
        return response;
    } catch (const Error& error) {
        if (error.is(ErrorKind::LicenseRequired)) store_kbsync(dsid, guid_text, data);
        secure_zero(data);
        throw;
    }
}

DownloadProductResponse DownloadProductClient::send_ent_download_request(const Account& account, const App& app,
                                                                         const std::string& version,
                                                                         const std::string& guid_text,
                                                                         const std::string& kbsync,
                                                                         const std::optional<Url>& finish_url) const {
    uint8_t serial[9] = {0x54, 0xc8, 0xb0, 0xa9, 0x88, hardware_id_[2], hardware_id_[3], hardware_id_[4], hardware_id_[5]};
    Json parameters = Json::object({
        {"creditDisplay", Json("")},
        {"guid", Json(guid_text)},
        {"kbsync", Json(kbsync)},
        {"salableAdamId", Json(std::to_string(app.id))},
        {"serialNumber", Json(base64_encode(BytesView(serial, sizeof serial)))},
        {"externalVersionId", Json(version)},
    });
    Bytes body = with_context("encode ent/download plist", [&] { return encode_store_plist(parameters); });
    parameters = Json();
    Url url = Url::parse(kEntDownloadUrl);
    url.append_query_pair("guid", guid_text);
    http::Headers headers;
    headers.set("Content-Type", "application/x-www-form-urlencoded; charset=utf-8");
    put_header(headers, "iCloud-DSID", account.directory_services_id);
    put_header(headers, "X-Dsid", account.directory_services_id);
    put_header(headers, "X-Apple-Store-Front", account.store_front);
    put_header(headers, "X-Token", account.password_token);
    headers.set("User-Agent", kPurchaseUserAgent);
    headers.set("Accept-Encoding", "br, gzip, deflate");
    headers.set("Accept-Language", "en");
    headers.set("X-Apple-Client-Application", "me.majd.ipatool");
    headers.set("X-Apple-TZ", "0");
    headers.set("Content-Length", std::to_string(body.size()));
    Request request;
    request.method = "POST";
    request.url = std::move(url);
    request.headers = std::move(headers);
    request.body = std::move(body);
    request.no_redirects = true;
    request.timeout = kDefaultAuthenticationTimeout;
    Response response;
    try {
        response = with_context("send ent/download request", [&] {
            return send_store_request_with_amd(state_directory_, hardware_id_, sender_, request, finish_url);
        });
    } catch (...) {
        secure_zero(*request.body);
        throw;
    }
    secure_zero(*request.body);
    DownloadProductResponse result;
    result.status = response.status;
    result.data = response.plist_as(false, decode_download_product_result);
    validate_strict_fallback(result, app, version, "ent/download");
    if (result.data.failure_type.empty() && (result.data.items.empty() || result.data.items.front().url.empty())) {
        bail("ent/download response has no package URL");
    }
    if (!result.data.failure_type.empty()) {
        const std::string& failure = result.data.failure_type;
        if (failure == "1008" || failure == "5002" || failure == "2034" || failure == "2042") {
            throw_password_token_expired();
        }
        if (failure == "9610") throw_license_required();
        bail(ipa::fmt("ent/download returned failure {}", failure));
    }
    return result;
}

std::optional<std::string> DownloadProductClient::cached_kbsync(uint64_t dsid, const std::string& guid_text) const {
    std::lock_guard guard(shared_->mutex);
    if (shared_->cache && shared_->cache->dsid == dsid && shared_->cache->guid == guid_text &&
        !shared_->cache->data.empty()) {
        return shared_->cache->data;
    }
    if (!credentials_) return std::nullopt;
    std::optional<SecretBytes> encoded;
    try {
        encoded = credentials_->get(kKbsyncCacheKey);
    } catch (const Error&) {
        return std::nullopt;
    }
    if (!encoded) return std::nullopt;
    auto entry = decode_kbsync_entry(*encoded);
    if (!entry || entry->dsid != dsid || entry->guid != guid_text) return std::nullopt;
    try {
        SecretBytes decoded(base64_decode(entry->data));
        if (decoded.empty()) return std::nullopt;
    } catch (const Error&) {
        return std::nullopt;
    }
    shared_->cache = KbsyncEntry(entry->dsid, entry->guid, entry->data);
    return entry->data;
}

void DownloadProductClient::store_kbsync(uint64_t dsid, const std::string& guid_text, const std::string& data) const {
    {
        std::lock_guard guard(shared_->mutex);
        shared_->cache = KbsyncEntry(dsid, guid_text, data);
    }
    if (credentials_) {
        std::string encoded = encode_kbsync_entry(dsid, guid_text, data);
        try {
            credentials_->set(kKbsyncCacheKey, view(encoded));
        } catch (const Error&) {
        }
        secure_zero(encoded);
    }
}

void DownloadProductClient::invalidate_kbsync(uint64_t dsid, const std::string& guid_text,
                                              const std::string& data) const {
    KbsyncEntry rejected(dsid, guid_text, data);
    {
        std::lock_guard guard(shared_->mutex);
        if (shared_->cache && *shared_->cache == rejected) shared_->cache.reset();
    }
    if (!credentials_) return;
    try {
        auto encoded = credentials_->get(kKbsyncCacheKey);
        if (!encoded) return;
        auto saved = decode_kbsync_entry(*encoded);
        if (saved && saved->dsid == dsid && saved->guid == guid_text && saved->data == data) {
            credentials_->remove(kKbsyncCacheKey);
        }
    } catch (const Error&) {
    }
}

DownloadProductResponse DownloadProductClient::send_request(Endpoint endpoint, const Account& account, const App& app,
                                                            const std::string& version,
                                                            std::optional<Milliseconds> timeout,
                                                            const std::optional<Url>& finish_url) const {
    std::string guid_text = guid();
    Url url = endpoint == Endpoint::Volume       ? volume_url(account)
              : endpoint == Endpoint::Redownload ? Url::parse(kRedownloadUrl)
                                                 : Url::parse(kUpdateUrl);
    url.append_query_pair("guid", guid_text);
    Json parameters = Json::object({
        {"creditDisplay", Json("")},
        {"guid", Json(guid_text)},
        {"salableAdamId", Json(app.id)},
        {"serialNumber", Json("0")},
    });
    if (!version.empty()) parameters.set(endpoint == Endpoint::Volume ? "externalVersionId" : "appExtVrsId", Json(version));
    Bytes body = with_context("encode download-product plist", [&] { return encode_store_plist(parameters); });
    http::Headers headers;
    headers.set("Content-Type", "application/x-apple-plist");
    put_header(headers, "iCloud-DSID", account.directory_services_id);
    put_header(headers, "X-Dsid", account.directory_services_id);
    headers.set("User-Agent", kDefaultUserAgent);
    headers.set("Accept-Encoding", "br, gzip, deflate");
    headers.set("Accept-Language", "en");
    headers.set("X-Apple-Client-Application", "me.majd.ipatool");
    headers.set("X-Apple-TZ", "0");
    headers.set("Content-Length", std::to_string(body.size()));
    Request request;
    request.method = "POST";
    request.url = std::move(url);
    request.headers = std::move(headers);
    request.body = std::move(body);
    request.no_redirects = false;
    request.timeout = timeout;
    Response response = with_context("send Store download-product request", [&] {
        return send_store_request_with_amd(state_directory_, hardware_id_, sender_, request, finish_url);
    });
    DownloadProductResponse result;
    result.from_update_endpoint = endpoint == Endpoint::Update;
    if (response.status == 500 && response.body.empty()) {
        result.status = 500;
        result.empty_http_500 = true;
        return result;
    }
    result.status = response.status;
    result.data = with_context("decode Store download-product response",
                               [&] { return response.plist_as(false, decode_download_product_result); });
    return result;
}

// --- helpers ------------------------------------------------------------------------

const DownloadItem& checked_download_item(const DownloadProductResponse& response) {
    if (response.data.failure_type == "1008" || response.data.failure_type == "5002") throw_password_token_expired();
    return checked_item(response);
}

const DownloadItem& checked_item(const DownloadProductResponse& response) {
    const DownloadProductResult& result = response.data;
    if (result.failure_type == "2034" || result.failure_type == "2042") throw_password_token_expired();
    if (result.failure_type == "9610") throw_license_required();
    if (!result.failure_type.empty()) throw_store_download_error(result.failure_type, result.customer_message);
    if (response.status != 200 || result.items.empty()) {
        if (result.customer_message.empty()) {
            bail(ipa::fmt("App Store returned no download metadata (HTTP {})", response.status));
        }
        throw_store_download_error(result.failure_type, result.customer_message);
    }
    return result.items.front();
}

void validate_fallback(const DownloadProductResponse& response, const App& app, const std::string& version) {
    if (!response.data.failure_type.empty() || !response.data.customer_message.empty()) return;
    if (response.status != 200 || response.data.items.size() != 1) bail("redownload response has no unique app item");
    const DownloadItem& item = response.data.items.front();
    const Plist* id = item.metadata_field("itemId");
    if (!id) bail("redownload response has no app ID");
    if (go_display_value(*id) != std::to_string(app.id)) bail("redownload response does not match the requested app");
    const Plist* bundle_value = item.metadata_field("softwareVersionBundleId");
    std::string bundle = bundle_value && bundle_value->as_string() ? *bundle_value->as_string() : std::string();
    if (bundle.empty() || (!app.bundle_id.empty() && bundle != app.bundle_id)) {
        bail("redownload response does not match the requested bundle identifier");
    }
    if (!version.empty()) {
        const Plist* external = item.metadata_field("softwareVersionExternalIdentifier");
        if (!external || go_display_value(*external) != version) {
            bail("redownload response does not match the requested version");
        }
    }
}

void validate_strict_fallback(const DownloadProductResponse& response, const App& app, const std::string& version,
                              std::string_view source) {
    if (response.data.failure_type.empty() && !response.data.customer_message.empty()) {
        bail(ipa::fmt("received {} error: {}", source, response.data.customer_message));
    }
    validate_fallback(response, app, version);
}

std::string display_version(const DownloadItem& item) {
    const Plist* value = item.metadata_field("bundleShortVersionString");
    return value ? go_display_value(*value) : std::string("unknown");
}

std::string safe_filename_part(std::string_view value) {
    std::string out;
    for (size_t pos = 0; pos < value.size();) {
        auto byte = uint8_t(value[pos]);
        size_t length = byte < 0x80 ? 1 : (byte >> 5) == 0x6 ? 2 : (byte >> 4) == 0xe ? 3 : 4;
        if (length == 1) {
            char c = value[pos];
            bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
            out += keep ? c : '_';
        } else {
            out += '_';  // one replacement per Unicode scalar value
        }
        pos += std::min(length, value.size() - pos);
    }
    return out;
}

std::string package_destination(const App& app, const std::string& version, const std::optional<std::string>& output,
                                std::string_view extension) {
    std::vector<std::string> parts;
    if (!app.bundle_id.empty()) parts.push_back(safe_filename_part(app.bundle_id));
    if (app.id > 0) parts.push_back(std::to_string(app.id));
    if (!version.empty()) parts.push_back(safe_filename_part(version));
    std::string name = ipa::fmt("{}.{}", str::join(parts, "_"), extension);
    std::string destination;
    if (output && !output->empty()) {
        std::optional<fs::Metadata> meta;
        try {
            // std::fs rejects interior NUL bytes before calling stat(2).
            if (output->find('\0') != std::string::npos) throw Error("file name contained an unexpected NUL byte");
            meta = fs::metadata(*output);
        } catch (Error& error) {
            throw error.context(ipa::fmt("inspect package output {}", *output));
        }
        destination = meta && meta->is_dir() ? fs::join(*output, name) : *output;
    } else {
        char buffer[4096];
        if (!::getcwd(buffer, sizeof buffer)) {
            Error error = Error::io("getcwd", errno);
            throw error.context("read current directory");
        }
        destination = fs::join(buffer, name);
    }
    std::string file_name = fs::file_name(destination);
    if (file_name.empty() || file_name == ".." || file_name == ".") bail("package output path has no file name");
    if (op::transfer_identity()) {
        bool exists = false;
        try {
            exists = fs::symlink_metadata(destination).has_value();
        } catch (const Error&) {
        }
        if (exists) {
            Error error(ErrorKind::Io, "package output already exists; choose a new output path");
            error.set_os_error(EEXIST);
            throw error;
        }
    }
    return destination;
}

std::string http_status_display(int status) {
    static const std::pair<int, const char*> kReasons[] = {
        {200, "OK"},
        {201, "Created"},
        {204, "No Content"},
        {206, "Partial Content"},
        {301, "Moved Permanently"},
        {302, "Found"},
        {304, "Not Modified"},
        {400, "Bad Request"},
        {401, "Unauthorized"},
        {403, "Forbidden"},
        {404, "Not Found"},
        {410, "Gone"},
        {416, "Range Not Satisfiable"},
        {429, "Too Many Requests"},
        {500, "Internal Server Error"},
        {502, "Bad Gateway"},
        {503, "Service Unavailable"},
        {504, "Gateway Timeout"},
    };
    for (const auto& [code, reason] : kReasons) {
        if (code == status) return ipa::fmt("{} {}", status, reason);
    }
    return ipa::fmt("{} <unknown status code>", status);
}

Bytes fetch_artwork_with_transport(const std::string& url_text, Transport* transport) {
    if (url_text.empty()) return {};
    Url url = with_context("invalid Store artwork URL", [&] { return Url::parse(url_text); });
    if (url.scheme() != "https" && url.scheme() != "http") bail("Store artwork URL must use HTTP or HTTPS");
    std::shared_ptr<Transport> owned;
    if (!transport) {
        owned = Transport::create();
        transport = owned.get();
    }
    std::unique_ptr<http::StreamResponse> response = with_context("download Store artwork", [&] {
        return transport->stream_get(url, http::Headers(), std::nullopt, false);
    });
    if (response->status != 200) {
        bail(ipa::fmt("unexpected Store artwork status: {}", http_status_display(response->status)));
    }
    Bytes bytes = with_context("read Store artwork", [&] { return response->read_to_end(); });
    if (bytes.empty()) bail("Store artwork is empty");
    return bytes;
}

std::string select_mobile_download_version(const std::string& version, Platform platform,
                                           const std::function<std::string()>& lookup) {
    if (!version.empty() ||
        !(platform == Platform::Appletv || platform == Platform::Watchos || platform == Platform::Visionos)) {
        return version;
    }
    std::string found;
    try {
        found = lookup();
    } catch (Error& error) {
        if (platform == Platform::Appletv && allows_unpinned_redownload(platform, error)) return {};
        error.context("resolve platform version for download");
        throw;
    }
    if (found.empty()) bail("platform version lookup returned an empty version");
    return found;
}

bool allows_unpinned_redownload(Platform platform, const Error& error) {
    std::string reason = error.field("version_lookup_not_found");
    if (platform == Platform::Iphone || platform == Platform::Ipad) return reason == "ios_catalog";
    if (platform == Platform::Appletv) return reason == "platform_app" || reason == "platform_offers";
    return false;
}

}  // namespace ipa::store
