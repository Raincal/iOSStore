// adi::open_default_machine (ipatool-rs adi/mod.rs). Kept in its own object so
// code that only needs AdiMachine does not pull in the asset downloader.
#include "adi/adi_machine.h"

#include "adi/machine.h"
#include "assets/adi_assets.h"
#include "core/error.h"

namespace ipa::adi {

std::unique_ptr<AmdProvider> open_default_machine(const std::string& state_dir) {
    auto bundle = with_context("load pinned Apple ADI libraries",
                               [] { return assets::AdiAssetBundle::load_or_download(); });
    return AdiMachine::open_pooled(adi_state_directory(state_dir), std::move(bundle));
}

}  // namespace ipa::adi
