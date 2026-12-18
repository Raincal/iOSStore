// Unit tests ported from the ipatool-rs SAP modules (machfixups, machimage,
// sap_prelinked, sap_shims, sap_machine, arm64_compat, sap_protocol,
// sap_signer, auth validate_sap_config).
#include <chrono>
#include <cstring>
#include <map>
#include <memory>

#include "core/error.h"
#include "core/http.h"
#include "platform/host/host_platform.h"
#include "core/plist.h"
#include "emu/unicorn_engine.h"
#include "sap/arm64_compat.h"
#include "sap/machfixups.h"
#include "sap/machimage.h"
#include "sap/sap_machine.h"
#include "sap/sap_prelinked.h"
#include "sap/sap_protocol.h"
#include "sap/sap_shims.h"
#include "sap/sap_signer.h"
#include "sap/sap_signer_session.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::sap;

namespace {

struct RecordedMemory : Memory {
    std::vector<std::pair<uint64_t, uint64_t>> maps;
    std::vector<std::pair<uint64_t, Bytes>> writes;
    void map(uint64_t address, uint64_t size) override { maps.emplace_back(address, size); }
    void write(uint64_t address, BytesView bytes) override {
        bool inside = false;
        for (auto [start, size] : maps) inside |= address >= start && address + bytes.size() <= start + size;
        if (!inside) bail("write outside mapped image");
        writes.emplace_back(address, Bytes(bytes.begin(), bytes.end()));
    }
};

void put32(Bytes& data, size_t offset, uint32_t value) { store_le32(data.data() + offset, value); }
void put16(Bytes& data, size_t offset, uint16_t value) { store_le16(data.data() + offset, value); }
void put64(Bytes& data, size_t offset, uint64_t value) { store_le64(data.data() + offset, value); }

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "";
}

}  // namespace

// --- machfixups ---------------------------------------------------------------------

TEST(machfixups_rejects_truncated_metadata) {
    Bytes data(20, 0);
    CHECK_THROWS(machfixups::parse(data, 0, 20));
}

TEST(machfixups_decodes_authentication_and_signed_addend) {
    Bytes data(512, 0);
    size_t payload = 128;
    put32(data, payload + 4, 32);
    put32(data, payload + 8, 64);
    put32(data, payload + 12, 68);
    put32(data, payload + 16, 1);
    put32(data, payload + 20, 1);
    put32(data, payload + 32, 1);
    put32(data, payload + 36, 8);
    size_t start = payload + 40;
    put32(data, start, 24);
    put16(data, start + 4, 64);
    put16(data, start + 6, 12);
    put16(data, start + 20, 1);
    std::memcpy(data.data() + payload + 68, "name", 5);
    put64(data, 0, (uint64_t(1) << 62) | (uint64_t(0x7ffff) << 32));
    auto result = machfixups::parse(data, uint32_t(payload), 80);
    CHECK_EQ(result.fixups.size(), size_t(1));
    CHECK_EQ(result.fixups[0].file_offset, uint64_t(0));
    CHECK(result.fixups[0].bind);
    CHECK_EQ(result.name(result.fixups[0]), std::string("name"));
    CHECK_EQ(result.fixups[0].addend, int64_t(-1));
}

TEST(machfixups_combines_import_addend_with_pointer_addend) {
    Bytes data(512, 0);
    size_t payload = 128;
    put32(data, payload + 4, 32);
    put32(data, payload + 8, 64);
    put32(data, payload + 12, 72);
    put32(data, payload + 16, 1);
    put32(data, payload + 20, 2);
    put32(data, payload + 32, 1);
    put32(data, payload + 36, 8);
    size_t start = payload + 40;
    put32(data, start, 24);
    put16(data, start + 4, 64);
    put16(data, start + 6, 12);
    put16(data, start + 20, 1);
    put32(data, payload + 68, uint32_t(int32_t(-7)));
    std::memcpy(data.data() + payload + 72, "name", 5);
    put64(data, 0, (uint64_t(1) << 62) | (uint64_t(5) << 32));
    auto result = machfixups::parse(data, uint32_t(payload), 84);
    CHECK_EQ(result.fixups.size(), size_t(1));
    CHECK(result.fixups[0].bind);
    CHECK_EQ(result.name(result.fixups[0]), std::string("name"));
    CHECK_EQ(result.fixups[0].addend, int64_t(-2));
}

// --- machimage ----------------------------------------------------------------------

TEST(machimage_rewrites_arm64e_control_flow_and_data_authentication) {
    CHECK_EQ(without_pointer_authentication(0xd65f0bff), 0xd65f03c0u);
    CHECK_EQ(without_pointer_authentication(0xd61f0a00), 0xd61f0200u);
    CHECK_EQ(without_pointer_authentication(0xd63f0a20), 0xd63f0220u);
    CHECK_EQ(without_pointer_authentication(0xdac123e3), 0xd503201fu);
    CHECK_EQ(without_pointer_authentication(0xd503211f), 0xd503201fu);
    CHECK_EQ(without_pointer_authentication(0xd503201f), 0xd503201fu);
}

TEST(machimage_section_rewrite_respects_bounds) {
    Bytes image = {0xaa, 0xff, 0x0b, 0x5f, 0xd6, 0xaa};
    rewrite_instruction_section(image, 1, 4);
    CHECK(image == (Bytes{0xaa, 0xc0, 0x03, 0x5f, 0xd6, 0xaa}));
    CHECK_THROWS(rewrite_instruction_section(image, UINT64_MAX, 2));
    CHECK_THROWS(rewrite_instruction_section(image, 4, 4));
}

TEST(machimage_rejects_invalid_segment_ranges) {
    Segment segment{"__DATA", 0x1000, 8, 8, 16};
    CHECK_THROWS(detail::validate_segments("test", 32, {segment}));
    segment.size = 16;
    segment.file_offset = UINT64_MAX - 7;
    CHECK_THROWS(detail::validate_segments("test", 32, {segment}));
}

TEST(machimage_prelinked_import_replacement_only_changes_data_segments) {
    const uint64_t old_value = 0x0102030405060708ULL;
    const uint64_t replacement = 0x8877665544332211ULL;
    Bytes data(32, 0);
    put64(data, 0, old_value);
    put64(data, 16, old_value);
    Image image = detail::make_image_for_test(
        "fixture", data, 0x1000, {{"__TEXT", 0x1000, 16, 0, 16}, {"__DATA", 0x2000, 16, 16, 16}}, {}, {});
    std::vector<std::pair<uint64_t, std::string>> external = {{old_value, "import"}};
    image.prepare_prelinked(external, [&](const std::string& name) {
        CHECK_EQ(name, std::string("import"));
        return replacement;
    });
    Bytes prepared(32);
    image.read_prepared(0, prepared);
    CHECK_EQ(le64(prepared.data()), old_value);
    CHECK_EQ(le64(prepared.data() + 16), replacement);
    CHECK_THROWS(image.prepare_prelinked({}, [](const std::string&) -> uint64_t { throw Error("unreachable"); }));
}

TEST(machimage_chained_relocation_uses_load_base_and_signed_bind_addends) {
    Bytes data(24, 0);
    machfixups::Fixup rebase{.file_offset = 0, .bind = false, .target = 0x1234};
    machfixups::Fixup bind{.file_offset = 8, .bind = true, .import = 0, .addend = -4};
    Image image = detail::make_image_for_test("fixture", data, 0x1000, {{"__DATA", 0x1000, 24, 0, 24}},
                                              {rebase, bind}, {{"_symbol", 0}});
    image.relocate(0x4000, [](const std::string& name) {
        CHECK_EQ(name, std::string("_symbol"));
        return uint64_t(0x9000);
    });
    Bytes prepared(24);
    image.read_prepared(0, prepared);
    CHECK_EQ(le64(prepared.data()), uint64_t(0x5234));
    CHECK_EQ(le64(prepared.data() + 8), uint64_t(0x8ffc));
    RecordedMemory memory;
    image.load(memory);
    CHECK(memory.maps == (std::vector<std::pair<uint64_t, uint64_t>>{{0x4000, 0x1000}}));
    CHECK_EQ(memory.writes[0].first, uint64_t(0x4000));
    CHECK(memory.writes[0].second == prepared);
    CHECK_THROWS(image.relocate(0x5000, [](const std::string&) -> uint64_t { throw Error("unreachable"); }));
}

TEST(machimage_load_requires_preparation_and_rejects_out_of_segment_fixups) {
    Bytes data(24, 0);
    Image unprepared = detail::make_image_for_test("fixture", data, 0x1000, {{"__DATA", 0x1000, 24, 0, 24}}, {}, {});
    RecordedMemory memory;
    CHECK(error_text([&] { unprepared.load(memory); }).find("must be prepared before loading") != std::string::npos);
    machfixups::Fixup outside{.file_offset = 20, .bind = false, .target = 1};
    Image bad = detail::make_image_for_test("fixture", data, 0x1000, {{"__DATA", 0x1000, 24, 0, 24}}, {outside}, {});
    CHECK(error_text([&] { bad.relocate(0, [](const std::string&) { return uint64_t(0); }); })
              .find("chained fixup at 0x14 exceeds a file-backed segment of fixture") != std::string::npos);
}

TEST(machimage_streams_large_segments_with_patches_across_chunks) {
    // A segment larger than the 4 MiB load window with patches straddling it.
    const size_t size = (size_t(9) << 20) + 24;
    Bytes data(size);
    for (size_t i = 0; i < size; ++i) data[i] = uint8_t(i * 7);
    const uint64_t window = uint64_t(4) << 20;
    std::vector<machfixups::Fixup> fixups = {
        {.file_offset = window - 4, .bind = false, .target = 0x11},
        {.file_offset = 2 * window - 8, .bind = true, .import = 0, .addend = 3},
        {.file_offset = 16, .bind = false, .target = 0x22},
    };
    Image image = detail::make_image_for_test("big", data, 0x10000, {{"__DATA", 0x10000, size, 0, size}}, fixups,
                                              {{"_x", 0}});
    image.relocate(0x100000, [](const std::string&) { return uint64_t(0x500); });
    struct Sparse : Memory {
        std::map<uint64_t, Bytes> regions;
        void map(uint64_t address, uint64_t size) override { regions[address] = Bytes(size_t(size), 0); }
        void write(uint64_t address, BytesView bytes) override {
            auto it = std::prev(regions.upper_bound(address));
            std::memcpy(it->second.data() + (address - it->first), bytes.data(), bytes.size());
        }
    } memory;
    image.load(memory);
    Bytes expected = data;
    put64(expected, size_t(window - 4), 0x100011);
    put64(expected, size_t(2 * window - 8), 0x503);
    put64(expected, 16, 0x100022);
    const Bytes& loaded = memory.regions.at(0x100000);
    CHECK(std::equal(expected.begin(), expected.end(), loaded.begin()));
}

// --- sap_prelinked ------------------------------------------------------------------

TEST(prelinked_installs_pinned_trampolines_and_slots) {
    RecordedMemory memory;
    prelinked::install(memory, [](const std::string&) { return uint64_t(0x123456789abcdef0ULL); });
    CHECK_EQ(memory.writes.size(), prelinked::kFunctions.size() + prelinked::kSlots.size());
    CHECK_EQ(memory.maps.size(), size_t(21));
    const Bytes& first = memory.writes[0].second;
    CHECK(Bytes(first.begin(), first.begin() + 8) == (Bytes{0x50, 0x00, 0x00, 0x58, 0x00, 0x02, 0x1f, 0xd6}));
    CHECK_EQ(le64(first.data() + 8), uint64_t(0x123456789abcdef0ULL));
    CHECK_EQ(le64(memory.writes.back().second.data()), uint64_t(0x123456789abcdef0ULL));
}

TEST(prelinked_resolve_failure_does_not_map_memory) {
    RecordedMemory memory;
    CHECK_THROWS(prelinked::install(memory, [](const std::string&) -> uint64_t { bail("unavailable"); }));
    CHECK(memory.maps.empty());
}

// --- sap_shims ----------------------------------------------------------------------

TEST(shims_aliases_and_dynamic_imports_have_stable_slots) {
    SapShims shims;
    uint64_t first = shims.resolve("_CFRelease");
    CHECK_EQ(first, shims.resolve("_CFRelease"));
    CHECK(shims.handler_kind(first) == SapShims::HandlerKind::Return);
    CHECK_EQ(shims.handler_value(first), uint64_t(0));
    uint64_t missing = shims.resolve("_missing");
    CHECK_EQ(missing, shims.resolve("_missing"));
    CHECK(shims.handler_kind(missing) == SapShims::HandlerKind::Unsupported);
    CHECK(missing >= kShimBase && missing < kShimBase + kShimCodeSize);
    CHECK(shims.resolve("___stack_chk_guard") >= kShimBase + kShimCodeSize);
}

TEST(shims_dispatch_service_results_and_report_unsupported_imports) {
    GuestMachine machine;
    SapShims shims;
    shims.install(machine.engine());
    uint64_t zero = shims.resolve("_CFRelease");
    CHECK_EQ(machine.invoke(zero, {123}), uint64_t(0));
    uint64_t unchanged = shims.resolve("___chkstk_darwin");
    CHECK_EQ(machine.invoke(unchanged, {123}), uint64_t(123));
    uint64_t malloc_fn = shims.resolve("_malloc");
    uint64_t malloc_size = shims.resolve("_malloc_size");
    uint64_t free_fn = shims.resolve("_free");
    uint64_t pointer = machine.invoke(malloc_fn, {24});
    CHECK_EQ(pointer, uint64_t(0x0000'4000'0000'0000));
    CHECK_EQ(machine.invoke(malloc_size, {pointer}), uint64_t(32));
    const uint8_t marker[4] = {1, 2, 3, 4};
    machine.engine().mem_write(pointer, BytesView(marker, 4));
    CHECK_EQ(machine.invoke(free_fn, {pointer}), uint64_t(0));
    CHECK(machine.engine().mem_read(pointer, 4) == Bytes(4, 0));
    CHECK_EQ(machine.invoke(malloc_fn, {24}), pointer);
    uint64_t unsupported = shims.resolve("_unknown");
    CHECK_THROWS(machine.invoke(unsupported, {}));
    auto fault = shims.take_fault();
    CHECK(fault.has_value() && fault->find("_unknown") != std::string::npos);
}

TEST(shims_realloc_calloc_and_once_callbacks) {
    GuestMachine machine;
    SapShims shims;
    shims.install(machine.engine());
    auto& engine = machine.engine();
    uint64_t calloc_fn = shims.resolve("_calloc");
    uint64_t realloc_fn = shims.resolve("_realloc");
    uint64_t a = machine.invoke(calloc_fn, {3, 8});
    const uint8_t bytes[4] = {9, 8, 7, 6};
    engine.mem_write(a, BytesView(bytes, 4));
    uint64_t same = machine.invoke(realloc_fn, {a, 32});
    CHECK_EQ(same, a);
    uint64_t moved = machine.invoke(realloc_fn, {a, 100});
    CHECK(moved != a);
    CHECK(engine.mem_read(moved, 4) == Bytes(bytes, bytes + 4));
    // pthread_once runs the initializer once and returns through callback.complete.
    engine.mem_map(0x2000, 4096);
    // initializer: mov x9, #7 ; str x9, [x10] ; ret  (x10 preset to the flag)
    const uint8_t code[] = {0xe9, 0x00, 0x80, 0xd2, 0x49, 0x01, 0x00, 0xf9, 0xc0, 0x03, 0x5f, 0xd6};
    engine.mem_write(0x2000, BytesView(code, sizeof(code)));
    engine.mem_write(0x2800, Bytes(8, 0xff));  // control word (not 0 / not done)
    engine.reg_write(emu::reg_x(10), 0x2900);
    uint64_t once = shims.resolve("_pthread_once");
    CHECK_EQ(machine.invoke(once, {0x2800, 0x2000}), uint64_t(0));
    CHECK_EQ(le64(engine.mem_read(0x2900, 8).data()), uint64_t(7));
    CHECK_EQ(le64(engine.mem_read(0x2800, 8).data()), uint64_t(0x4f4e4345));
    engine.mem_write(0x2900, Bytes(8, 0));
    CHECK_EQ(machine.invoke(once, {0x2800, 0x2000}), uint64_t(0));
    CHECK_EQ(le64(engine.mem_read(0x2900, 8).data()), uint64_t(0));
    CHECK(!shims.take_fault().has_value());
}

// --- sap_machine --------------------------------------------------------------------

TEST(machine_hardware_block_matches_guest_abi) {
    const uint8_t id[3] = {1, 2, 3};
    auto block = hardware_block(BytesView(id, 3));
    CHECK(Bytes(block.begin(), block.begin() + 8) == (Bytes{3, 0, 0, 0, 1, 2, 3, 0}));
    CHECK_THROWS(hardware_block({}));
    Bytes long_id(21, 0);
    CHECK_THROWS(hardware_block(long_id));
}

TEST(machine_invokes_guest_with_register_and_stack_arguments) {
    GuestMachine guest;
    guest.engine().mem_map(0x2000, 4096);
    const uint8_t add[] = {0, 0, 1, 0x8b, 0xc0, 3, 0x5f, 0xd6};  // add x0, x0, x1; ret
    guest.engine().mem_write(0x2000, BytesView(add, sizeof(add)));
    CHECK_EQ(guest.invoke(0x2000, {19, 23}), uint64_t(42));
    const uint8_t load[] = {0xe0, 3, 0x40, 0xf9, 0xc0, 3, 0x5f, 0xd6};  // ldr x0, [sp]; ret
    guest.engine().mem_write(0x2008, BytesView(load, sizeof(load)));
    CHECK_EQ(guest.invoke(0x2008, {0, 0, 0, 0, 0, 0, 0, 0, 99}), uint64_t(99));
    CHECK(error_text([&] { guest.invoke(0, {}); }).find("SAP guest entry point is unavailable") !=
          std::string::npos);
}

TEST(machine_scratch_reservations_are_aligned_and_cleared) {
    GuestMachine guest;
    guest.begin_call();
    const uint8_t data[3] = {1, 2, 3};
    uint64_t first = guest.scratch(BytesView(data, 3), 3);
    uint64_t second = guest.scratch({}, 8);
    CHECK_EQ(second - first, uint64_t(16));
    CHECK(guest.engine().mem_read(first, 3) == Bytes(data, data + 3));
    guest.clear_scratch();
    CHECK(guest.engine().mem_read(first, 24) == Bytes(24, 0));
    CHECK_THROWS(guest.scratch({}, (uint64_t(32) << 20) + 1));
}

TEST(machine_reports_faulting_guest_with_pc_and_lr) {
    GuestMachine guest;
    guest.engine().mem_map(0x2000, 4096);
    const uint8_t udf[4] = {0, 0, 0, 0};
    guest.engine().mem_write(0x2000, BytesView(udf, 4));
    std::string text = error_text([&] { guest.invoke(0x2000, {}); });
    CHECK(text.find("execute SAP guest function at 0x2000 from 0x100000000") != std::string::npos);
}

TEST(machine_emulates_invalid_compat_instruction_and_resumes) {
    GuestMachine guest;
    auto& engine = guest.engine();
    engine.mem_map(0x2000, 4096);
    engine.mem_map(0x4000, 4096);
    // casal x1, x3, [x2] ; ret   (CASAL may be unsupported by Unicorn; either way the result matches)
    uint32_t casal = 0xc8e0fc00u | (1u << 16) | (2u << 5) | 3u;
    uint8_t code[8];
    store_le32(code, casal);
    store_le32(code + 4, 0xd65f03c0);
    engine.mem_write(0x2000, BytesView(code, 8));
    uint8_t seven[8];
    store_le64(seven, 7);
    engine.mem_write(0x4000, BytesView(seven, 8));
    engine.reg_write(emu::reg_x(1), 7);
    engine.reg_write(emu::reg_x(2), 0x4000);
    engine.reg_write(emu::reg_x(3), 9);
    guest.invoke(0x2000, {0, 7, 0x4000, 9});
    CHECK_EQ(le64(engine.mem_read(0x4000, 8).data()), uint64_t(9));
    CHECK_EQ(engine.reg_read(emu::reg_x(1)), uint64_t(7));
}

TEST(arm64_compat_emulates_vector_and_atomic_instructions_in_guest_state) {
    auto engine = emu::Engine::arm64();
    engine->mem_map(0x1000, 4096);
    engine->mem_map(0x2000, 4096);
    uint32_t eor3 = 0xce000000u | (1u << 5) | (2u << 16) | (3u << 10) | 4u;
    uint8_t word[8];
    store_le32(word, eor3);
    engine->mem_write(0x1000, BytesView(word, 4));
    engine->reg_write(emu::REG_PC, 0x1000);
    std::array<uint8_t, 16> f0, x33, x0f;
    f0.fill(0xf0);
    x33.fill(0x33);
    x0f.fill(0x0f);
    engine->reg_write_128(emu::REG_V0 + 1, f0);
    engine->reg_write_128(emu::REG_V0 + 2, x33);
    engine->reg_write_128(emu::REG_V0 + 3, x0f);
    CHECK(emulate_invalid_instruction(*engine));
    std::array<uint8_t, 16> cc;
    cc.fill(0xcc);
    CHECK(engine->reg_read_128(emu::REG_V0 + 4) == cc);
    CHECK_EQ(engine->reg_read(emu::REG_PC), uint64_t(0x1004));

    uint32_t casal = 0xc8e0fc00u | (1u << 16) | (2u << 5) | 3u;
    store_le32(word, casal);
    engine->mem_write(0x1004, BytesView(word, 4));
    store_le64(word, 7);
    engine->mem_write(0x2000, BytesView(word, 8));
    engine->reg_write(emu::reg_x(1), 7);
    engine->reg_write(emu::reg_x(2), 0x2000);
    engine->reg_write(emu::reg_x(3), 9);
    CHECK(emulate_invalid_instruction(*engine));
    CHECK_EQ(le64(engine->mem_read(0x2000, 8).data()), uint64_t(9));
    CHECK_EQ(engine->reg_read(emu::reg_x(1)), uint64_t(7));

    uint32_t swpal = 0xb8e08000u | (4u << 16) | (2u << 5) | 5u;
    store_le32(word, swpal);
    engine->mem_write(0x1008, BytesView(word, 4));
    store_le32(word, 11);
    engine->mem_write(0x2000, BytesView(word, 4));
    engine->reg_write(emu::reg_x(4), 0xffffffff0000000dULL);
    CHECK(emulate_invalid_instruction(*engine));
    CHECK_EQ(le32(engine->mem_read(0x2000, 4).data()), uint32_t(13));
    CHECK_EQ(engine->reg_read(emu::reg_x(5)), uint64_t(11));
    CHECK_EQ(engine->reg_read(emu::REG_PC), uint64_t(0x100c));
    CHECK(needs_compat_hook(casal) && !needs_compat_hook(0xd503201f));
}

TEST(arm64_compat_hooks_execute_guest_opcodes_with_one_bounded_run) {
    auto engine = emu::Engine::arm64();
    engine->mem_map(0x1000, 4096);
    engine->mem_map(0x2000, 4096);
    const uint32_t opcodes[] = {
        0xce000000u | (1u << 5) | (2u << 16) | (3u << 10) | 4u,
        0xc8e0fc00u | (1u << 16) | (2u << 5) | 3u,
        0xb8e08000u | (4u << 16) | (2u << 5) | 5u,
    };
    for (size_t index = 0; index < 3; ++index) {
        uint64_t address = 0x1000 + index * 4;
        uint8_t word[4];
        store_le32(word, opcodes[index]);
        engine->mem_write(address, BytesView(word, 4));
        uint32_t opcode = opcodes[index];
        engine->add_code_hook(address, address, [opcode](const emu::HookContext& context, uint64_t pc, uint32_t) {
            emulate_hook_instruction(context, pc, opcode);
        });
    }
    std::array<uint8_t, 16> f0, x33, x0f, cc;
    f0.fill(0xf0);
    x33.fill(0x33);
    x0f.fill(0x0f);
    cc.fill(0xcc);
    engine->reg_write_128(emu::REG_V0 + 1, f0);
    engine->reg_write_128(emu::REG_V0 + 2, x33);
    engine->reg_write_128(emu::REG_V0 + 3, x0f);
    uint8_t seven[8];
    store_le64(seven, 7);
    engine->mem_write(0x2000, BytesView(seven, 8));
    engine->reg_write(emu::reg_x(1), 7);
    engine->reg_write(emu::reg_x(2), 0x2000);
    engine->reg_write(emu::reg_x(3), 9);
    engine->reg_write(emu::reg_x(4), 13);
    engine->start_bounded(0x1000, 0x100c, std::chrono::seconds(2), 3);
    CHECK_EQ(engine->reg_read(emu::REG_PC), uint64_t(0x100c));
    CHECK(engine->reg_read_128(emu::REG_V0 + 4) == cc);
    CHECK_EQ(engine->reg_read(emu::reg_x(1)), uint64_t(7));
    CHECK_EQ(engine->reg_read(emu::reg_x(5)), uint64_t(9));
    CHECK_EQ(le32(engine->mem_read(0x2000, 4).data()), uint32_t(13));
}

TEST(machine_sap_guest_exchanges_signs_and_disposes_buffers) {
    GuestMachine machine;
    auto& engine = machine.engine();
    engine.mem_map(0x2000, 4096);
    engine.mem_map(0x3000, 4096);
    Bytes rets(20, 0);
    for (size_t i = 0; i < 5; ++i) put32(rets, i * 4, 0xd65f03c0);
    engine.mem_write(0x2000, rets);
    engine.mem_write(0x3000, view(std::string("request")));
    engine.mem_write(0x3010, view(std::string("sig")));
    engine.add_code_hook(0x2000, 0x2000, [](const emu::HookContext& context, uint64_t, uint32_t) {
        uint64_t field = context.reg_read(emu::REG_X0);
        uint8_t value[8];
        store_le64(value, 42);
        context.mem_write(field, BytesView(value, 8));
        context.reg_write(emu::REG_X0, 0);
    });
    auto exchanges = std::make_shared<int>(0);
    engine.add_code_hook(0x2004, 0x2004, [exchanges](const emu::HookContext& context, uint64_t, uint32_t) {
        bool first = *exchanges == 0;
        ++*exchanges;
        uint8_t value[8];
        store_le64(value, first ? 0x3000 : 0);
        context.mem_write(context.reg_read(emu::reg_x(5)), BytesView(value, 8));
        store_le64(value, first ? 7 : 0);
        context.mem_write(context.reg_read(emu::reg_x(6)), BytesView(value, 8));
        store_le32(value, first ? 1 : 0);
        context.mem_write(context.reg_read(emu::reg_x(7)), BytesView(value, 4));
        context.reg_write(emu::REG_X0, 0);
    });
    engine.add_code_hook(0x2008, 0x2008, [](const emu::HookContext& context, uint64_t, uint32_t) {
        uint8_t value[8];
        store_le64(value, 0x3010);
        context.mem_write(context.reg_read(emu::reg_x(3)), BytesView(value, 8));
        store_le64(value, 3);
        context.mem_write(context.reg_read(emu::reg_x(4)), BytesView(value, 8));
        context.reg_write(emu::REG_X0, 0);
    });
    engine.add_code_hook(0x200c, 0x200c,
                         [](const emu::HookContext& context, uint64_t, uint32_t) { context.reg_write(emu::REG_X0, 0); });
    auto disposals = std::make_shared<int>(0);
    engine.add_code_hook(0x2010, 0x2010, [disposals](const emu::HookContext& context, uint64_t, uint32_t) {
        ++*disposals;
        context.reg_write(emu::REG_X0, 0);
    });
    SapRuntimeGuest guest(std::move(machine), SapEntrypoints{0x2000, 0x2004, 0x2008, 0x200c, 0x2010});
    const uint8_t hardware[6] = {1, 2, 3, 4, 5, 6};
    CHECK_EQ(guest.initialize(BytesView(hardware, 6)), uint64_t(42));
    auto first = guest.exchange(200, BytesView(hardware, 6), 42, view(std::string("certificate")));
    CHECK(first.first == to_bytes("request"));
    CHECK_EQ(first.second, uint32_t(1));
    auto second = guest.exchange(200, BytesView(hardware, 6), 42, view(std::string("reply")));
    CHECK(second.first.empty());
    CHECK_EQ(second.second, uint32_t(0));
    CHECK(guest.sign(42, view(std::string("payload"))) == to_bytes("sig"));
    guest.teardown(42);
    guest.close();
    CHECK_EQ(*exchanges, 2);
    CHECK_EQ(*disposals, 2);
    CHECK(error_text([&] { guest.teardown(42); }).find("SAP guest machine is closed") != std::string::npos);
}

// --- sap_protocol -------------------------------------------------------------------

namespace {

struct MockClient : SapHttpClient {
    std::vector<SapRequest> calls;
    SapResponse send(SapRequest request) override {
        bool get = request.method == "GET";
        const char* key = get ? "sign-sap-setup-cert" : "sign-sap-setup-buffer";
        std::string value = get ? "certificate" : "reply";
        calls.push_back(std::move(request));
        return SapResponse{200, detail::encode_plist_bytes(key, view(value))};
    }
};

}  // namespace

TEST(protocol_exchanges_certificate_and_setup_plists) {
    auto client = std::make_shared<MockClient>();
    SapProtocol protocol(client);
    Url endpoint = Url::parse("https://example.test/setup");
    CHECK(protocol.certificate(endpoint) == to_bytes("certificate"));
    CHECK(protocol.exchange(endpoint, view(std::string("request"))) == to_bytes("reply"));
    CHECK_EQ(client->calls[0].method, std::string("GET"));
    CHECK_EQ(std::string(client->calls[0].user_agent), std::string(detail::kSapUserAgent));
    CHECK(!client->calls[0].body.has_value());
    CHECK_EQ(client->calls[1].method, std::string("POST"));
    CHECK_EQ(std::string(client->calls[1].content_type), std::string("application/x-plist"));
    CHECK(detail::plist_bytes(*client->calls[1].body, "sign-sap-setup-buffer") == to_bytes("request"));
}

TEST(protocol_rejects_invalid_status_body_and_endpoint) {
    CHECK(error_text([] { detail::parse_response(SapResponse{503, {}}, "sign-sap-setup-cert"); }) ==
          "apple returned HTTP 503");
    CHECK(error_text([] {
              detail::parse_response(SapResponse{200, Bytes(detail::kMaxSetupBody + 1, 0)}, "sign-sap-setup-cert");
          }) == "apple response exceeds 1048576 bytes");
    CHECK(error_text([] { detail::plist_bytes(to_bytes("<plist><dict/></plist>"), "sign-sap-setup-cert"); }) ==
          "Apple plist is missing sign-sap-setup-cert");
    CHECK_THROWS(detail::validate_endpoint(Url::parse("http://example.test")));
    CHECK_THROWS(detail::validate_endpoint(Url::parse("https://user@example.test")));
}

TEST(protocol_parses_public_setup_certificate_fixture) {
    Bytes document = [] {
        FILE* file = std::fopen(test::data_path("sap/setupCert.plist").c_str(), "rb");
        if (!file) bail("missing setupCert.plist fixture");
        Bytes bytes(8192);
        size_t count = std::fread(bytes.data(), 1, bytes.size(), file);
        std::fclose(file);
        bytes.resize(count);
        return bytes;
    }();
    Bytes certificate = detail::parse_response(SapResponse{200, document}, "sign-sap-setup-cert");
    CHECK_EQ(certificate.size(), size_t(2385));
    CHECK(certificate[0] == 0x01 && certificate[1] == 0x02);
}

namespace {

struct RecordingHttpClient : http::Client {
    std::vector<http::Request> requests;
    size_t body_size = 0;
    int status = 200;
    http::Response send(const http::Request& request, size_t max_body) override {
        requests.push_back(request);
        if (body_size > max_body) bail(std::format("HTTP response body exceeds {} bytes", max_body));
        http::Response response;
        response.status = status;
        response.body = Bytes(body_size, 0x41);
        return response;
    }
    std::unique_ptr<http::StreamResponse> open(const http::Request&) override { bail("unused"); }
};

}  // namespace

TEST(protocol_http_client_sets_request_options_and_bounds_bodies) {
    auto fake = std::make_shared<RecordingHttpClient>();
    http::set_client(fake);
    struct Restore {
        ~Restore() { http::set_client(ipa::host::make_curl_client()); }
    } restore;
    HttpSapClient client;
    fake->body_size = 3;
    SapResponse response = client.send(SapRequest{"POST", Url::parse("https://example.test/setup"),
                                                  detail::kSapUserAgent, "application/x-plist", to_bytes("abc")});
    CHECK_EQ(response.status, 200);
    CHECK_EQ(response.body.size(), size_t(3));
    const http::Request& sent = fake->requests.at(0);
    CHECK_EQ(sent.method, std::string("POST"));
    CHECK_EQ(sent.url, std::string("https://example.test/setup"));
    CHECK_EQ(sent.timeout.count(), int64_t(30000));
    CHECK_EQ(sent.headers.get("User-Agent").value_or(""), std::string(detail::kSapUserAgent));
    CHECK_EQ(sent.headers.get("Content-Type").value_or(""), std::string("application/x-plist"));
    CHECK(sent.body.has_value() && *sent.body == to_bytes("abc"));
    fake->status = 404;
    CHECK(client.send(SapRequest{"GET", Url::parse("https://example.test/cert"), detail::kSapUserAgent, nullptr,
                                 std::nullopt})
              .body.empty());
    fake->status = 200;
    fake->body_size = detail::kMaxSetupBody + 1;
    CHECK_EQ(error_text([&] {
                 client.send(SapRequest{"GET", Url::parse("https://example.test/cert"), detail::kSapUserAgent, nullptr,
                                        std::nullopt});
             }),
             std::string("send SAP request: Apple response exceeds 1048576 bytes"));
    CHECK_EQ(error_text([&] {
                 client.send(SapRequest{"POST", Url::parse("https://example.test/setup"), detail::kSapUserAgent,
                                        "application/x-plist", Bytes(detail::kMaxSetupBody + 1, 0)});
             }),
             std::string("Store request body exceeds 1048576 bytes"));
}

// --- auth validate_sap_config ------------------------------------------------------

namespace {

SapConfig valid_config() {
    SapConfig config;
    config.auth_endpoint = Url::parse("https://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate");
    config.amd_finish_url = Url::parse("https://auth.itunes.apple.com/auth/v1/otp/1.5/finish");
    config.setup_url = Url::parse("https://example.test/setup");
    config.certificate_url = Url::parse("https://example.test/cert");
    config.version = 200;
    return config;
}

}  // namespace

TEST(validate_sap_config_checks_endpoints_and_version) {
    validate_sap_config(valid_config());
    SapConfig native = valid_config();
    native.auth_endpoint = Url::parse("https://auth.itunes.apple.com/auth/v1/native/fast");
    validate_sap_config(native);
    native.auth_endpoint = Url::parse("https://p45-buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    validate_sap_config(native);
    SapConfig bad = valid_config();
    bad.auth_endpoint = Url::parse("https://auth.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate");
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }), std::string("unsupported authentication endpoint"));
    bad = valid_config();
    bad.auth_endpoint = Url::parse("http://buy.itunes.apple.com/WebObjects/MZFinance.woa/wa/authenticate/");
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }), std::string("invalid authentication endpoint"));
    bad = valid_config();
    bad.auth_endpoint = Url::parse("https://buy.itunes.apple.com:444/WebObjects/MZFinance.woa/wa/authenticate/");
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }), std::string("invalid authentication endpoint"));
    bad = valid_config();
    bad.amd_finish_url = Url::parse("https://buy.itunes.apple.com/finish");
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }),
             std::string("unsupported ADI provisioning host buy.itunes.apple.com"));
    bad = valid_config();
    bad.setup_url = Url::parse("http://example.test/setup");
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }), std::string("invalid SAP setup endpoint in bag"));
    bad = valid_config();
    bad.version = 201;
    CHECK_EQ(error_text([&] { validate_sap_config(bad); }), std::string("unsupported SAP version 201 in bag"));
}

// --- sap_signer (Signer<G> with fakes) ---------------------------------------------

namespace {

struct GuestState {
    int exchanges = 0, signs = 0, teardowns = 0, closes = 0;
    bool wrong_state = false;
};

struct FakeGuest : SapGuest {
    std::shared_ptr<GuestState> state;
    explicit FakeGuest(std::shared_ptr<GuestState> s) : state(std::move(s)) {}
    static bool is_id(BytesView id) { return equal(id, Bytes{1, 2, 3, 4, 5, 6}); }
    uint64_t initialize(BytesView hardware_id) override {
        if (!is_id(hardware_id)) bail("unexpected hardware id");
        return 42;
    }
    std::pair<Bytes, uint32_t> exchange(uint32_t version, BytesView hardware_id, uint64_t context,
                                        BytesView message) override {
        if (version != 200 || !is_id(hardware_id) || context != 42) bail("unexpected exchange arguments");
        state->exchanges += 1;
        if (state->exchanges == 1) {
            if (!equal(message, view(std::string("certificate")))) bail("unexpected certificate");
            return {to_bytes("request"), state->wrong_state ? 2u : 1u};
        }
        if (!equal(message, view(std::string("reply")))) bail("unexpected reply");
        return {Bytes(), 0};
    }
    Bytes sign(uint64_t context, BytesView message) override {
        if (context != 42 || !equal(message, view(std::string("payload")))) bail("unexpected sign");
        state->signs += 1;
        return to_bytes("signature");
    }
    void teardown(uint64_t context) override {
        if (context != 42) bail("unexpected teardown");
        state->teardowns += 1;
    }
    void close() override { state->closes += 1; }
};

SapConfig fake_config() {
    SapConfig config = valid_config();
    return config;
}

}  // namespace

TEST(signer_completes_setup_signs_and_closes_once) {
    auto state = std::make_shared<GuestState>();
    SapProtocol protocol(std::make_shared<MockClient>());
    const uint8_t id[6] = {1, 2, 3, 4, 5, 6};
    auto signer = detail::SignerSession::create(std::make_unique<FakeGuest>(state), protocol, fake_config(),
                                                BytesView(id, 6));
    CHECK(signer->sign(view(std::string("payload"))) == to_bytes("signature"));
    signer->close();
    signer->close();
    CHECK_EQ(error_text([&] { signer->sign(view(std::string("payload"))); }), std::string("SAP signer is closed"));
    CHECK_EQ(state->exchanges, 2);
    CHECK_EQ(state->signs, 1);
    CHECK_EQ(state->teardowns, 1);
    CHECK_EQ(state->closes, 1);
}

TEST(signer_failed_setup_tears_down_guest) {
    auto state = std::make_shared<GuestState>();
    state->wrong_state = true;
    SapProtocol protocol(std::make_shared<MockClient>());
    const uint8_t id[6] = {1, 2, 3, 4, 5, 6};
    std::string text = error_text([&] {
        detail::SignerSession::create(std::make_unique<FakeGuest>(state), protocol, fake_config(), BytesView(id, 6));
    });
    CHECK_EQ(text, std::string("SAP setup entered unexpected state 2"));
    CHECK_EQ(state->exchanges, 1);
    CHECK_EQ(state->teardowns, 1);
    CHECK_EQ(state->closes, 1);
}

TEST(signer_rejects_invalid_hardware_ids) {
    auto state = std::make_shared<GuestState>();
    SapProtocol protocol(std::make_shared<MockClient>());
    Bytes too_long(21, 1);
    CHECK_EQ(error_text([&] {
                 detail::SignerSession::create(std::make_unique<FakeGuest>(state), protocol, fake_config(), too_long);
             }),
             std::string("SAP hardware ID must contain between 1 and 20 bytes"));
    CHECK_EQ(state->closes, 1);
    CHECK_EQ(state->teardowns, 0);
}
