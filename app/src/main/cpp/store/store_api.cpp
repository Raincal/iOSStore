// store_api.h implementation and the application workflows behind it.
#include "store/store_api.h"

#include "core/fmt.h"
#include <mutex>

#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/operation.h"
#include "core/strings.h"
#include "store/application.h"
#include "store/state.h"
#include "store/store_download_product.h"
#include "store/store_owned.h"
#include "store/store_purchase.h"
#include "store/storefront.h"

namespace ipa::store {

// --- application/account.rs ------------------------------------------------------

namespace {

std::mutex& refresh_lock() {
    static std::mutex lock;
    return lock;
}

template <typename Backend, typename T>
T with_account(const ApplicationContext& context, const std::function<Backend()>& prepare_backend,
               const std::function<T(const Backend&, const Account&)>& work) {
    Account account = context.accounts().load();
    // Preserve the early missing-account failure before loading pinned frameworks.
    Backend backend = prepare_backend();
    try {
        return work(backend, account);
    } catch (const Error& error) {
        if (!error.is(ErrorKind::PasswordTokenExpired)) throw;
    }
    account = refresh(context, account);
    op::check();
    return work(backend, account);
}

std::string ascii_lower(std::string_view text) { return str::lower(text); }

}  // namespace

ApplicationContext application_context() {
    EngineConfig engine = config();
    if (engine.passphrase.empty()) bail(ErrorKind::CredentialUnlockRequired, "unlock encrypted credential storage to continue");
    ApplicationContext context;
    context.state_directory = engine.state_dir;
    context.credentials = with_context("open encrypted credential store", [&] {
        return std::make_shared<FileCredentials>(engine.state_dir, engine.passphrase);
    });
    secure_zero(engine.passphrase);
    return context;
}

void throw_account_changed() {
    bail(ErrorKind::AccountChanged, "the account changed; reload it and review the operation before retrying");
}

bool same_account_identity(const Account& left, const Account& right) {
    return left.directory_services_id == right.directory_services_id && str::iequals(left.email, right.email) &&
           left.store_front == right.store_front;
}

void require_same_identity(const Account& before, const Account& after) {
    if (op::is_active() && !same_account_identity(before, after)) throw_account_changed();
}

Account login_native(const ApplicationContext& context, LoginInput input) {
    op::stage(op::Stage::Preparing);
    NativeAuthenticationBackend backend = NativeAuthenticationBackend::open_in(context.state_directory);
    op::stage(op::Stage::Authenticating);
    return login(backend, context.accounts(), std::move(input));
}

Account refresh_with(const AccountStore& accounts, const Account& account,
                     const std::function<Account()>& perform_login) {
    std::lock_guard guard(refresh_lock());
    op::check();
    // Another request may already have rotated the token while this thread waited.
    if (auto current = accounts.load_optional()) {
        require_same_identity(account, *current);
        if (same_account_identity(account, *current) && !current->password_token.empty() &&
            current->password_token != account.password_token) {
            return std::move(*current);
        }
    }
    Account refreshed = perform_login();
    require_same_identity(account, refreshed);
    return refreshed;
}

Account refresh(const ApplicationContext& context, const Account& account) {
    return refresh_with(context.accounts(), account, [&] {
        return login_native(context, LoginInput(account.email, account.password, std::string()));
    });
}

// --- application/library.rs -------------------------------------------------------

void AppIdentity::validate() const {
    if ((!app_id || *app_id <= 0) && (!bundle_identifier || bundle_identifier->empty())) {
        bail("either the app ID or the bundle identifier must be specified");
    }
}

App AppIdentity::resolve(const Account& account) const {
    validate();
    op::stage(op::Stage::Metadata);
    if (bundle_identifier && !bundle_identifier->empty()) {
        return lookup_for_account(CatalogClient(), std::nullopt, *bundle_identifier,
                                  storefront_country(account.store_front), platform);
    }
    if (!app_id) bail("app ID is required");
    App app;
    app.id = *app_id;
    return app;
}

namespace {

AppIdentity identity(int64_t app_id, const std::string& bundle_id) {
    AppIdentity out;
    if (app_id > 0) out.app_id = app_id;
    if (!bundle_id.empty()) out.bundle_identifier = bundle_id;
    out.platform = Platform::Iphone;
    return out;
}

}  // namespace

Json account_json(const Account& account) {
    auto country = country_code_from_storefront(account.store_front);
    Json out = Json::object({
        {"email", Json(account.email)},
        {"name", Json(account.name)},
        {"directoryServicesId", Json(account.directory_services_id)},
        {"storeFront", Json(account.store_front)},
        {"country", country ? Json(*country) : Json()},
        {"pod", Json(account.pod)},
    });
    out.sort_all_objects();  // serde_json::Value without preserve_order
    return out;
}

Account login(const std::string& email, const std::string& password, const std::string& code) {
    ApplicationContext context = application_context();
    // engine::login trims the Apple ID and the 2FA code (str::trim).
    return login_native(context, LoginInput(std::string(trim_unicode(email)), password, std::string(trim_unicode(code))));
}

std::optional<Account> load_account() { return application_context().accounts().load_optional(); }

void logout() {
    ApplicationContext context = application_context();
    try {
        context.accounts().revoke();
    } catch (const Error& error) {
        if (error.message().find("not found") == std::string::npos) throw;
    }
    try {
        fs::remove_file(fs::join(context.state_directory, kCookieJarFileName));
    } catch (const Error&) {
    }
}

bool purchase(int64_t app_id, const std::string& bundle_id) {
    ApplicationContext context = application_context();
    AppIdentity app_identity = identity(app_id, bundle_id);
    app_identity.validate();
    return with_account<NativePurchaseBackend, bool>(
        context, [&] { return NativePurchaseBackend::open_in(context.state_directory); },
        [&](const NativePurchaseBackend& backend, const Account& account) {
            App app = app_identity.resolve(account);
            op::stage(op::Stage::Licensing);
            try {
                store::purchase(backend, account, app, app_identity.platform);
                return false;
            } catch (const Error& error) {
                if (error.is(ErrorKind::LicenseAlreadyExists)) return true;
                throw;
            }
        });
}

Json purchases(size_t page, size_t limit) {
    ApplicationContext context = application_context();
    if (page == 0 || limit == 0 || limit > kOwnedMaxLimit) {
        bail(ipa::fmt("page must be positive and max results must be between 1 and {}", kOwnedMaxLimit));
    }
    op::stage(op::Stage::Metadata);
    OwnedAppsOutput output = with_account<NativeOwnedBackend, OwnedAppsOutput>(
        context, [&] { return NativeOwnedBackend::open_in(context.state_directory); },
        [&](const NativeOwnedBackend& backend, const Account& account) {
            return owned_apps(backend, account, page, limit, Platform::Iphone);
        });
    Json out = owned_apps_json(output);
    out.sort_all_objects();
    return out;
}

Json versions(int64_t app_id, const std::string& bundle_id) {
    ApplicationContext context = application_context();
    AppIdentity app_identity = identity(app_id, bundle_id);
    app_identity.validate();
    struct Backends {
        DownloadProductClient client;
        CatalogClient catalog;
    };
    ListVersionsOutput output = with_account<Backends, ListVersionsOutput>(
        context,
        [&] { return Backends{DownloadProductClient::open_in(context.state_directory, context.credentials), CatalogClient()}; },
        [&](const Backends& backends, const Account& account) {
            return backends.client.list_versions(backends.catalog, account, app_identity.resolve(account),
                                                 app_identity.platform.value_or(Platform::Iphone));
        });
    Json out = list_versions_json(output);
    out.sort_all_objects();
    return out;
}

Json version_metadata(int64_t app_id, const std::string& bundle_id, const std::string& version_id) {
    ApplicationContext context = application_context();
    AppIdentity app_identity = identity(app_id, bundle_id);
    app_identity.validate();
    if (version_id.empty()) bail("an external version ID is required");
    VersionMetadata metadata = with_account<DownloadProductClient, VersionMetadata>(
        context, [&] { return DownloadProductClient::open_in(context.state_directory, context.credentials); },
        [&](const DownloadProductClient& client, const Account& account) {
            return client.get_version_metadata(account, app_identity.resolve(account), version_id,
                                               app_identity.platform);
        });
    return version_metadata_json(metadata);
}

// --- application/download.rs -------------------------------------------------------

namespace {

std::string transfer_identity_for(const Account& account, const DownloadRequest& request) {
    Json tuple = Json::array({
        Json(account.directory_services_id),
        Json(ascii_lower(account.email)),
        Json(account.store_front),
        request.app_id > 0 ? Json(request.app_id) : Json(),
        !request.bundle_id.empty() ? Json(request.bundle_id) : Json(),
        Json(platform_name(Platform::Iphone)),
        Json(request.external_version_id),
    });
    std::string encoded = tuple.dump();
    std::string digest = crypto::sha256_hex(view(encoded));
    secure_zero(encoded);
    return digest;
}

DownloadResult download_inner(const ApplicationContext& context, const DownloadRequest& request) {
    op::stage(op::Stage::Preparing);
    std::optional<int64_t> app_id;
    if (request.app_id > 0) app_id = request.app_id;
    std::optional<std::string> bundle_identifier;
    if (!request.bundle_id.empty()) bundle_identifier = request.bundle_id;
    if (!app_id && !bundle_identifier) bail("either the app ID or the bundle identifier must be specified");
    std::optional<Platform> requested_platform = Platform::Iphone;
    Platform platform = Platform::Iphone;
    AccountStore account_store = context.accounts();
    Account account = account_store.load();
    op::stage(op::Stage::Metadata);
    DownloadProductClient backend = DownloadProductClient::open_in(context.state_directory, context.credentials);
    CatalogClient catalog;
    bool not_in_account_storefront = false;
    std::optional<std::string> output;
    if (!request.output_dir.empty()) output = request.output_dir;
    std::pair<std::string, bool> result;
    try {
        result = retry_download<std::string>(
            account, request.purchase, [&](const Account& current) { return refresh(context, current); },
            [&](const Account& current, bool& purchase_required, bool& purchased) -> std::string {
                App app;
                app.id = app_id.value_or(0);
                app.bundle_id = bundle_identifier.value_or("");
                std::string country = storefront_country(current.store_front);
                bool missing_in_account_region = false;
                try {
                    if (bundle_identifier) {
                        app = catalog.lookup(std::nullopt, *bundle_identifier, country, requested_platform);
                    } else if (app.id > 0) {
                        app = catalog.lookup(app.id, std::nullopt, country, requested_platform);
                    }
                } catch (const Error& error) {
                    if (!(app.id > 0 && error.is(ErrorKind::AppNotFound))) throw;
                    missing_in_account_region = true;
                }
                not_in_account_storefront = missing_in_account_region;
                op::check();
                if (purchase_required) {
                    op::stage(op::Stage::Licensing);
                    NativePurchaseBackend purchase_backend = NativePurchaseBackend::open_in(context.state_directory);
                    try {
                        store::purchase(purchase_backend, current, app, requested_platform);
                    } catch (Error& error) {
                        if (error.is(ErrorKind::LicenseAlreadyExists)) {
                            // already licensed
                        } else if (missing_in_account_region && error.is(ErrorKind::StorePurchaseError)) {
                            add_account_region_unavailable(error, country);
                            throw;
                        } else {
                            throw;
                        }
                    }
                    purchase_required = false;
                    purchased = true;
                }
                op::stage(op::Stage::Downloading);
                try {
                    return backend.download_ipa(catalog, current, app, request.external_version_id, platform, output);
                } catch (Error& error) {
                    if (missing_in_account_region && error.is(ErrorKind::StoreDownloadError)) {
                        add_account_region_unavailable(error, country);
                    }
                    throw;
                }
            });
    } catch (Error& error) {
        if (not_in_account_storefront && error.is(ErrorKind::LicenseRequired)) {
            if (auto country = country_code_from_storefront(account.store_front)) {
                add_account_region_unavailable(error, *country);
            }
        }
        throw;
    }
    return DownloadResult{result.first, result.second};
}

}  // namespace

DownloadResult download(const DownloadRequest& request) {
    ApplicationContext context = application_context();
    AppIdentity app_identity;
    if (request.app_id > 0) app_identity.app_id = request.app_id;
    if (!request.bundle_id.empty()) app_identity.bundle_identifier = request.bundle_id;
    app_identity.platform = Platform::Iphone;
    app_identity.validate();
    if (std::shared_ptr<const op::Operation> active = op::current()) {
        Account account = context.accounts().load();
        std::string identity_hash = transfer_identity_for(account, request);
        wipe(account);
        return active->with_transfer_identity(identity_hash)->run([&] { return download_inner(context, request); });
    }
    return download_inner(context, request);
}

// --- environment ----------------------------------------------------------------------

SapConfig fetch_sap_config() {
    EngineConfig engine = config();
    secure_zero(engine.passphrase);
    return NativeAuthenticationBackend::open_in(engine.state_dir).sap_config();
}

}  // namespace ipa::store
