#include "sap/store_agent.h"

#include "core/error.h"
#include "sap/store_agent_runtime.h"

namespace ipa::sap {
namespace {
constexpr char kScInfoPath[] = "/Users/Shared/SC Info";  // written with its NUL terminator
}

Bytes create_kbsync(const assets::SapAssetBundle& bundle, BytesView hardware_id, uint64_t dsid) {
    if (dsid == 0) bail("KBSync requires a nonzero account DSID");
    std::unique_ptr<SapRuntimeGuest> guest = SapRuntimeGuest::open_store_agent_runtime(bundle);
    uint32_t context = initialize_global(*guest, hardware_id);
    Bytes output;
    std::exception_ptr output_error;
    try {
        output = generate_kbsync(*guest, context, dsid);
    } catch (...) {
        output_error = std::current_exception();
    }
    std::exception_ptr global_error;
    try {
        close_global(*guest, context);
    } catch (...) {
        global_error = std::current_exception();
    }
    std::exception_ptr guest_error;
    try {
        guest->close();
    } catch (...) {
        guest_error = std::current_exception();
    }
    if (output_error) std::rethrow_exception(output_error);
    if (global_error || guest_error) {
        secure_zero(output);
        std::rethrow_exception(global_error ? global_error : guest_error);
    }
    return output;
}

uint32_t initialize_global(SapRuntimeGuest& guest, BytesView hardware_id) {
    auto hardware = hardware_block(hardware_id);
    return guest.with_scratch([&](GuestMachine& machine, const SapEntrypoints&) {
        uint64_t hardware_address = machine.scratch(hardware, hardware.size());
        BytesView path(reinterpret_cast<const uint8_t*>(kScInfoPath), sizeof(kScInfoPath));
        uint64_t path_address = machine.scratch(path, path.size());
        uint64_t context_field = machine.scratch({}, 4);
        uint64_t status = machine.invoke(kStoreAgentGlobalInit, {0, hardware_address, path_address, context_field});
        if (int32_t(status) != 0) bailf("StoreAgent global initialization returned {}", int32_t(status));
        uint32_t context = read_u32(machine, context_field);
        if (context == 0) bail("StoreAgent global initialization returned a null context");
        return context;
    });
}

Bytes generate_kbsync(SapRuntimeGuest& guest, uint32_t global_context, uint64_t dsid) {
    if (global_context == 0 || dsid == 0) bail("KBSync requires a nonzero context and account DSID");
    return guest.with_scratch([&](GuestMachine& machine, const SapEntrypoints& entries) {
        uint64_t pointer_field = machine.scratch({}, 8);
        uint64_t length_field = machine.scratch({}, 8);
        uint64_t status = machine.invoke(kStoreAgentKbsyncEntry,
                                         {uint64_t(global_context), dsid, 0, 1, pointer_field, length_field});
        if (int32_t(status) != 0) {
            try {
                uint64_t pointer = read_u64(machine, pointer_field);
                if (pointer != 0) machine.invoke(entries.dispose, {pointer});
            } catch (...) {
            }
            bailf("StoreAgent KBSync returned {}", int32_t(status));
        }
        Bytes output = consume_output(machine, entries.dispose, pointer_field, length_field);
        if (output.empty()) bail("StoreAgent KBSync returned an empty buffer");
        return output;
    });
}

void close_global(SapRuntimeGuest& guest, uint32_t global_context) {
    if (global_context == 0) return;
    guest.with_scratch([&](GuestMachine& machine, const SapEntrypoints&) {
        uint64_t status = machine.invoke(kStoreAgentGlobalClose, {uint64_t(global_context)});
        if (int32_t(status) != 0) bailf("StoreAgent global close returned {}", int32_t(status));
    });
}

}  // namespace ipa::sap
