// Apple SAP action signer over the CoreFP guest running in Unicorn
// (port of sap_signer.rs + sap_machine/sap_shims/sap_images/sap_prelinked/
// machimage/machfixups/arm64_compat/sap_protocol).
#pragma once

#include <cstdint>
#include <memory>

#include "core/bytes.h"
#include "core/sap_config.h"

namespace ipa::sap {

class SapRuntimeGuest;  // sap_machine

class Signer {
public:
    // validate config, load SapAssetBundle (assets::SapAssetBundle::load_or_download),
    // start the guest, fetch the setup certificate and complete the two-step
    // setup exchange with Apple (config.certificate_url / config.setup_url).
    static std::unique_ptr<Signer> open(const SapConfig& config, BytesView hardware_id);
    ~Signer();  // close() ignoring errors

    // X-Apple-ActionSignature bytes for `message` (non-empty).
    Bytes sign(BytesView message);
    // Teardown + close the guest. Idempotent.
    void close();

private:
    Signer() = default;
    struct State;
    std::unique_ptr<State> state_;
};

// auth.rs validate_sap_config (HTTPS Apple hosts, supported version).
void validate_sap_config(const SapConfig& config);

}  // namespace ipa::sap
