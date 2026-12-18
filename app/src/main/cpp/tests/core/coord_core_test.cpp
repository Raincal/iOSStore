// Tests for coordinator-owned core pieces: bytes, error, operation, fs,
// timeutil, http helpers, config and the Unicorn wrapper.
#include <unicorn/unicorn.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <thread>

#include "core/bytes.h"
#include "core/config.h"
#include "core/error.h"
#include "core/fmt.h"
#include "core/fs.h"
#include "core/http.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/timeutil.h"
#include "emu/unicorn_engine.h"
#include "platform/host/host_platform.h"
#include "tests/test.h"

using namespace ipa;

TEST(bytes_hex_and_base64_round_trip) {
    Bytes data = {0x00, 0x01, 0xfe, 0xff, 0x10};
    CHECK_EQ(hex_lower(data), std::string("0001feff10"));
    CHECK_EQ(hex_upper(data), std::string("0001FEFF10"));
    CHECK(from_hex("0001FEff10") == data);
    CHECK_THROWS(from_hex("abc"));
    CHECK_EQ(base64_encode(to_bytes("")), std::string(""));
    CHECK_EQ(base64_encode(to_bytes("f")), std::string("Zg=="));
    CHECK_EQ(base64_encode(to_bytes("fo")), std::string("Zm8="));
    CHECK_EQ(base64_encode(to_bytes("foobar")), std::string("Zm9vYmFy"));
    CHECK(base64_decode("Zm9vYg==") == to_bytes("foob"));
    CHECK(base64_decode("Zm9v\nYmE=") == to_bytes("fooba"));
    CHECK_THROWS(base64_decode("Zm9v!"));
    CHECK_EQ(read_le32(data, 1), 0x10fffe01u);
    CHECK_EQ(read_be16(data, 2), 0xfeffu);
    CHECK_THROWS(read_le64(data, 0));
}

TEST(error_chain_kinds_and_context) {
    try {
        with_context("outer", [] { with_context("middle", [] { bail(ErrorKind::LicenseRequired, "root"); }); });
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("outer: middle: root"));
        CHECK_EQ(error.message(), std::string("outer"));
        CHECK_EQ(error.root(), std::string("root"));
        CHECK(error.is(ErrorKind::LicenseRequired));
        CHECK(error.chain_starts_with("midd"));
        CHECK(!error.is(ErrorKind::Cancelled));
    }
    Error io = Error::io("open x", ENOSPC);
    CHECK(io.is(ErrorKind::Io));
    CHECK_EQ(io.os_error(), ENOSPC);
    CHECK(str::contains(io.full(), "(os error"));
    try {
        with_context("wrapped", [] { throw std::runtime_error("plain"); });
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("wrapped: plain"));
    }
}

TEST(operation_scope_cancel_and_progress) {
    CHECK(!op::is_active());
    op::check();
    std::vector<std::string> stages;
    op::Operation operation([&](const op::Progress& p) { stages.push_back(op::stage_name(p.stage)); });
    bool hook_ran = false;
    operation.run([&] {
        CHECK(op::is_active());
        op::stage(op::Stage::Metadata);
        op::progress(op::Stage::Downloading, 5, 10);
        auto token = op::current()->shared() ? 0 : 0;
        (void)token;
        op::publish([&] { CHECK(!op::is_active()); });
        CHECK(op::is_active());
    });
    CHECK(!op::is_active());
    CHECK(stages.size() == 3);
    CHECK_EQ(stages[0], std::string("Metadata"));
    CHECK_EQ(stages[2], std::string("Publishing"));
    op::Operation cancellable;
    cancellable.add_cancel_hook([&] { hook_ran = true; });
    cancellable.cancel();
    CHECK(hook_ran);
    CHECK_THROWS(cancellable.run([] {}));
    try {
        cancellable.check();
    } catch (const Error& error) {
        CHECK(op::is_cancellation(error));
        CHECK_EQ(error.full(), std::string("operation cancelled"));
    }
    // sleep returns early on cancellation.
    op::Operation sleeper;
    auto started = timeutil::monotonic_millis();
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        sleeper.cancel();
    });
    sleeper.shared();  // keep alive
    try {
        sleeper.run([] { op::sleep(std::chrono::milliseconds(5000)); });
    } catch (...) {
    }
    canceller.join();
    CHECK(timeutil::monotonic_millis() - started < 2000);
}

TEST(fs_temp_files_and_noreplace_publication) {
    std::string dir = test::temp_dir();
    std::string target = fs::join(dir, "out.bin");
    {
        auto temp = fs::TempFile::create_in(dir);
        temp.file().write_all(reinterpret_cast<const uint8_t*>("abc"), 3);
        temp.persist_noclobber(target);
    }
    CHECK(fs::read_text(target) == "abc");
    {
        auto temp = fs::TempFile::create_in(dir);
        try {
            temp.persist_noclobber(target);
            CHECK(false);
        } catch (const Error& error) {
            CHECK_EQ(error.os_error(), EEXIST);
        }
    }
    CHECK(fs::list_dir(dir).size() == 1);  // failed temp removed
    fs::write_atomic(target, to_bytes("xyz"));
    CHECK(fs::read_text(target) == "xyz");
    CHECK_EQ(fs::parent("/a/b/c.ipa"), std::string("/a/b"));
    CHECK_EQ(fs::file_name("/a/b/c.ipa"), std::string("c.ipa"));
    CHECK_EQ(fs::with_extension("/a/b/c.ipa", "decrypted.ipa"), std::string("/a/b/c.decrypted.ipa"));
    CHECK_EQ(fs::extension("x/y.tar.gz"), std::string("gz"));
    fs::create_dir_all(fs::join(dir, "p/q/r"));
    CHECK(fs::metadata(fs::join(dir, "p/q/r"))->is_dir());
    CHECK(!fs::metadata(fs::join(dir, "missing")).has_value());
    {
        auto sub = fs::TempDir::create_in(dir);
        fs::write_file(fs::join(sub.path(), "f"), to_bytes("1"));
    }
    CHECK(fs::list_dir(dir).size() == 2);
}

TEST(timeutil_formats) {
    auto t = timeutil::parse_rfc3339("2026-12-17T09:36:14.320110819+08:00");
    CHECK(t.has_value());
    CHECK_EQ(t->seconds, int64_t(1797471374));
    CHECK_EQ(t->nanos, 320110819);
    CHECK_EQ(timeutil::format_rfc3339(*t, 9), std::string("2026-12-17T01:36:14.320110819Z"));
    CHECK_EQ(timeutil::format_rfc3339(*t, 9, 480), std::string("2026-12-17T09:36:14.320110819+08:00"));
    CHECK_EQ(timeutil::parse_http_date("Sun, 06 Nov 1994 08:49:37 GMT").value_or(0), int64_t(784111777));
    CHECK_EQ(timeutil::parse_http_date("Sunday, 06-Nov-94 08:49:37 GMT").value_or(0), int64_t(784111777));
    CHECK_EQ(timeutil::parse_http_date("Sun Nov  6 08:49:37 1994").value_or(0), int64_t(784111777));
    CHECK_EQ(timeutil::format_http_date(784111777), std::string("Sun, 06 Nov 1994 08:49:37 GMT"));
    CHECK(!timeutil::parse_http_date("garbage").has_value());
}

TEST(http_helpers) {
    http::Headers headers;
    headers.add("Set-Cookie", "a=1");
    headers.add("set-cookie", "b=2");
    headers.set("Content-Type", "x");
    CHECK(headers.get_all("SET-COOKIE").size() == 2);
    CHECK(headers.get("content-type") == std::optional<std::string>("x"));
    headers.remove("Set-Cookie");
    CHECK(!headers.contains("set-cookie"));
    auto range = http::parse_content_range("bytes 0-0/14189330432");
    CHECK_EQ(range.total, uint64_t(14189330432ULL));
    CHECK_THROWS(http::parse_content_range("bytes 5-4/10"));
    CHECK_THROWS(http::parse_content_range("items 0-1/10"));
}

TEST(config_hardware_identity) {
    set_config(EngineConfig{.state_dir = "/tmp/s", .cache_dir = "/tmp/c", .hardware_mac = "02:11:22:33:44:55"});
    CHECK_EQ(hardware_guid(), std::string("021122334455"));
    set_config(EngineConfig{.hardware_mac = "01:11:22:33:44:55"});
    CHECK_THROWS(hardware_mac_address());
    set_config(EngineConfig{.hardware_mac = "zz"});
    CHECK_THROWS(hardware_mac_address());
}

TEST(unicorn_arm64_runs_code_and_hooks) {
    auto version = emu::api_version();
    CHECK_EQ(version.first, 2u);
    auto engine = emu::Engine::arm64();
    // add x0, x0, x1 ; add x0, x0, #1 ; nop
    Bytes code = {0x00, 0x00, 0x01, 0x8b, 0x00, 0x04, 0x00, 0x91, 0x1f, 0x20, 0x03, 0xd5};
    engine->mem_map(0x10000, 0x1000);
    engine->mem_write(0x10000, code);
    engine->reg_write(emu::REG_X0, 40);
    engine->reg_write(emu::REG_X1, 1);
    int hits = 0;
    engine->add_code_hook(0x10000, 0x10008, [&](const emu::HookContext&, uint64_t, uint32_t size) {
        CHECK_EQ(size, 4u);
        ++hits;
    });
    engine->start_bounded(0x10000, 0x1000c, std::chrono::milliseconds(2000), 0);
    CHECK_EQ(engine->reg_read(emu::REG_X0), uint64_t(42));
    CHECK_EQ(hits, 3);
    CHECK_THROWS(engine->reg_read(emu::REG_V0));
    auto v0 = engine->reg_read_128(emu::REG_V0);
    CHECK(v0.size() == 16);
}

TEST(unicorn_hook_exceptions_and_timeouts_propagate) {
    auto engine = emu::Engine::arm64();
    // b . (infinite loop)
    Bytes loop = {0x00, 0x00, 0x00, 0x14};
    engine->mem_map(0x20000, 0x1000);
    engine->mem_write(0x20000, loop);
    try {
        engine->start_bounded(0x20000, 0x20004, std::chrono::milliseconds(100), 0);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(str::contains(error.full(), "Unicorn emulation timed out"));
    }
    uint64_t id = engine->add_code_hook(1, 0, [](const emu::HookContext&, uint64_t, uint32_t) {
        bail("shim failed");
    });
    try {
        engine->start_bounded(0x20000, 0x20004, std::chrono::milliseconds(2000), 0);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("shim failed"));
    }
    engine->remove_hook(id);
    // Cancellation stops emulation promptly.
    op::Operation operation;
    std::thread canceller([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        operation.cancel();
    });
    try {
        operation.run([&] { engine->start_bounded(0x20000, 0x20004, std::chrono::milliseconds(20000), 0); });
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::Cancelled));
    }
    canceller.join();
}

TEST(unicorn_fault_hook_maps_on_demand_and_guard_rejects) {
    auto engine = emu::Engine::arm64();
    // ldr x0, [x1] ; nop
    Bytes code = {0x20, 0x00, 0x40, 0xf9, 0x1f, 0x20, 0x03, 0xd5};
    engine->mem_map(0x30000, 0x1000);
    engine->mem_write(0x30000, code);
    engine->reg_write(emu::REG_X1, 0x50000);
    engine->add_memory_fault_hook([](const emu::HookContext& context, uint64_t address, uint32_t) {
        uint64_t page = address & ~uint64_t(0xfff);
        context.mem_map(page, 0x1000);
        Bytes value(8, 0);
        value[0] = 0x7b;
        context.mem_write(page, value);
        return true;
    });
    engine->start_bounded(0x30000, 0x30008, std::chrono::milliseconds(2000), 0);
    CHECK_EQ(engine->reg_read(emu::REG_X0), uint64_t(0x7b));

    auto guarded = emu::Engine::arm64();
    guarded->mem_map(0x30000, 0x1000);
    guarded->mem_write(0x30000, code);
    guarded->mem_map(0x60000, 0x1000);
    guarded->reg_write(emu::REG_X1, 0x60000);
    guarded->guard_memory([](uint64_t address, uint64_t) {
        if (address >= 0x60000 && address < 0x61000) bail("guest access outside its sandbox");
    });
    CHECK_THROWS(guarded->mem_read(0x60000, 4));
    try {
        guarded->start_bounded(0x30000, 0x30008, std::chrono::milliseconds(2000), 0);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), std::string("guest access outside its sandbox"));
    }
}

TEST(unicorn_x86_64_runs_code) {
    auto engine = emu::Engine::x86_64();
    // lea rax, [rdi + rsi] ; nop
    Bytes code = {0x48, 0x8d, 0x04, 0x37, 0x90};
    engine->mem_map(0x40000, 0x1000);
    engine->mem_write(0x40000, code);
    engine->reg_write(emu::x86_reg::RDI, 7);
    engine->reg_write(emu::x86_reg::RSI, 35);
    engine->start_bounded(0x40000, 0x40005, std::chrono::milliseconds(2000), 0);
    CHECK_EQ(engine->reg_read(emu::x86_reg::RAX), uint64_t(42));
}

TEST(curl_client_fetches_public_endpoint_when_enabled) {
    const char* enabled = std::getenv("IPA_NETWORK_TESTS");
    if (!enabled || std::string(enabled) != "1") return;
    host::ensure_curl_client();
    auto request = http::Request::get("https://init.itunes.apple.com/bag.xml?ix=6&guid=021122334455");
    request.headers.set("Accept", "application/xml");
    request.follow_redirects = false;
    auto response = http::send(request, 4 << 20);
    CHECK_EQ(response.status, 200);
    CHECK(response.body.size() > 100);
    auto range_request = http::Request::get(
        "https://updates.cdn-apple.com/2026FallFCS/59241290-5d51-4ca8-9df4-31624b9a4eac/UniversalMac_27.0.1_26A434_Restore.ipsw");
    range_request.decompress = false;
    range_request.headers.set("Range", "bytes=0-3");
    auto stream = http::open(range_request);
    CHECK_EQ(stream->status, 206);
    Bytes head = stream->read_to_end(16);
    CHECK(head.size() == 4);
    CHECK(head[0] == 'P' && head[1] == 'K');
}

TEST(fmt_matches_format_specs_and_edge_cases) {
    CHECK_EQ(ipa::fmt("plain"), std::string("plain"));
    CHECK_EQ(ipa::fmt("{{escaped}} {}", 42), std::string("{escaped} 42"));
    CHECK_EQ(ipa::fmt("{:#x} {:#X} {:02x} {:08X}", 0xabu, 0xabu, 5u, 0x1234u),
             std::string("0xab 0XAB 05 00001234"));
    CHECK_EQ(ipa::fmt("{:04d} {:4d} {}", -7, 7, INT64_MIN),
             std::string("-007    7 -9223372036854775808"));
    CHECK_EQ(ipa::fmt("{}", UINT64_MAX), std::string("18446744073709551615"));
    CHECK_EQ(ipa::fmt("{:.1f} {:.2f} {} {} {}", 1.25, -3.5, true, 'Z', static_cast<const char*>(nullptr)),
             std::string("1.2 -3.50 true Z (null)"));

    auto d1 = ipa::decompose_double(1234.5);
    CHECK_EQ(std::string(d1.digits, d1.count), std::string("12345"));
    CHECK_EQ(d1.exponent, 3);
    auto d2 = ipa::decompose_double(0.000125);
    CHECK_EQ(std::string(d2.digits, d2.count), std::string("125"));
    CHECK_EQ(d2.exponent, -4);
    auto d3 = ipa::decompose_double(1e-308);
    CHECK_EQ(std::string(d3.digits, d3.count), std::string("1"));
    CHECK_EQ(d3.exponent, -308);
    auto d4 = ipa::decompose_double(5e-324);
    CHECK_EQ(std::string(d4.digits, d4.count), std::string("5"));
    CHECK_EQ(d4.exponent, -324);
}

TEST(operation_cancel_hook_runs_exactly_once_under_concurrency) {
    for (int round = 0; round < 64; ++round) {
        op::Operation operation;
        std::atomic<int> calls{0};
        std::atomic<bool> start{false};
        std::thread canceller([&] {
            while (!start.load(std::memory_order_acquire)) {}
            operation.cancel();
        });
        operation.run([&] {
            start.store(true, std::memory_order_release);
            uint64_t token = operation.add_cancel_hook([&] { calls.fetch_add(1, std::memory_order_relaxed); });
            operation.remove_cancel_hook(token);
        });
        canceller.join();
        CHECK(calls.load() <= 1);

        // Registering after cancel() must invoke the hook exactly once.
        std::atomic<int> late_calls{0};
        uint64_t late_token = operation.add_cancel_hook([&] { late_calls.fetch_add(1, std::memory_order_relaxed); });
        operation.remove_cancel_hook(late_token);
        CHECK_EQ(late_calls.load(), 1);
    }
}

TEST(strings_icontains_ascii) {
    CHECK(str::icontains("Hello World", ""));
    CHECK(str::icontains("Hello World", "hElLo"));
    CHECK(str::icontains("Hello World", "WORLD"));
    CHECK(!str::icontains("Hi", "High"));
    CHECK(!str::icontains("Hello World", "earth"));
}
