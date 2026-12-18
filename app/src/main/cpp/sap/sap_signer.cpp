#include "sap/sap_signer.h"

#include <mutex>

#include "assets/sap_assets.h"
#include "core/error.h"
#include "sap/sap_signer_session.h"

namespace ipa::sap {
namespace {

constexpr const char* kAuthPath = "/WebObjects/MZFinance.woa/wa/authenticate";
constexpr const char* kNativeAuthHost = "auth.itunes.apple.com";
constexpr const char* kNativeAuthPath = "/auth/v1/native";
constexpr const char* kNativeFastAuthPath = "/auth/v1/native/fast";

std::string ascii_lower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    }
    return text;
}

bool ends_with(std::string_view text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
}

}  // namespace

namespace detail {

void validate_auth_endpoint(const Url& url) {
    if (url.scheme() != "https" || url.host().empty() || !url.username().empty() || url.password().has_value() ||
        url.fragment().has_value() || (url.port().has_value() && *url.port() != 443) ||
        url.path().find('%') != std::string::npos) {
        bail("invalid authentication endpoint");
    }
    std::string host = ascii_lower(url.host());
    std::string_view path = url.path();
    while (!path.empty() && path.back() == '/') path.remove_suffix(1);
    bool valid;
    if (host == kNativeAuthHost) {
        valid = path == kNativeAuthPath || path == kNativeFastAuthPath;
    } else if (host == "buy.itunes.apple.com" || ends_with(host, "-buy.itunes.apple.com")) {
        valid = path == kAuthPath;
    } else {
        valid = false;
    }
    if (!valid) bail("unsupported authentication endpoint");
}

void validate_finish_url(const Url& url) {
    if (url.scheme() != "https" || !url.username().empty() || url.password().has_value() ||
        url.fragment().has_value() || (url.port().has_value() && *url.port() != 443)) {
        bail("unsupported ADI provisioning endpoint: invalid HTTPS URL");
    }
    if (ascii_lower(url.host()) != kNativeAuthHost) bailf("unsupported ADI provisioning host {}", url.host());
}

// --- SignerSession (Signer<G>) --------------------------------------------------------

std::unique_ptr<SignerSession> SignerSession::create(std::unique_ptr<SapGuest> guest, const SapProtocol& protocol,
                                                     const SapConfig& config, BytesView hardware_id) {
    std::unique_ptr<SignerSession> signer(new SignerSession());
    signer->guest_ = std::move(guest);
    signer->hardware_id_ = SecretBytes(Bytes(hardware_id.begin(), hardware_id.end()));
    // Any failure below destroys `signer`, which tears down and closes the guest.
    validate_sap_config(config);
    if (hardware_id.empty() || hardware_id.size() > 20) bail("SAP hardware ID must contain between 1 and 20 bytes");
    auto guest_or_closed = [&]() -> SapGuest& {
        if (!signer->guest_) bail("SAP signer is closed");
        return *signer->guest_;
    };
    signer->context_ = with_context("initialize Apple SAP session",
                                    [&] { return guest_or_closed().initialize(signer->hardware_id_); });
    if (signer->context_ == 0) bail("Apple SAP session returned an empty context");
    Bytes certificate = with_context("fetch SAP certificate", [&] { return protocol.certificate(config.certificate_url); });
    const uint64_t context = signer->context_;
    auto [request, state] = with_context("create SAP setup message", [&] {
        return guest_or_closed().exchange(config.version, signer->hardware_id_, context, certificate);
    });
    if (state != 1) bailf("SAP setup entered unexpected state {}", state);
    if (request.empty()) bail("SAP setup message is empty");
    Bytes reply = with_context("exchange SAP setup message", [&] { return protocol.exchange(config.setup_url, request); });
    auto completed = with_context("complete SAP setup", [&] {
        return guest_or_closed().exchange(config.version, signer->hardware_id_, context, reply);
    });
    if (completed.second != 0) bailf("SAP setup completed in unexpected state {}", completed.second);
    return signer;
}

SignerSession::~SignerSession() {
    try {
        close();
    } catch (...) {
    }
}

Bytes SignerSession::sign(BytesView message) {
    const uint64_t context = context_;
    if (context == 0) bail("SAP signer is closed");
    if (!guest_) bail("SAP signer is closed");
    Bytes signature = with_context("sign Apple request", [&] { return guest_->sign(context, message); });
    if (signature.empty()) bail("sign Apple request: signature is empty");
    return signature;
}

void SignerSession::close() {
    secure_zero(hardware_id_.get());
    hardware_id_.get().clear();
    std::unique_ptr<SapGuest> guest = std::move(guest_);
    if (!guest) return;
    std::exception_ptr teardown;
    if (context_ != 0) {
        try {
            with_context("teardown SAP session", [&] { guest->teardown(context_); });
        } catch (...) {
            teardown = std::current_exception();
        }
    }
    context_ = 0;
    std::exception_ptr closed;
    try {
        with_context("close SAP runtime", [&] { guest->close(); });
    } catch (...) {
        closed = std::current_exception();
    }
    if (teardown && closed) throw combine_errors(teardown, closed);
    if (teardown) std::rethrow_exception(teardown);
    if (closed) std::rethrow_exception(closed);
}

}  // namespace detail

// --- auth.rs validate_sap_config ----------------------------------------------------

void validate_sap_config(const SapConfig& config) {
    detail::validate_auth_endpoint(config.auth_endpoint);
    detail::validate_finish_url(config.amd_finish_url);
    const std::pair<const char*, const Url*> endpoints[] = {
        {"SAP setup", &config.setup_url},
        {"SAP setup certificate", &config.certificate_url},
    };
    for (const auto& [name, endpoint] : endpoints) {
        if (endpoint->scheme() != "https" || endpoint->host().empty()) bailf("invalid {} endpoint in bag", name);
    }
    if (config.version != 200) bailf("unsupported SAP version {} in bag", config.version);
}

// --- Signer ---------------------------------------------------------------------------

struct Signer::State {
    std::mutex mutex;  // a Signer may be shared; the guest is single-threaded
    std::unique_ptr<detail::SignerSession> session;
};

std::unique_ptr<Signer> Signer::open(const SapConfig& config, BytesView hardware_id) {
    validate_sap_config(config);
    auto bundle = with_context("load Apple SAP assets", [] { return assets::SapAssetBundle::load_or_download(); });
    std::unique_ptr<SapGuest> guest =
        with_context("start Apple SAP runtime", [&] { return SapRuntimeGuest::open(*bundle); });
    // The guest holds its own copy of the images; the bundle may go now.
    bundle.reset();
    SapProtocol protocol(std::make_shared<HttpSapClient>());
    std::unique_ptr<Signer> signer(new Signer());
    signer->state_ = std::make_unique<State>();
    signer->state_->session = detail::SignerSession::create(std::move(guest), protocol, config, hardware_id);
    return signer;
}

Signer::~Signer() {
    try {
        close();
    } catch (...) {
    }
}

Bytes Signer::sign(BytesView message) {
    if (!state_) bail("SAP signer is closed");
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->session) bail("SAP signer is closed");
    return state_->session->sign(message);
}

void Signer::close() {
    if (!state_) return;
    std::unique_ptr<detail::SignerSession> session;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        session = std::move(state_->session);
    }
    if (session) session->close();
}

}  // namespace ipa::sap
