// Read selected IPA metadata through validated HTTP byte-range requests
// (ipa_metadata.rs) and Go-compatible value formatting.
#pragma once

#include <optional>
#include <string>

#include "core/json.h"
#include "core/plist.h"
#include "core/timeutil.h"
#include "core/zip.h"
#include "store/transport.h"

namespace ipa::store {

struct VersionMetadata {
    std::string display_version;
    std::string release_date;
};
Json version_metadata_json(const VersionMetadata& metadata);

VersionMetadata read_version_metadata_with_sender(const std::string& url, Sender sender);
VersionMetadata read_version_metadata_from_ipa(const std::string& url);

// Validates a 206 reply for bytes=start-end; returns the total size.
uint64_t validate_range(const Response& response, uint64_t start, uint64_t end, std::optional<uint64_t> expected_size);

// Go fmt %v formatting of plist values.
std::string go_display_value(const Plist& value);
std::string go_float_string(double value);
timeutil::Timestamp parse_release_date(const Plist& value);
timeutil::Timestamp go_dos_time(uint16_t dos_date, uint16_t dos_time);
// Last valid modification time in the central extra fields, else the DOS time.
timeutil::Timestamp zip_modified_time(BytesView central_extra, uint16_t dos_date, uint16_t dos_time);
VersionMetadata parse_info_plist(BytesView bytes, BytesView central_extra, uint16_t dos_date, uint16_t dos_time);
// time crate Rfc3339 formatting (fraction trimmed, "Z").
std::string format_rfc3339_utc(timeutil::Timestamp timestamp);

}  // namespace ipa::store
