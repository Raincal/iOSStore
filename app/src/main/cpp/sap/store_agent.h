// StoreAgent (commerce) guest: download KBSync generation (port of store_agent.rs
// create_kbsync and the store-agent runtime it needs).
#pragma once

#include <cstdint>

#include "assets/sap_assets.h"
#include "core/bytes.h"

namespace ipa::sap {

// KBSync blob for account `dsid` (nonzero). Runs the pinned StoreAgent guest.
Bytes create_kbsync(const assets::SapAssetBundle& bundle, BytesView hardware_id, uint64_t dsid);

}  // namespace ipa::sap
