// Store ADI (X-Apple-AMD / X-Apple-AMD-M) request glue: provisioning
// challenges and AMD-aware Store request sending (port of adi/mod.rs; the
// Unicorn CoreADI machine itself lives in adi/).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

#include "adi/adi_machine.h"
#include "core/url.h"
#include "store/transport.h"

namespace ipa::store {

inline constexpr const char* kAmdHeader = "X-Apple-AMD";
inline constexpr const char* kAmdMHeader = "X-Apple-AMD-M";
inline constexpr const char* kAmdActionHeader = "x-apple-amd-action";
inline constexpr const char* kAmdDataHeader = "x-apple-amd-data";
inline constexpr const char* kDefaultFinishProvisioningUrl = "https://auth.itunes.apple.com/auth/v1/otp/1.5/finish";

// Serializes Store ADI proof generation and adi.pb updates process-wide.
std::mutex& adi_state_lock();

// Factory used to open the AMD provider (tests inject fakes).
using AmdProviderFactory = std::function<std::unique_ptr<adi::AmdProvider>(const std::string& state_dir)>;
void set_amd_provider_factory(AmdProviderFactory factory);  // empty -> adi::open_default_machine
std::unique_ptr<adi::AmdProvider> open_amd_provider(const std::string& state_dir);

// Error message of adi::DeviceProvisioningRequired.
[[noreturn]] void throw_device_provisioning_required(std::string_view action);

void validate_finish_url(const Url& url);
bool is_store_amd_url(const Url& url);
std::optional<std::string_view> amd_action_from_customer_message(std::string_view message);

adi::AmdHeaders provision_store(const Sender& sender, const std::string& guid, adi::AmdProvider& provider,
                                const Url& finish_url, std::string_view challenge_b64);

struct AmdActionOutcome {
    bool retry = false;
    bool omit_amd_once = false;
};

AmdActionOutcome handle_amd_action(const Sender& sender, const std::string& guid, adi::AmdProvider& provider,
                                   const Url& finish_url, std::string_view action,
                                   std::optional<std::string_view> challenge, uint32_t& steps);

// Sends a Store commerce request with AMD headers when `state_directory` is set
// and the URL is a Store AMD origin, servicing RP/SP challenges.
Response send_store_request_with_amd(const std::optional<std::string>& state_directory,
                                     const std::array<uint8_t, 6>& hardware_id, const Sender& sender,
                                     const Request& request,
                                     const std::optional<Url>& finish_url_override = std::nullopt);

}  // namespace ipa::store
