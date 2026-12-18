#include "sap/sap_machine.h"

#include <chrono>

#include "emu/unicorn_engine.h"
#include "sap/arm64_compat.h"
#include "sap/sap_util.h"

namespace ipa::sap {
namespace {

constexpr uint64_t kReturnAddress = 0x0000'0001'0000'0000;
constexpr uint64_t kScratchBase = 0x0000'3000'0000'0000;
constexpr uint64_t kScratchSize = 32 << 20;
constexpr uint64_t kHeapBase = 0x0000'4000'0000'0000;
constexpr uint64_t kHeapSize = 64 << 20;
constexpr uint64_t kStackBase = 0x0000'5000'0000'0000;
constexpr uint64_t kStackSize = 8 << 20;
constexpr uint64_t kStackEnd = kStackBase + kStackSize;
constexpr std::chrono::milliseconds kGuestTimeout{60'000};
constexpr uint64_t kMaxOutputSize = 16 << 20;
constexpr const char* kStoreAgentZeroAliases[] = {
    "_pthread_rwlock_rdlock",  "_pthread_rwlock_rdlock$UNIX2003", "_pthread_mutex_init",
    "_pthread_mutex_destroy",  "_pthread_rwlock_destroy",
};

Error to_error(std::exception_ptr failure) {
    try {
        std::rethrow_exception(failure);
    } catch (...) {
        return current_error();
    }
}

}  // namespace

namespace detail {

Error combine_errors(std::exception_ptr first, std::exception_ptr second) {
    Error error = to_error(first);
    Error outer = to_error(second);
    error.context(outer.message());
    return error;
}

}  // namespace detail

// --- GuestMachine -------------------------------------------------------------

GuestMachine::GuestMachine() {
    engine_ = with_context("create SAP Unicorn engine", [] { return emu::Engine::arm64(); });
    const std::pair<uint64_t, uint64_t> regions[] = {
        {kReturnAddress, 4096},
        {kScratchBase, kScratchSize},
        {kHeapBase, kHeapSize},
        {kStackBase, kStackSize},
    };
    for (const auto& [address, size] : regions) {
        with_context_lazy([&] { return ipa::fmt("map SAP guest memory at {:#x}", address); },
                          [&] { engine_->mem_map(address, size); });
    }
    const uint8_t brk[4] = {0, 0, 0x20, 0xd4};
    with_context("write SAP guest return instruction", [&] { engine_->mem_write(kReturnAddress, BytesView(brk, 4)); });
}

GuestMachine::~GuestMachine() = default;
GuestMachine::GuestMachine(GuestMachine&&) noexcept = default;
GuestMachine& GuestMachine::operator=(GuestMachine&&) noexcept = default;

uint64_t GuestMachine::scratch(BytesView data, uint64_t size) {
    uint64_t reserved;
    if (__builtin_add_overflow(std::max<uint64_t>(size, 1), uint64_t(15), &reserved))
        bail("SAP scratch size overflows");
    reserved &= ~uint64_t(15);
    if (scratch_cursor_ > kScratchSize || reserved > kScratchSize - scratch_cursor_)
        bail("SAP guest scratch space exhausted");
    if (data.size() > size) bail("scratch data exceeds reservation");
    uint64_t address = kScratchBase + scratch_cursor_;
    scratch_cursor_ += reserved;
    if (data.empty() && size != 0) {
        detail::write_zeros(*engine_, address, size);
    } else if (!data.empty()) {
        engine_->mem_write(address, data);
    }
    return address;
}

void GuestMachine::clear_scratch() {
    if (scratch_cursor_ != 0) detail::write_zeros(*engine_, kScratchBase, scratch_cursor_);
    scratch_cursor_ = 0;
}

uint64_t GuestMachine::invoke(uint64_t function, std::span<const uint64_t> arguments) {
    if (function == 0) bail("SAP guest entry point is unavailable");
    for (int index = 0; index < 8; ++index) {
        uint64_t value = size_t(index) < arguments.size() ? arguments[size_t(index)] : 0;
        with_context("write SAP guest argument register",
                     [&] { engine_->reg_write(emu::REG_X0 + index, value); });
    }
    size_t extra = arguments.size() > 8 ? arguments.size() - 8 : 0;
    size_t extra_bytes;
    if (__builtin_mul_overflow(extra, size_t(8), &extra_bytes)) bail("SAP guest stack arguments overflow");
    if (extra_bytes > kStackSize) bail("SAP guest stack arguments exceed stack space");
    uint64_t stack_pointer = (kStackEnd - extra_bytes) & ~uint64_t(15);
    for (size_t index = 8; index < arguments.size(); ++index) {
        uint8_t bytes[8];
        store_le64(bytes, arguments[index]);
        with_context("write SAP guest stack argument",
                     [&] { engine_->mem_write(stack_pointer + (index - 8) * 8, BytesView(bytes, 8)); });
    }
    engine_->reg_write(emu::REG_SP, stack_pointer);
    engine_->reg_write(emu::REG_X30, kReturnAddress);

    uint64_t next = function;
    while (true) {
        std::exception_ptr execution_error;
        try {
            engine_->start_bounded(next, kReturnAddress, kGuestTimeout, 0);
            break;
        } catch (...) {
            execution_error = std::current_exception();
        }
        if (emulate_invalid_instruction(*engine_)) {
            next = with_context("resume SAP guest function", [&] { return engine_->reg_read(emu::REG_PC); });
            continue;
        }
        uint64_t pc = 0;
        uint64_t lr = 0;
        try {
            pc = engine_->reg_read(emu::REG_PC);
        } catch (...) {
        }
        try {
            lr = engine_->reg_read(emu::REG_X30);
        } catch (...) {
        }
        Error error = to_error(execution_error);
        error.context(ipa::fmt("execute SAP guest function at {:#x} from {:#x}", pc, lr));
        throw error;
    }
    uint64_t pc = engine_->reg_read(emu::REG_PC);
    if (pc != kReturnAddress) bailf("SAP guest stopped unexpectedly at {:#x}", pc);
    return with_context("read SAP guest result register", [&] { return engine_->reg_read(emu::REG_X0); });
}

// --- SapRuntimeGuest ---------------------------------------------------------------

std::unique_ptr<SapRuntimeGuest> SapRuntimeGuest::open(const assets::SapAssetBundle& bundle) {
    return open_images(SapImages::open(bundle), false);
}

std::unique_ptr<SapRuntimeGuest> SapRuntimeGuest::open_store_agent_runtime(const assets::SapAssetBundle& bundle) {
    return open_images(SapImages::open_store_agent(bundle), true);
}

std::unique_ptr<SapRuntimeGuest> SapRuntimeGuest::open_images(SapImages images, bool store_agent) {
    SapEntrypoints entries = images.entrypoints();
    GuestMachine machine;
    SapShims shims;
    shims.set_core_exports(images.core_exports());
    if (store_agent) shims.add_zero_aliases(kStoreAgentZeroAliases);
    shims.install(machine.engine());
    EngineMemory memory(machine.engine());
    images.load(memory, [&](const std::string& name) { return shims.resolve(name); });
    std::unique_ptr<SapRuntimeGuest> guest(new SapRuntimeGuest());
    guest->machine_.emplace(std::move(machine));
    guest->entries_ = entries;
    guest->shims_.emplace(std::move(shims));
    return guest;
}

SapRuntimeGuest::SapRuntimeGuest(GuestMachine machine, SapEntrypoints entries) : entries_(entries) {
    machine_.emplace(std::move(machine));
}

SapRuntimeGuest::~SapRuntimeGuest() = default;

uint64_t SapRuntimeGuest::initialize(BytesView hardware_id) {
    auto hardware = hardware_block(hardware_id);
    return with_scratch([&](GuestMachine& machine, const SapEntrypoints& entries) {
        uint64_t context_field = machine.scratch({}, 8);
        uint64_t hardware_address = machine.scratch(hardware, hardware.size());
        uint64_t status = machine.invoke(entries.initialize, {context_field, hardware_address});
        if (int32_t(status) != 0) bailf("SAP initialization returned {}", int32_t(status));
        uint64_t context = read_u64(machine, context_field);
        if (context == 0) bail("SAP initialization returned a null context");
        return context;
    });
}

std::pair<Bytes, uint32_t> SapRuntimeGuest::exchange(uint32_t version, BytesView hardware_id, uint64_t context,
                                                     BytesView input) {
    if (input.size() > UINT32_MAX) bail("SAP exchange input is too large");
    auto hardware = hardware_block(hardware_id);
    return with_scratch([&](GuestMachine& machine, const SapEntrypoints& entries) {
        uint64_t hardware_address = machine.scratch(hardware, hardware.size());
        uint64_t input_address = machine.scratch(input, input.size());
        uint64_t output_field = machine.scratch({}, 8);
        uint64_t length_field = machine.scratch({}, 8);
        uint64_t result_field = machine.scratch({}, 4);
        uint64_t status = machine.invoke(entries.exchange, {uint64_t(version), hardware_address, context,
                                                            input_address, uint64_t(input.size()), output_field,
                                                            length_field, result_field});
        if (int32_t(status) != 0) bailf("SAP exchange returned {}", int32_t(status));
        Bytes output = consume_output(machine, entries.dispose, output_field, length_field);
        uint32_t state = read_u32(machine, result_field);
        return std::pair<Bytes, uint32_t>(std::move(output), state);
    });
}

Bytes SapRuntimeGuest::sign(uint64_t context, BytesView input) {
    if (input.size() > UINT32_MAX) bail("SAP signing input is too large");
    return with_scratch([&](GuestMachine& machine, const SapEntrypoints& entries) {
        uint64_t input_address = machine.scratch(input, input.size());
        uint64_t output_field = machine.scratch({}, 8);
        uint64_t length_field = machine.scratch({}, 8);
        uint64_t status = machine.invoke(
            entries.sign, {context, input_address, uint64_t(input.size()), output_field, length_field});
        if (int32_t(status) != 0) bailf("SAP signing returned {}", int32_t(status));
        return consume_output(machine, entries.dispose, output_field, length_field);
    });
}

void SapRuntimeGuest::teardown(uint64_t context) {
    with_scratch([&](GuestMachine& machine, const SapEntrypoints& entries) {
        uint64_t status = machine.invoke(entries.teardown, {context});
        if (int32_t(status) != 0) bailf("SAP teardown returned {}", int32_t(status));
    });
}

void SapRuntimeGuest::close() {
    machine_.reset();
    shims_.reset();
}

// --- Helpers --------------------------------------------------------------------

std::array<uint8_t, 24> hardware_block(BytesView hardware_id) {
    if (hardware_id.empty() || hardware_id.size() > 20) bail("hardware ID must contain between 1 and 20 bytes");
    std::array<uint8_t, 24> block{};
    store_le32(block.data(), uint32_t(hardware_id.size()));
    std::memcpy(block.data() + 4, hardware_id.data(), hardware_id.size());
    return block;
}

uint64_t read_u64(GuestMachine& machine, uint64_t address) {
    uint8_t bytes[8];
    with_context("read SAP guest uint64", [&] { machine.engine().mem_read_into(address, bytes, 8); });
    return le64(bytes);
}

uint32_t read_u32(GuestMachine& machine, uint64_t address) {
    uint8_t bytes[4];
    with_context("read SAP guest uint32", [&] { machine.engine().mem_read_into(address, bytes, 4); });
    return le32(bytes);
}

Bytes consume_output(GuestMachine& machine, uint64_t dispose, uint64_t pointer_field, uint64_t length_field) {
    uint64_t pointer = read_u64(machine, pointer_field);
    uint64_t length = read_u64(machine, length_field);
    Bytes output;
    std::exception_ptr output_error;
    try {
        if (length > kMaxOutputSize) {
            bailf("SAP output is {} bytes, maximum is {}", length, kMaxOutputSize);
        } else if (length == 0) {
            // empty output
        } else if (pointer == 0) {
            bail("SAP returned a null output pointer");
        } else {
            output = machine.engine().mem_read(pointer, size_t(length));
        }
    } catch (...) {
        output_error = std::current_exception();
    }
    std::exception_ptr disposal_error;
    if (pointer != 0) {
        try {
            uint64_t status = machine.invoke(dispose, {pointer});
            if (int32_t(status) != 0) bailf("SAP storage disposal returned {}", int32_t(status));
        } catch (...) {
            disposal_error = std::current_exception();
        }
    }
    if (output_error && disposal_error) {
        secure_zero(output);
        throw detail::combine_errors(output_error, disposal_error);
    }
    if (output_error) std::rethrow_exception(output_error);
    if (disposal_error) {
        secure_zero(output);
        std::rethrow_exception(disposal_error);
    }
    return output;
}

}  // namespace ipa::sap
