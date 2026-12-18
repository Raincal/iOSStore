// Raw IPA ZIP member copying with header rebuilding (ipa_zip_repack.rs) and
// downloaded IPA platform validation (download_package.rs validate_ipa_platform).
#pragma once

#include <string>

#include "core/fs.h"
#include "store/platform.h"

namespace ipa::store {

// Build a fresh ZIP at the output file's current position from source members
// and a ZIP of replacement members. A replacement with the same raw member name
// supersedes every source copy.
void repack_ipa(const std::string& source, const std::string& replacements, fs::File& output);

void validate_ipa_platform(const std::string& path, Platform platform);

}  // namespace ipa::store
