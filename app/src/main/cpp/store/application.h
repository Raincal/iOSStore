// Account-scoped application workflows (application/{account,library,download,
// catalog}.rs) behind the fixed store_api.h interface.
#pragma once

#include <functional>
#include <optional>
#include <string>

#include "store/catalog.h"
#include "store/credentials.h"
#include "store/store_api.h"
#include "store/store_login.h"

namespace ipa::store {

struct ApplicationContext {
    std::string state_directory;
    SharedCredentials credentials;
    AccountStore accounts() const { return AccountStore(credentials); }
};

// config().state_dir + FileCredentials(config().state_dir, config().passphrase).
ApplicationContext application_context();

// application::account::AccountChanged.
[[noreturn]] void throw_account_changed();
bool same_account_identity(const Account& left, const Account& right);
void require_same_identity(const Account& before, const Account& after);

Account login_native(const ApplicationContext& context, LoginInput input);
// refresh_with: REFRESH_LOCK, rotated-token reuse and identity pinning.
Account refresh_with(const AccountStore& accounts, const Account& account,
                     const std::function<Account()>& perform_login);
Account refresh(const ApplicationContext& context, const Account& account);

struct AppIdentity {
    std::optional<int64_t> app_id;
    std::optional<std::string> bundle_identifier;
    std::optional<Platform> platform;

    void validate() const;
    App resolve(const Account& account) const;
};

// download::retry_download: three attempts; PasswordTokenExpired refreshes,
// LicenseRequired (when acquiring) requests a purchase.
template <typename T>
std::pair<T, bool> retry_download(Account& account, bool acquire_license,
                                  const std::function<Account(const Account&)>& refresh,
                                  const std::function<T(const Account&, bool&, bool&)>& attempt);

}  // namespace ipa::store

#include <thread>

#include "core/operation.h"

namespace ipa::store {

template <typename T>
std::pair<T, bool> retry_download(Account& account, bool acquire_license,
                                  const std::function<Account(const Account&)>& refresh,
                                  const std::function<T(const Account&, bool&, bool&)>& attempt) {
    bool purchase_required = false;
    bool purchased = false;
    bool token_expired = false;
    for (int attempt_index = 0; attempt_index < 3; ++attempt_index) {
        op::check();
        try {
            if (token_expired) account = refresh(account);
            T output = attempt(account, purchase_required, purchased);
            return {std::move(output), purchased};
        } catch (const Error& error) {
            if (attempt_index >= 2) throw;
            if (error.is(ErrorKind::PasswordTokenExpired)) {
                token_expired = true;
            } else if (acquire_license && error.is(ErrorKind::LicenseRequired)) {
                purchase_required = true;
                token_expired = false;
            } else {
                throw;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    bail("download retry loop always returns on its final attempt");
}

}  // namespace ipa::store
