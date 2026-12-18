// Non-secret error summaries for the app (port of application/failure.rs).
#pragma once

#include <string>

#include "core/error.h"
#include "core/json.h"

namespace ipa::engine {

struct Failure {
    std::string kind;  // FailureKind Debug name, e.g. "LicenseRequired"
    std::string title;
    std::string message;
    std::string action;
};

Failure classify(const Error& error);

// {"ok":false,"error":{"kind","title","message","action","detail"}} with the
// engine-specific kinds (VerificationRequired, RegionUnavailable, PaidAppRequired,
// SubscriptionRequired, StorageFull) layered on top like the former Rust ipacore bridge did.
Json error_envelope(const Error& error);
Json ok_envelope(Json value);

}  // namespace ipa::engine
