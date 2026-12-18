// Repack downloaded IPAs with account metadata, artwork, and Store SINF data
// (ipa_patch.rs).
#pragma once

#include <string>
#include <vector>

#include "core/plist.h"

namespace ipa::store {

// Write a patched IPA atomically (rename, never hard links). The source stays
// available for a retry. Throws ErrorKind::LicenseRequired when the IPA manifest
// requires SINFs the Store did not provide.
void patch_ipa(const std::string& source, const std::string& destination, const Plist& metadata,
               const std::string& apple_id, BytesView artwork, const std::vector<Plist>& sinfs);

}  // namespace ipa::store
