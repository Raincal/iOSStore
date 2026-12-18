#include "engine/failure.h"

#include <cerrno>
#include "core/fmt.h"

#include "core/operation.h"
#include "core/strings.h"

namespace ipa::engine {
namespace {

std::optional<std::string> sanitize_store_message(const std::string& message) {
    std::string trimmed(str::trim(message));
    if (trimmed.empty() || trimmed.size() > 180) return std::nullopt;
    std::string lower = str::lower(trimmed);
    if (str::contains(lower, "://") || str::contains(lower, "token") || str::contains(lower, "password") ||
        str::contains(lower, "dsid") || str::contains(lower, "http") || str::contains(trimmed, "\n") ||
        str::contains(trimmed, "\r"))
        return std::nullopt;
    return trimmed;
}

std::optional<Failure> classify_store_error(const std::string& failure_type, const std::string& customer_message) {
    std::string lower = str::lower(str::trim(customer_message));
    if (str::contains(lower, "not available") || str::contains(lower, "no longer available")) {
        return Failure{"NotFound", "Application not available",
                       "Apple reported that this application is not available for your account or storefront "
                       "region. It may not be listed in your Apple ID's country, or it may have been removed "
                       "from the App Store.",
                       "Review account region"};
    }
    if (str::contains(lower, "price has changed") || str::contains(lower, "no longer free") ||
        str::contains(lower, "payment information") || str::contains(lower, "billing") ||
        str::contains(lower, "credit card") || str::contains(lower, "insufficient")) {
        return Failure{"PaidAppRequired", "Purchase or billing action required",
                       "This application requires payment or billing verification in the official App Store "
                       "before it can be downloaded.",
                       "Open App Store"};
    }
    if (str::contains(lower, "temporarily unavailable") || failure_type == "2059") {
        return Failure{"Unavailable", "Temporarily unavailable",
                       "The App Store reported that this application is temporarily unavailable. Wait a moment "
                       "and retry.",
                       "Retry"};
    }
    if (str::contains(lower, "disabled") || str::contains(lower, "locked")) {
        return Failure{"AuthenticationRejected", "Apple account restricted",
                       "Apple reported that this Apple account is disabled or locked. Resolve the account "
                       "status with Apple before retrying.",
                       "Review account"};
    }
    if (str::contains(lower, "terms and conditions") || str::contains(lower, "never been used") ||
        str::contains(lower, "not yet been used") || str::contains(lower, "review your account")) {
        return Failure{"AuthenticationRejected", "App Store account setup required",
                       "Sign in to the official App Store with this Apple ID to accept the latest terms or "
                       "complete account setup, then retry.",
                       "Review account"};
    }
    if (auto safe = sanitize_store_message(customer_message)) {
        return Failure{"Unavailable", "App Store rejected the request", "App Store reported: " + *safe,
                       "Review and retry"};
    }
    return std::nullopt;
}

const char* authorization_title(const Error& error) {
    if (error.is(ErrorKind::AuthorizationMissing))
        return "No saved FairPlay authorization. Export it on the Mac signed in to the App Store.";
    if (error.is(ErrorKind::AuthorizationNoMatch))
        return "No saved FairPlay authorization matches an IPA license.";
    if (error.is(ErrorKind::AuthorizationAmbiguous))
        return "Multiple authorization records authenticate the same IPA license with different keys.";
    if (error.is(ErrorKind::AuthorizationExists))
        return "FairPlay authorization already exists. Move the existing file before exporting or importing "
               "again.";
    if (error.is(ErrorKind::AuthorizationUnsupported))
        return "FairPlay authorization files require Unix private-file permissions.";
    if (error.is(ErrorKind::AuthorizationInvalid))
        return "FairPlay authorization could not be read or authenticated.";
    return nullptr;
}

}  // namespace

Failure classify(const Error& error) {
    if (op::is_cancellation(error)) {
        return {"Cancelled", "Cancelled", "The operation stopped at a safe boundary.", "Retry"};
    }
    if (const char* title = authorization_title(error)) {
        std::string kind, message;
        if (error.is(ErrorKind::AuthorizationMissing) || error.is(ErrorKind::AuthorizationNoMatch)) {
            kind = "ModelRequired";
            message =
                "Export authorization on the Mac signed in to the App Store account that obtained this IPA, or "
                "import matching authorization.";
        } else if (error.is(ErrorKind::AuthorizationExists)) {
            kind = "OutputExists";
            message = "Move the previous authorization file out of the FairPlay folder before preparing another.";
        } else if (error.is(ErrorKind::AuthorizationUnsupported)) {
            kind = "Unavailable";
            message = "Use macOS or Linux to decrypt with exported authorization.";
        } else {
            kind = "Unavailable";
            message = "Check the private file permissions or export the authorization again on the original Mac.";
        }
        return {kind, title, message, "Review FairPlay authorization"};
    }
    if (error.is(ErrorKind::AccountRegionUnavailable)) {
        std::string country = error.field("country");
        return {"NotFound", ipa::fmt("Application unavailable in {}", country),
                ipa::fmt("The application was not found for the selected platform in your account's {} region. "
                            "Search can show applications from other regions; changing the browsing region does "
                            "not change your Apple account's region. No package download started.",
                            country),
                "Review platform and account region"};
    }
    if (error.is(ErrorKind::PaidAppUnsupported)) {
        return {"PaidAppRequired", "Paid app requires purchase",
                "Automatic purchasing of paid apps is not supported. Buy this app in the official App Store using "
                "the same Apple account first, then retry.",
                "Buy in App Store"};
    }
    if (error.is(ErrorKind::SubscriptionRequired)) {
        return {"SubscriptionRequired", "Subscription required",
                "This app requires an active App Store subscription (such as Apple Arcade). Subscribe in the "
                "official App Store first, then retry.",
                "Manage subscriptions"};
    }
    if (error.is(ErrorKind::StoreDownloadError) || error.is(ErrorKind::StorePurchaseError)) {
        if (auto classified = classify_store_error(error.field("failure_type"), error.field("customer_message")))
            return *classified;
    }
    bool verification_rejected = error.chain_starts_with("Apple did not complete verification;");
    bool authentication_rejected =
        error.chain_starts_with("Apple authentication failed:") || error.chain_equals("account is disabled");
    bool authentication_transport_failed = error.chain_starts_with("authentication request failed after ");
    bool adi_provisioning_failed = error.is(ErrorKind::DeviceProvisioningRequired) ||
                                   error.chain_starts_with("ADI ") ||
                                   error.chain_starts_with("initialize Store ADI device proof") ||
                                   error.chain_starts_with("Store ADI provisioning endpoint returned");
    bool missing_account =
        error.is(ErrorKind::AccountNotFound) || error.chain_equals("account not found in keychain");

    if (error.is(ErrorKind::AuthCodeRequired) || verification_rejected) {
        return {"VerificationRequired", "Verification code required",
                "Enter a fresh code from your trusted Apple device.", "Enter code"};
    }
    if (error.is(ErrorKind::CredentialUnlockRequired)) {
        return {"UnlockRequired", "Unlock credential storage", "Enter the passphrase for the encrypted file store.",
                "Unlock"};
    }
    if (error.is(ErrorKind::AccountChanged)) {
        return {"AuthenticationRequired", "Account or storefront changed",
                "Load the active account and review this operation before retrying. The previous account's task "
                "was not resumed automatically.",
                "Open account"};
    }
    if (error.is(ErrorKind::PasswordTokenExpired) || missing_account) {
        return {"AuthenticationRequired", "Session expired", "Sign in again to continue this operation.", "Sign in"};
    }
    if (authentication_rejected) {
        return {"AuthenticationRejected", "Apple did not accept the sign-in",
                "Check your Apple ID and password, account status, and any verification requirements. No account "
                "response or credentials are included in task history.",
                "Review credentials"};
    }
    if (adi_provisioning_failed) {
        return {"Unavailable", "Device verification setup failed",
                "Could not complete Apple Store ADI device verification. Check your network connection and retry.",
                "Retry"};
    }
    if (authentication_transport_failed || error.is(ErrorKind::Network)) {
        return {"NetworkUnavailable", "Network request did not complete",
                "Check your network connection and retry. Apple may also be temporarily unavailable. Received "
                "download bytes are retained where the package workflow supports safe resumption.",
                "Retry"};
    }
    if (error.is(ErrorKind::LicenseRequired)) {
        return {"LicenseRequired", "License required",
                "This account needs an application license before downloading. You can explicitly request a free "
                "license.",
                "Review license"};
    }
    if (error.is(ErrorKind::AppNotFound)) {
        return {"NotFound", "Application unavailable",
                "The application was not found for the selected platform and storefront.", "Review filters"};
    }
    if (error.is(ErrorKind::Io) && error.os_error() == EEXIST) {
        return {"OutputExists", "Output already exists",
                "The existing file was preserved. Review this task and choose a new output path before retrying.",
                "Choose another path"};
    }
    if (error.is(ErrorKind::Io) && (error.os_error() == EACCES || error.os_error() == EPERM)) {
        return {"PermissionDenied", "Access denied",
                "The application could not access a required file or folder. Choose an accessible path and review "
                "the material requirements.",
                "Review paths"};
    }
    if (error.is(ErrorKind::Io) && error.os_error() == ENOSPC) {
        return {"Unavailable", "Not enough disk space",
                "Free up storage space on this device before retrying the download.", "Free storage"};
    }
    return {"Unavailable", "Operation could not complete",
            "Review the selected inputs, account access, network connection, and available disk space before "
            "retrying. Private protocol responses are not included in task history.",
            "Review and retry"};
}

Json error_envelope(const Error& error) {
    Failure failure = classify(error);
    std::string kind;
    if (error.is(ErrorKind::AuthCodeRequired)) {
        kind = "VerificationRequired";
    } else if (error.is(ErrorKind::AccountRegionUnavailable)) {
        kind = "RegionUnavailable";
    } else if (error.is(ErrorKind::PaidAppUnsupported)) {
        kind = "PaidAppRequired";
    } else if (error.is(ErrorKind::SubscriptionRequired)) {
        kind = "SubscriptionRequired";
    } else if (error.is(ErrorKind::Io) && error.os_error() == ENOSPC) {
        kind = "StorageFull";
    } else {
        kind = failure.kind;
    }
    return Json::object({{"ok", false},
                         {"error", Json::object({{"kind", kind},
                                                 {"title", failure.title},
                                                 {"message", failure.message},
                                                 {"action", failure.action},
                                                 {"detail", error.full()}})}});
}

Json ok_envelope(Json value) { return Json::object({{"ok", true}, {"value", std::move(value)}}); }

}  // namespace ipa::engine
