// Engine entry points behind the JNI bridge (replacement for the former Rust ipacore
// engine.rs + jni_api.rs). Every call returns a JSON envelope string:
// {"ok":true,"value":...} or {"ok":false,"error":{kind,title,message,action,detail}}.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/json.h"

namespace ipa::engine {

// Receives JSON progress events: {"type":"progress"|"step"|"transfer", ...}.
using Emit = std::function<void(const Json& event)>;

// Configure directories, hardware identity and the credential passphrase.
// config JSON: {"stateDir","cacheDir","hardwareMac","passphrase"}.
std::string init(const std::string& config_json);

// Dispatch `method` with JSON `args`; `operation` identifies the call for cancel().
std::string call(const std::string& method, const std::string& args_json, int64_t operation, Emit emit);

// Cancel a running call; false when no such operation is running.
bool cancel(int64_t operation);

// Individual operations (also used by the host probe). Throw ipa::Error.
Json environment_status();
Json prepare_environment(const Emit& emit, bool verify_signer);
Json inspect_ipa(const std::string& path);

}  // namespace ipa::engine
