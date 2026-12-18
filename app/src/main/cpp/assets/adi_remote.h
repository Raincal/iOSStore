// Remote-ZIP extraction of the two ADI libraries from the Apple Music APK
// (port of adi/assets.rs RemoteZip / download_full_archive). Exposed for tests.
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "core/bytes.h"

namespace ipa::assets::detail {

// Reads lib/x86_64/libCoreADI.so and lib/x86_64/libstoreservicescore.so with
// HTTP Range requests (probe, EOCD tail, ZIP64 records, central directory,
// local headers, member data). Inflates Deflate members.
std::map<std::string, Bytes> read_remote_zip_entries(const std::string& url,
                                                     uint64_t max_entry_size);

// Fallback when ranges are unavailable: streams the whole APK (512 MiB cap)
// into a private temporary file and extracts both members.
std::map<std::string, Bytes> download_full_archive(const std::string& url);

}  // namespace ipa::assets::detail
