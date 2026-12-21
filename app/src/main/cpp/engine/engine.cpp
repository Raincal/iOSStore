#include "engine/engine.h"

#include <fcntl.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include "core/fmt.h"
#include <map>
#include <mutex>
#include <thread>

#include "adi/adi_machine.h"
#include "assets/adi_assets.h"
#include "assets/sap_assets.h"
#include "core/config.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/http.h"
#include "core/log.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/timeutil.h"
#include "emu/unicorn_engine.h"
#include "engine/failure.h"
#include "fairplay/fairplay_api.h"
#include "fairplay/fairplay_credential.h"
#include "sap/sap_signer.h"
#include "store/store_api.h"

namespace ipa::engine {
namespace {

std::mutex g_operations_mutex;
std::map<int64_t, std::shared_ptr<op::Operation>> g_operations;

std::string text(const Json& args, std::string_view key) {
    const Json* value = args.get(key);
    if (value && value->is_string()) return *value->as_string();
    return "";
}

int64_t number(const Json& args, std::string_view key) {
    const Json* value = args.get(key);
    if (!value) return 0;
    if (auto integer = value->as_i64()) return *integer;
    if (auto real = value->as_f64()) return int64_t(*real);
    if (value->is_string()) return str::parse_i64(*value->as_string()).value_or(0);
    return 0;
}

bool flag(const Json& args, std::string_view key, bool fallback) {
    const Json* value = args.get(key);
    if (value && value->is_bool()) return *value->as_bool();
    return fallback;
}

void step(const Emit& emit, const char* id, const char* state, const std::string& detail) {
    if (emit) emit(Json::object({{"type", "step"}, {"id", id}, {"state", state}, {"detail", detail}}));
}

// Run `work` inside a cancellable operation whose progress is forwarded
// (throttled to one event per 120 ms unless the stage changes or completes).
Json run_operation(int64_t id, const Emit& emit, const std::function<Json()>& work) {
    struct Throttle {
        std::mutex mutex;
        int64_t last = 0;
        std::string stage;
    };
    auto throttle = std::make_shared<Throttle>();
    auto operation = std::make_shared<op::Operation>([throttle, emit](const op::Progress& progress) {
        if (!emit) return;
        std::string stage = op::stage_name(progress.stage);
        bool finished = progress.total && progress.completed >= *progress.total;
        int64_t now = timeutil::monotonic_millis();
        {
            std::lock_guard<std::mutex> lock(throttle->mutex);
            bool changed = throttle->stage != stage;
            if (!changed && !finished && now - throttle->last < 120) return;
            throttle->last = now;
            throttle->stage = stage;
        }
        Json event = Json::object({{"type", "progress"},
                                   {"stage", stage},
                                   {"label", op::stage_label(progress.stage)},
                                   {"completed", progress.completed},
                                   {"total", progress.total ? Json(*progress.total) : Json()}});
        emit(event);
    });
    {
        std::lock_guard<std::mutex> lock(g_operations_mutex);
        g_operations[id] = operation;
    }
    struct Unregister {
        int64_t id;
        ~Unregister() {
            std::lock_guard<std::mutex> lock(g_operations_mutex);
            g_operations.erase(id);
        }
    } unregister{id};
    return operation->run(work);
}

std::string hex(BytesView bytes) { return hex_upper(bytes); }

uint64_t asset_bytes(const auto& specs) {
    uint64_t total = 0;
    for (const auto& spec : specs) total += spec.size;
    return total;
}

Json account_or_null() {
    auto account = store::load_account();
    return account ? store::account_json(*account) : Json();
}

Json dispatch(const std::string& method, const Json& args, int64_t id, const Emit& emit) {
    if (method == "environmentStatus") return environment_status();
    if (method == "prepareEnvironment") {
        bool verify = flag(args, "verifySigner", true);
        return run_operation(id, emit, [&] { return prepare_environment(emit, verify); });
    }
    if (method == "login") {
        return run_operation(id, emit, [&] {
            op::stage(op::Stage::Preparing);
            auto account = store::login(std::string(str::trim(text(args, "email"))), text(args, "password"),
                                        std::string(str::trim(text(args, "code"))));
            return store::account_json(account);
        });
    }
    if (method == "account") return account_or_null();
    if (method == "logout") {
        store::logout();
        return Json::object({{"signedOut", true}});
    }
    if (method == "purchase") {
        return run_operation(id, emit, [&] {
            bool owned = store::purchase(number(args, "appId"), text(args, "bundleId"));
            return Json::object({{"alreadyOwned", owned}});
        });
    }
    if (method == "purchases") {
        int64_t page = std::max<int64_t>(1, number(args, "page"));
        int64_t limit = std::clamp<int64_t>(number(args, "limit"), 1, 1000);
        return run_operation(id, emit, [&] { return store::purchases(size_t(page), size_t(limit)); });
    }
    if (method == "versions") {
        return run_operation(id, emit, [&] { return store::versions(number(args, "appId"), text(args, "bundleId")); });
    }
    if (method == "versionMetadata") {
        return run_operation(id, emit, [&] {
            return store::version_metadata(number(args, "appId"), text(args, "bundleId"), text(args, "versionId"));
        });
    }
    if (method == "download") {
        return run_operation(id, emit, [&] {
            store::DownloadRequest request;
            request.app_id = number(args, "appId");
            request.bundle_id = text(args, "bundleId");
            request.external_version_id = text(args, "externalVersionId");
            request.output_dir = text(args, "outputDir");
            request.purchase = flag(args, "purchase", true);
            if (request.output_dir.empty()) bail("invalid download request: missing field `outputDir`");
            fs::create_dir_all(request.output_dir);
            auto result = store::download(request);
            auto meta = fs::metadata(result.output);
            return Json::object({{"output", result.output},
                                 {"purchased", result.purchased},
                                 {"bytes", meta ? meta->size : uint64_t(0)}});
        });
    }
    if (method == "decrypt") {
        return run_operation(id, emit, [&] {
            std::string input = text(args, "input");
            std::string output = text(args, "output");
            std::string report = text(args, "report");
            std::string state = config().state_dir;
            std::string authorization = fairplay::authorization_saved_path(state);
            auto clear_outputs = [&] {
                for (const std::string& path : {output, report}) {
                    if (!path.empty() && fs::exists(path))
                        with_context(ipa::fmt("replace {}", path), [&] { fs::remove_file(path); });
                }
            };
            clear_outputs();
            std::optional<std::string> report_path =
                report.empty() ? std::nullopt : std::optional<std::string>(report);
            // A Mac authorization first when there is one; the iPhone keys
            // when there is none, or when it does not match this IPA.
            bool mac = fs::exists(authorization);
            bool iphone = false;
            try {
                iphone = fairplay::credentials_saved_available(state);
            } catch (const Error&) {
            }
            fairplay::IpaDecryptResult result;
            if (mac) {
                try {
                    result = fairplay::decrypt_ipa_with_authorization(input, output, authorization, report_path, false);
                } catch (const Error& error) {
                    bool auth_fallback = error.is(ErrorKind::AuthorizationMissing) ||
                                         error.is(ErrorKind::AuthorizationInvalid) ||
                                         error.is(ErrorKind::AuthorizationNoMatch);
                    if (!iphone || !auth_fallback) throw;
                    clear_outputs();
                    result = fairplay::decrypt_ipa_with_credentials(input, output, state, report_path, false);
                }
            } else if (iphone) {
                result = fairplay::decrypt_ipa_with_credentials(input, output, state, report_path, false);
            } else {
                result = fairplay::decrypt_ipa_with_authorization(input, output, authorization, report_path, false);
            }
            auto meta = fs::metadata(output);
            return Json::object({{"output", output},
                                 {"report", report.empty() ? Json() : Json(report)},
                                 {"encryptedImages", uint64_t(result.encrypted_images)},
                                 {"decryptedPages", uint64_t(result.decrypted_pages)},
                                 {"sha256", result.output_sha256},
                                 {"plaintextVerified", result.plaintext_verified},
                                 {"bytes", meta ? meta->size : uint64_t(0)}});
        });
    }
    if (method == "authorizationStatus") {
        std::string state = config().state_dir;
        std::string path = fairplay::authorization_saved_path(state);
        size_t iphone = 0;
        try {
            iphone = fairplay::credentials_saved_load(state).size();
        } catch (const Error&) {
        }
        try {
            bool mac = fairplay::authorization_saved_available(state);
            auto meta = fs::metadata(path);
            return Json::object({{"available", mac || iphone > 0},
                                 {"mac", mac},
                                 {"iphoneKeys", uint64_t(iphone)},
                                 {"bytes", mac && meta ? Json(meta->size) : Json()}});
        } catch (const Error& error) {
            return Json::object({{"available", iphone > 0},
                                 {"mac", false},
                                 {"iphoneKeys", uint64_t(iphone)},
                                 {"error", error.full()}});
        }
    }
    if (method == "importAuthorization") {
        std::string state = config().state_dir;
        std::string source = text(args, "path");
        bool replace = flag(args, "replace", false);
        auto source_meta = fs::metadata(source);
        if (source_meta && source_meta->is_file() && source_meta->size > (16u << 20))
            bail("the selected file is not a FairPlay authorization export");
        Bytes bytes = with_context(ipa::fmt("read {}", source), [&] { return fs::read_file(source); });
        struct ZeroGuard {
            Bytes& data;
            ~ZeroGuard() { secure_zero(data); }
        } zero_guard{bytes};
        if (bytes.empty() || bytes.size() > (16u << 20))
            bail("the selected file is not a FairPlay authorization export");
        // A 16-byte file is an iPhone key (ipadecrypt's credentials/<id>.bin).
        if (bytes.size() == fairplay::kCredentialBytes) {
            fairplay::credential_import_saved(state, bytes);
            secure_zero(bytes);
            return Json::object({{"imported", true}, {"kind", "iphone"}, {"bytes", uint64_t(fairplay::kCredentialBytes)}});
        }
        // The engine requires a private (0600) source: stage the bytes privately.
        std::string staging = fs::join(state, "staging");
        fs::create_dir_all(staging, 0700);
        fs::set_permissions(staging, 0700);
        std::string staged = fs::join(staging, "import.fpauth");
        fs::remove_file(staged);
        struct StagedGuard {
            std::string path;
            ~StagedGuard() {
                try {
                    fs::remove_file(path);
                } catch (...) {
                }
            }
        } staged_guard{staged};
        {
            fs::File file = fs::File::open(staged, O_WRONLY | O_CREAT | O_EXCL, 0600);
            file.write_all(bytes.data(), bytes.size());
            file.sync();
        }
        secure_zero(bytes);
        std::string path = fairplay::authorization_import_saved(state, staged, replace);
        auto meta = fs::metadata(path);
        return Json::object({{"imported", true}, {"bytes", meta ? meta->size : uint64_t(0)}});
    }
    if (method == "removeAuthorization") {
        bool removed = fs::remove_file(fairplay::authorization_saved_path(config().state_dir));
        size_t keys = fairplay::credentials_remove_saved(config().state_dir);
        return Json::object({{"removed", removed || keys > 0}, {"iphoneKeys", uint64_t(keys)}});
    }
    if (method == "inspectIpa") return inspect_ipa(text(args, "path"));
    bail(ipa::fmt("unknown engine method {}", method));
}

}  // namespace

std::string init(const std::string& config_json) {
    try {
        Json parsed = with_context("invalid config", [&] { return Json::parse(config_json); });
        EngineConfig config;
        config.state_dir = text(parsed, "stateDir");
        config.cache_dir = text(parsed, "cacheDir");
        config.hardware_mac = text(parsed, "hardwareMac");
        config.passphrase = text(parsed, "passphrase");
        for (const std::string& directory : {config.state_dir, config.cache_dir}) {
            if (!fs::is_absolute(directory)) bail("engine directories must be absolute paths");
            with_context(ipa::fmt("create {}", directory), [&] { fs::create_dir_all(directory, 0700); });
            fs::set_permissions(directory, 0700);
        }
        if (config.passphrase.size() < 16) bail("credential passphrase is too short");
        fs::create_dir_all(config.temp_dir(), 0700);
        std::string state = config.state_dir, cache = config.cache_dir, mac = config.hardware_mac;
        set_config(std::move(config));
        std::string id;
        for (char c : mac)
            if (c != ':') id += char(std::toupper(static_cast<unsigned char>(c)));
        return ok_envelope(Json::object({{"stateDir", state}, {"cacheDir", cache}, {"hardwareId", id}})).dump();
    } catch (...) {
        return error_envelope(current_error()).dump();
    }
}

std::string call(const std::string& method, const std::string& args_json, int64_t operation, Emit emit) {
    int64_t started = timeutil::monotonic_millis();
    try {
        Json args = str::trim(args_json).empty()
                        ? Json::object()
                        : with_context("invalid arguments", [&] { return Json::parse(args_json); });
        std::string result = ok_envelope(dispatch(method, args, operation, emit)).dump();
        log::info("method={} ok in {} ms", method, timeutil::monotonic_millis() - started);
        return result;
    } catch (...) {
        Error error = current_error();
        int64_t elapsed = timeutil::monotonic_millis() - started;
        if (error.is(ErrorKind::Cancelled) || error.is(ErrorKind::AuthCodeRequired))
            log::info("method={} stopped ({}) after {} ms", method, error.full().substr(0, 80), elapsed);
        else
            log::warn("method={} failed after {} ms: {}", method, elapsed, error.full().substr(0, 400));
        return error_envelope(error).dump();
    }
}

bool cancel(int64_t operation) {
    std::shared_ptr<op::Operation> target;
    {
        std::lock_guard<std::mutex> lock(g_operations_mutex);
        auto it = g_operations.find(operation);
        if (it == g_operations.end()) return false;
        target = it->second;
    }
    target->cancel();
    return true;
}

Json environment_status() {
    EngineConfig cfg = config();
    auto [major, minor] = emu::api_version();
    Json hardware;
    try {
        hardware = Json::object({{"ok", true}, {"id", hex(hardware_mac_address())}});
    } catch (const Error& error) {
        hardware = Json::object({{"ok", false}, {"error", error.full()}});
    }
    Json authorization;
    bool iphone_ok = false;
    try {
        iphone_ok = fairplay::credentials_saved_available(cfg.state_dir);
    } catch (const Error&) {
    }
    try {
        bool mac_ok = fairplay::authorization_saved_available(cfg.state_dir);
        authorization = Json::object({{"ok", mac_ok || iphone_ok}});
    } catch (const Error& error) {
        authorization = Json::object({{"ok", iphone_ok}, {"error", error.full()}});
    }
    bool sap_present = assets::sap_cached_present();
    bool adi_present = assets::adi_cached_present();
    uint64_t sap_bytes = asset_bytes(assets::kSapAssetSpecs);
    uint64_t adi_bytes = asset_bytes(assets::kAdiAssetSpecs);
    return Json::object({
        {"unicorn", Json::object({{"ok", true}, {"version", ipa::fmt("{}.{}", major, minor)}})},
        {"hardware", hardware},
        {"assets", Json::object({{"ok", sap_present && adi_present},
                                 {"directory", assets::sap_cache_directory()},
                                 {"bytes", sap_bytes + adi_bytes}})},
        {"adiAssets", Json::object({{"ok", adi_present},
                                    {"directory", assets::adi_cache_directory()},
                                    {"bytes", adi_bytes}})},
        {"authorization", authorization},
    });
}

Json prepare_environment(const Emit& emit, bool verify_signer) {
    EngineConfig cfg = config();

    step(emit, "runtime", "running", "Loading Unicorn ARM64 engine");
    std::pair<unsigned, unsigned> version;
    try {
        version = emu::api_version();
        // Prove both guest architectures can be instantiated.
        emu::Engine::arm64()->close();
        emu::Engine::x86_64()->close();
    } catch (const Error& error) {
        step(emit, "runtime", "failed", error.full());
        throw;
    }
    step(emit, "runtime", "done", ipa::fmt("Unicorn {}.{} loaded", version.first, version.second));

    step(emit, "identity", "running", "Reading device identity");
    std::array<uint8_t, 6> mac{};
    try {
        mac = hardware_mac_address();
    } catch (const Error& error) {
        step(emit, "identity", "failed", error.full());
        throw;
    }
    step(emit, "identity", "done", ipa::fmt("GUID {}", hex(mac)));

    op::check();
    bool sap_cached = assets::sap_cached_present();
    bool adi_cached = assets::adi_cached_present();
    bool cached = sap_cached && adi_cached;
    step(emit, "assets", "running",
         cached       ? "Verifying cached Apple frameworks and ADI assets"
         : sap_cached ? "Downloading Apple ADI verification libraries"
                      : "Downloading Apple frameworks from Apple's macOS restore image");

    // Forward transfer progress while the bundles download.
    struct TransferWatcher {
        std::mutex mutex;
        std::condition_variable wake;
        bool stop = false;
        std::thread thread;
        ~TransferWatcher() { shutdown(); }
        void shutdown() {
            if (!thread.joinable()) return;
            {
                std::lock_guard<std::mutex> lock(mutex);
                stop = true;
            }
            wake.notify_all();
            thread.join();
        }
    } watcher;
    if (!cached && emit) {
        uint64_t restore_start = assets::restore_fetched_bytes();
        uint64_t http_start = http::bytes_received();
        watcher.thread = std::thread([&, restore_start, http_start] {
            std::unique_lock<std::mutex> lock(watcher.mutex);
            while (!watcher.stop) {
                uint64_t fetched = assets::restore_fetched_bytes() - restore_start;
                uint64_t total = http::bytes_received() - http_start;
                lock.unlock();
                emit(Json::object({{"type", "transfer"}, {"id", "assets"}, {"bytes", std::max(fetched, total)}}));
                lock.lock();
                watcher.wake.wait_for(lock, std::chrono::milliseconds(400), [&] { return watcher.stop; });
            }
        });
    }
    uint64_t total = 0;
    try {
        auto bundle = assets::SapAssetBundle::load_or_download();
        auto adi_bundle = assets::AdiAssetBundle::load_or_download();
        total = bundle->apple_media_services.size() + bundle->commerce.size() + bundle->core_fp.size() +
                bundle->core_fp_icxs.size() + adi_bundle->core_adi.size() + adi_bundle->store_services_core.size();
    } catch (const Error& error) {
        watcher.shutdown();
        step(emit, "assets", "failed", error.full());
        throw;
    }
    watcher.shutdown();
    step(emit, "assets", "done", ipa::fmt("6 frameworks verified ({:.1f} MB)", double(total) / 1048576.0));

    Json signer_detail;
    if (verify_signer) {
        op::check();
        step(emit, "signer", "running", "Establishing Apple SAP & ADI signing session");
        try {
            SapConfig sap_config = with_context("load Store SAP configuration", [] { return store::fetch_sap_config(); });
            auto started = timeutil::monotonic_millis();
            auto signer = with_context("initialize SAP action signer",
                                       [&] { return sap::Signer::open(sap_config, mac); });
            Bytes signature = signer->sign(to_bytes("ipadownload-environment-check"));
            signer->close();
            auto machine = with_context("initialize Store ADI runtime",
                                        [&] { return adi::open_default_machine(cfg.state_dir); });
            bool provisioned = machine->headers().has_value();
            int64_t millis = timeutil::monotonic_millis() - started;
            signer_detail = Json::object({{"version", sap_config.version},
                                          {"signatureBytes", uint64_t(signature.size())},
                                          {"authEndpoint", sap_config.auth_endpoint.str()},
                                          {"adiProvisioned", provisioned},
                                          {"millis", millis}});
            step(emit, "signer", "done", ipa::fmt("SAP v{} session ready ({} ms)", sap_config.version, millis));
        } catch (const Error& error) {
            step(emit, "signer", "failed", error.full());
            throw;
        }
    }
    return Json::object({{"unicorn", ipa::fmt("{}.{}", version.first, version.second)},
                         {"hardwareId", hex(mac)},
                         {"assetBytes", total},
                         {"signer", signer_detail}});
}

}  // namespace ipa::engine
