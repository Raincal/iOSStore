// App Store login protocol (store_login.rs, NativeAuthenticationBackend only).
#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "adi/adi_machine.h"
#include "core/sap_config.h"
#include "core/timeutil.h"
#include "store/backend.h"
#include "store/credentials.h"
#include "store/store_api.h"

namespace ipa::store {

struct LoginInput {
    std::string email;
    std::string password;
    std::string auth_code;
    LoginInput() = default;
    LoginInput(std::string email, std::string password, std::string auth_code)
        : email(std::move(email)), password(std::move(password)), auth_code(std::move(auth_code)) {}
    LoginInput(LoginInput&&) = default;
    LoginInput(const LoginInput&) = default;
    ~LoginInput();
};

class AuthenticationBackend {
public:
    virtual ~AuthenticationBackend() = default;
    virtual HardwareId hardware_id() const = 0;
    virtual SapConfig sap_config() const = 0;
    virtual Response send_authentication(const BackendRequest& request, const ActionSigner& signer) const = 0;
    // nullptr when the backend has no Store ADI state.
    virtual std::unique_ptr<adi::AmdProvider> open_amd_provider() const { return nullptr; }
    virtual Response send_amd_request(const Request& request) const;
};

class NativeAuthenticationBackend final : public AuthenticationBackend {
public:
    static NativeAuthenticationBackend open_in(const std::string& state_directory);
    static NativeAuthenticationBackend with_sender(HardwareId hardware_id, Sender sender);

    HardwareId hardware_id() const override { return hardware_id_; }
    SapConfig sap_config() const override;
    Response send_authentication(const BackendRequest& request, const ActionSigner& signer) const override;
    std::unique_ptr<adi::AmdProvider> open_amd_provider() const override;
    Response send_amd_request(const Request& request) const override { return sender_(request); }

private:
    HardwareId hardware_id_{};
    Sender sender_;
    std::optional<std::string> state_directory_;
};

using SleepFunction = std::function<void(std::chrono::milliseconds)>;

// Login with the real SAP signer (opened from the backend's bag) and save the account.
Account login(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input);
Account login_with_signer(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input,
                          const ActionSigner& signer);
Account login_with_config(const AuthenticationBackend& backend, const AccountStore& accounts, LoginInput input,
                          const SapConfig& config, const ActionSigner& signer, const SleepFunction& sleep);

// Exposed for tests.
std::chrono::milliseconds retry_delay_at(const Response& response, size_t retry, timeutil::Timestamp now);
std::optional<std::string> dsid_from_set_cookies(const std::vector<std::string>& set_cookies);

}  // namespace ipa::store
