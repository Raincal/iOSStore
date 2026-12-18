// The generic Signer<G: SapGuest> lifecycle from ipatool-rs sap_signer.rs,
// usable with fake guests and protocols in tests. sap::Signer wraps it with
// the real SapRuntimeGuest and HTTP protocol.
#pragma once

#include <cstdint>
#include <memory>

#include "core/bytes.h"
#include "core/sap_config.h"
#include "sap/sap_machine.h"
#include "sap/sap_protocol.h"

namespace ipa::sap::detail {

class SignerSession {
public:
    // Signer::new: initialize the guest and complete the two-step setup.
    // On failure the guest is torn down and closed before rethrowing.
    static std::unique_ptr<SignerSession> create(std::unique_ptr<SapGuest> guest, const SapProtocol& protocol,
                                                 const SapConfig& config, BytesView hardware_id);
    ~SignerSession();  // close() ignoring errors

    Bytes sign(BytesView message);
    void close();

private:
    SignerSession() = default;
    std::unique_ptr<SapGuest> guest_;
    uint64_t context_ = 0;
    SecretBytes hardware_id_;
};

// auth.rs validate_auth_endpoint and adi::validate_finish_url.
void validate_auth_endpoint(const Url& url);
void validate_finish_url(const Url& url);

}  // namespace ipa::sap::detail
