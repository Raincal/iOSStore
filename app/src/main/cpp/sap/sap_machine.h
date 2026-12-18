// Bounded ARM64 guest calls used by the SAP and StoreAgent runtimes
// (port of ipatool-rs sap_machine.rs).
#pragma once

#include <array>
#include <cstdint>
#include <exception>
#include "core/fmt.h"
#include <memory>
#include <optional>
#include <span>
#include <type_traits>
#include <utility>

#include "assets/sap_assets.h"
#include "core/bytes.h"
#include "core/error.h"
#include "sap/sap_images.h"
#include "sap/sap_shims.h"

namespace ipa::emu {
class Engine;
}

namespace ipa::sap {

// SapGuest trait (sap_signer.rs): the guest operations the Signer drives.
class SapGuest {
public:
    virtual ~SapGuest() = default;
    virtual uint64_t initialize(BytesView hardware_id) = 0;
    virtual std::pair<Bytes, uint32_t> exchange(uint32_t version, BytesView hardware_id, uint64_t context,
                                                BytesView message) = 0;
    virtual Bytes sign(uint64_t context, BytesView message) = 0;
    virtual void teardown(uint64_t context) = 0;
    virtual void close() = 0;
};

class GuestMachine {
public:
    GuestMachine();
    ~GuestMachine();
    GuestMachine(GuestMachine&&) noexcept;
    GuestMachine& operator=(GuestMachine&&) noexcept;

    emu::Engine& engine() { return *engine_; }
    void begin_call() { clear_scratch(); }
    // Reserve 16-byte aligned scratch space of `size` bytes holding `data`
    // (zero-filled when `data` is empty).
    uint64_t scratch(BytesView data, uint64_t size);
    void clear_scratch();
    // Call `function` with AAPCS64 arguments and return X0.
    uint64_t invoke(uint64_t function, std::span<const uint64_t> arguments);
    uint64_t invoke(uint64_t function, std::initializer_list<uint64_t> arguments) {
        return invoke(function, std::span<const uint64_t>(arguments.begin(), arguments.size()));
    }

private:
    std::unique_ptr<emu::Engine> engine_;
    uint64_t scratch_cursor_ = 0;
};

class SapRuntimeGuest final : public SapGuest {
public:
    // The pinned CoreFP + AppleMediaServices guest.
    static std::unique_ptr<SapRuntimeGuest> open(const assets::SapAssetBundle& bundle);
    // The same guest plus the commerce (StoreAgent) image.
    static std::unique_ptr<SapRuntimeGuest> open_store_agent_runtime(const assets::SapAssetBundle& bundle);
    // A guest over a prepared machine without services (tests).
    SapRuntimeGuest(GuestMachine machine, SapEntrypoints entries);
    ~SapRuntimeGuest() override;

    const SapEntrypoints& entries() const { return entries_; }

    // Run `call(machine, entries)` with a cleared scratch area; reports guest
    // service faults recorded during the call.
    template <typename F>
    auto with_scratch(F&& call) -> std::invoke_result_t<F&, GuestMachine&, const SapEntrypoints&>;

    uint64_t initialize(BytesView hardware_id) override;
    std::pair<Bytes, uint32_t> exchange(uint32_t version, BytesView hardware_id, uint64_t context,
                                        BytesView input) override;
    Bytes sign(uint64_t context, BytesView input) override;
    void teardown(uint64_t context) override;
    void close() override;

private:
    SapRuntimeGuest() = default;
    static std::unique_ptr<SapRuntimeGuest> open_images(SapImages images, bool store_agent);

    std::optional<GuestMachine> machine_;
    SapEntrypoints entries_;
    std::optional<SapShims> shims_;
};

// 24-byte hardware block: little-endian length followed by the ID bytes.
std::array<uint8_t, 24> hardware_block(BytesView hardware_id);
uint32_t read_u32(GuestMachine& machine, uint64_t address);
uint64_t read_u64(GuestMachine& machine, uint64_t address);
// Read the guest-allocated output buffer and release it through `dispose`.
Bytes consume_output(GuestMachine& machine, uint64_t dispose, uint64_t pointer_field, uint64_t length_field);

namespace detail {
// anyhow `first.context(second)`: `second`'s outermost message becomes the
// outer layer of `first`.
Error combine_errors(std::exception_ptr first, std::exception_ptr second);
}  // namespace detail

template <typename F>
auto SapRuntimeGuest::with_scratch(F&& call) -> std::invoke_result_t<F&, GuestMachine&, const SapEntrypoints&> {
    using Result = std::invoke_result_t<F&, GuestMachine&, const SapEntrypoints&>;
    if (!machine_) bail("SAP guest machine is closed");
    GuestMachine& machine = *machine_;
    if (shims_) shims_->take_fault();
    machine.begin_call();
    std::exception_ptr failure;
    std::conditional_t<std::is_void_v<Result>, bool, std::optional<Result>> value{};
    try {
        if constexpr (std::is_void_v<Result>) {
            call(machine, entries_);
        } else {
            value.emplace(call(machine, entries_));
        }
    } catch (...) {
        failure = std::current_exception();
    }
    std::exception_ptr clear_failure;
    try {
        machine.clear_scratch();
    } catch (...) {
        clear_failure = std::current_exception();
    }
    if (shims_) {
        if (auto fault = shims_->take_fault()) bail(ipa::fmt("SAP guest service failed: {}", *fault));
    }
    if (failure && clear_failure) throw detail::combine_errors(failure, clear_failure);
    if (failure) std::rethrow_exception(failure);
    if (clear_failure) std::rethrow_exception(clear_failure);
    if constexpr (!std::is_void_v<Result>) return std::move(*value);
}

}  // namespace ipa::sap
