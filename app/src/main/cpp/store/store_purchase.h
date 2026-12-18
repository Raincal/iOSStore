// Free-app purchase protocol (store_purchase.rs, native backend).
#pragma once

#include <memory>
#include <optional>
#include <string>

#include "store/backend.h"
#include "store/catalog.h"
#include "store/store_api.h"

namespace ipa::store {

class PurchaseBackend {
public:
    virtual ~PurchaseBackend() = default;
    virtual HardwareId hardware_id() const = 0;
    virtual Response send_purchase(const BackendRequest& request) const = 0;
};

class NativePurchaseBackend final : public PurchaseBackend {
public:
    static NativePurchaseBackend open_in(const std::string& state_directory);
    static NativePurchaseBackend with_sender(HardwareId hardware_id, Sender sender);

    HardwareId hardware_id() const override { return hardware_id_; }
    Response send_purchase(const BackendRequest& request) const override;

private:
    HardwareId hardware_id_{};
    Sender sender_;
    std::optional<std::string> state_directory_;
};

[[noreturn]] void throw_password_token_expired();

// Throws LicenseAlreadyExists / PaidAppUnsupported / SubscriptionRequired /
// PasswordTokenExpired / StorePurchaseError (typed kinds) or plain errors.
void purchase(const PurchaseBackend& backend, const Account& account, const App& app,
              std::optional<Platform> platform);

std::string random_correlation_key();

}  // namespace ipa::store
