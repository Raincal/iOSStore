// Host (macOS/Linux) platform glue for development builds and tests.
#pragma once

#include <memory>

#include "core/http.h"

namespace ipa::host {

// libcurl-backed ipa::http::Client (no cookies, honours Request options and
// operation cancellation).
std::shared_ptr<http::Client> make_curl_client();

// Installs make_curl_client() as the process client if none is installed.
void ensure_curl_client();

}  // namespace ipa::host
