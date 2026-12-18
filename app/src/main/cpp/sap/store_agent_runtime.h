// StoreAgent (commerce) guest entry points used by KBSync generation
// (port of the global-context parts of ipatool-rs store_agent.rs).
#pragma once

#include <cstdint>

#include "core/bytes.h"
#include "sap/sap_machine.h"
#include "sap/sap_images.h"

namespace ipa::sap {

constexpr uint64_t kStoreAgentGlobalInit = kStoreAgentBase + 0x1312fc;
constexpr uint64_t kStoreAgentKbsyncEntry = kStoreAgentBase + 0x19ae34;
constexpr uint64_t kStoreAgentGlobalClose = kStoreAgentBase + 0x130eb4;

uint32_t initialize_global(SapRuntimeGuest& guest, BytesView hardware_id);
Bytes generate_kbsync(SapRuntimeGuest& guest, uint32_t global_context, uint64_t dsid);
void close_global(SapRuntimeGuest& guest, uint32_t global_context);

}  // namespace ipa::sap
