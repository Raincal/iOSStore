// Store ADI device proof provider backed by Apple's x86-64 Android CoreADI in
// Unicorn (port of adi/machine.rs, adi/shims.rs, adi/elf.rs).
//
// State lives in <state_dir>/adi (device_id, vfs/adi.pb).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "core/bytes.h"

namespace ipa::adi {

struct AmdHeaders {
    std::string amd;    // X-Apple-AMD (base64)
    std::string amd_m;  // X-Apple-AMD-M (base64)
    bool operator==(const AmdHeaders& other) const { return amd == other.amd && amd_m == other.amd_m; }
};

// adi::AmdProvider trait.
class AmdProvider {
public:
    virtual ~AmdProvider() = default;
    // nullopt when Store ADI (dsid -1) is not provisioned yet.
    virtual std::optional<AmdHeaders> headers() = 0;
    // (cpim, session)
    virtual std::pair<Bytes, uint32_t> start_provisioning(BytesView spim) = 0;
    virtual void end_provisioning(uint32_t session, BytesView ptm, BytesView tk) = 0;
    virtual void destroy_provisioning(uint32_t session) = 0;
    // Returns (mid, srm), as the Rust AdiMachine does.
    virtual std::pair<Bytes, Bytes> synchronize(BytesView sim) = 0;
    virtual void erase_provisioning() = 0;
};

// <state_dir>/adi
std::string adi_state_directory(const std::string& state_dir);

// Loads/downloads the pinned ADI assets and opens the machine over
// adi_state_directory(state_dir) (adi::open_default_machine).
std::unique_ptr<AmdProvider> open_default_machine(const std::string& state_dir);

}  // namespace ipa::adi
