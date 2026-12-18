// HTTP range reader, pinned restore members and the ADI remote-ZIP reader.

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "assets/adi_remote.h"
#include "assets/sap_archive.h"
#include "assets/sap_remote.h"
#include "core/compress.h"
#include "core/config.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/io.h"
#include "core/operation.h"
#include "core/zip.h"
#include "platform/host/host_platform.h"
#include "tests/assets/local_server.h"
#include "tests/assets/vectors.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::assets::detail;
using ipa::test::assets::LocalServer;
using ipa::test::assets::parse_range;
using ipa::test::assets::range_reply;

namespace {

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

std::string pattern(size_t size) {
    std::string out(size, 0);
    for (size_t i = 0; i < size; ++i) out[i] = char('a' + (i * 7 + i / 251) % 26);
    return out;
}

std::string partial(uint64_t start, uint64_t end, uint64_t total, std::string_view body) {
    return std::format(
        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\nContent-Length: {}\r\n"
        "Connection: close\r\n\r\n{}",
        start, end, total, body.size(), body);
}

struct ZipMember {
    std::string name;
    Bytes data;
    uint16_t method;
};

Bytes build_zip(const std::vector<ZipMember>& members) {
    std::string path = ipa::test::temp_dir() + "/archive.zip";
    {
        fs::File file = fs::File::create(path);
        zip::Writer writer(file);
        for (const ZipMember& member : members) {
            zip::FileOptions options;
            options.method = member.method;
            writer.start_file(member.name, options);
            writer.write(member.data);
        }
        writer.finish();
    }
    return fs::read_file(path);
}

// Stored-only archive whose central directory and end records use ZIP64.
Bytes build_zip64(const std::vector<ZipMember>& members) {
    Bytes out, central;
    for (const ZipMember& member : members) {
        const uint64_t local_offset = out.size();
        const uint32_t crc = compress::crc32(member.data);
        put_le32(out, 0x04034b50);
        put_le16(out, 45);
        put_le16(out, 0);
        put_le16(out, 0);  // stored
        put_le32(out, 0);
        put_le32(out, crc);
        put_le32(out, uint32_t(member.data.size()));
        put_le32(out, uint32_t(member.data.size()));
        put_le16(out, uint16_t(member.name.size()));
        put_le16(out, 0);
        append(out, member.name);
        append(out, member.data);

        put_le32(central, 0x02014b50);
        put_le16(central, 45);
        put_le16(central, 45);
        put_le16(central, 0);
        put_le16(central, 0);
        put_le32(central, 0);
        put_le32(central, crc);
        put_le32(central, 0xffffffff);
        put_le32(central, 0xffffffff);
        put_le16(central, uint16_t(member.name.size()));
        put_le16(central, 4 + 28 + 4);  // unrelated field + ZIP64 field + trailing bytes
        put_le16(central, 0);
        put_le16(central, 0);
        put_le16(central, 0);
        put_le32(central, 0);
        put_le32(central, 0xffffffff);
        append(central, member.name);
        put_le16(central, 0x5455);  // extended timestamp, skipped
        put_le16(central, 0);
        put_le16(central, 0x0001);
        put_le16(central, 24);
        put_le64(central, member.data.size());
        put_le64(central, member.data.size());
        put_le64(central, local_offset);
        put_le32(central, 0xdeadbeef);  // trailing extra bytes are ignored
    }
    const uint64_t central_offset = out.size();
    append(out, central);
    const uint64_t eocd64_offset = out.size();
    put_le32(out, 0x06064b50);
    put_le64(out, 44);
    put_le16(out, 45);
    put_le16(out, 45);
    put_le32(out, 0);
    put_le32(out, 0);
    put_le64(out, members.size());
    put_le64(out, members.size());
    put_le64(out, central.size());
    put_le64(out, central_offset);
    put_le32(out, 0x07064b50);
    put_le32(out, 0);
    put_le64(out, eocd64_offset);
    put_le32(out, 1);
    put_le32(out, 0x06054b50);
    put_le16(out, 0);
    put_le16(out, 0);
    put_le16(out, 0xffff);
    put_le16(out, 0xffff);
    put_le32(out, 0xffffffff);
    put_le32(out, 0xffffffff);
    put_le16(out, 0);
    return out;
}

const char* const kCoreAdiMember = "lib/x86_64/libCoreADI.so";
const char* const kStoreServicesMember = "lib/x86_64/libstoreservicescore.so";

}  // namespace

TEST(remote_file_probes_and_retries_short_ranges) {
    ipa::host::ensure_curl_client();
    const std::string image = pattern(20000);
    std::vector<std::string> ranges;
    std::mutex mutex;
    LocalServer server(4, [&](const std::string& head, int) {
        uint64_t start = 0, end = 0;
        CHECK(parse_range(head, start, end));
        CHECK(head.find("accept-encoding: identity\r\n") != std::string::npos);
        {
            std::lock_guard lock(mutex);
            ranges.push_back(std::format("{}-{}", start, end));
        }
        if (start == 0 && end == 0) return partial(0, 0, image.size(), "a");
        if (start == 2) {
            // Declares the full range but closes after 5000 bytes.
            std::string body = image.substr(2, 5000);
            return std::format(
                "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/{}\r\n"
                "Content-Length: {}\r\nConnection: close\r\n\r\n{}",
                start, end, image.size(), end - start + 1, body);
        }
        return range_reply(head, image);
    });
    auto remote = RemoteFile::open(server.url("/image"));
    CHECK_EQ(remote->size(), uint64_t(20000));
    Bytes large = remote->read_bytes_at(2, 10000);
    CHECK_EQ(to_string(large), image.substr(2, 10000));
    // Small reads fill one aligned window and are then served from memory.
    CHECK_EQ(to_string(remote->read_bytes_at(19990, 10)), image.substr(19990));
    CHECK_EQ(to_string(remote->read_bytes_at(100, 4)), image.substr(100, 4));
    server.join();
    CHECK_EQ(ranges.size(), size_t(4));
    CHECK_EQ(ranges[0], std::string("0-0"));
    CHECK_EQ(ranges[1], std::string("2-10001"));
    CHECK_EQ(ranges[2], std::string("5002-10001"));
    CHECK_EQ(ranges[3], std::string("0-19999"));
    CHECK_EQ(remote->request_count(), uint64_t(4));
}

TEST(remote_file_rejects_servers_without_ranges_and_wrong_ranges) {
    ipa::host::ensure_curl_client();
    {
        LocalServer server(1, [](const std::string&, int) {
            return std::string(
                "HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\nabcdefgh");
        });
        CHECK_EQ(error_text([&] { RemoteFile::open(server.url("/image")); }),
                 std::string("open remote image: server returned HTTP 200 OK without byte-range "
                             "support"));
    }
    {
        LocalServer server(1, [](const std::string&, int) { return partial(1, 1, 8, "b"); });
        CHECK_EQ(error_text([&] { RemoteFile::open(server.url("/image")); }),
                 std::string("open remote image: server returned unexpected byte range 1-1"));
    }
    {
        const std::string image = pattern(20000);
        LocalServer server(2, [&](const std::string& head, int) {
            uint64_t start = 0, end = 0;
            parse_range(head, start, end);
            if (start == 0 && end == 0) return partial(0, 0, image.size(), "a");
            return partial(start + 1, end, image.size(), image.substr(start + 1, end - start));
        });
        auto remote = RemoteFile::open(server.url("/image"));
        CHECK_EQ(error_text([&] { remote->read_bytes_at(0, 9000); }),
                 std::string("read remote image range: server returned bytes 1-8999/20000, "
                             "expected 0-8999/20000"));
    }
}

TEST(remote_file_cancel_interrupts_stalled_body) {
    ipa::host::ensure_curl_client();
    std::atomic<bool> ready{false};
    std::atomic<bool> release{false};
    LocalServer server(2, [&](const std::string& head, int fd) {
        uint64_t start = 0, end = 0;
        parse_range(head, start, end);
        if (start == 0 && end == 0) return partial(0, 0, 100000, "a");
        std::string reply = std::format(
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes {}-{}/100000\r\n"
            "Content-Length: {}\r\nConnection: close\r\n\r\nab",
            start, end, end - start + 1);
        (void)::write(fd, reply.data(), reply.size());
        ready = true;
        for (int i = 0; i < 500 && !release; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return std::string();
    });
    op::Operation operation;
    std::thread cancel([&] {
        for (int i = 0; i < 300 && !ready; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        operation.cancel();
    });
    auto started = std::chrono::steady_clock::now();
    bool cancelled = false;
    try {
        operation.run([&] {
            auto remote = RemoteFile::open(server.url("/restore"));
            remote->read_bytes_at(0, 50000);
        });
    } catch (const Error& error) {
        cancelled = op::is_cancellation(error);
    }
    CHECK(cancelled);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    release = true;
    cancel.join();
}

TEST(restore_url_and_pinned_members_match_rust) {
    CHECK_EQ(std::string(kRestoreUrl),
             std::string("https://updates.cdn-apple.com/2026FallFCS/"
                         "59241290-5d51-4ca8-9df4-31624b9a4eac/"
                         "UniversalMac_27.0.1_26A434_Restore.ipsw"));
    CHECK_EQ(std::string(kFileSystemImage.name), std::string("043-70867-640.dmg.aea"));
    CHECK_EQ(kFileSystemImage.size, uint64_t(11274289152ULL));
    CHECK_EQ(std::string(kSystemOsImage.name), std::string("043-70701-651.dmg.aea"));
    CHECK_EQ(kSystemOsImage.size, uint64_t(2415919104ULL));
}

TEST(pinned_entry_accepts_exact_stored_member_and_rejects_changed_size) {
    Bytes bytes = build_zip({{"image.aea", to_bytes(std::string_view("abcd")), zip::kStored},
                             {"deflated.aea", Bytes(1000, 'x'), zip::kDeflated}});
    zip::Archive archive(std::make_shared<MemoryRandomAccess>(bytes));
    ArchiveEntry entry = pinned_entry(archive, EntrySpec{"image.aea", 4});
    CHECK(entry.offset > 0);
    CHECK_EQ(entry.size, uint64_t(4));
    CHECK_EQ(to_string(BytesView(bytes).subspan(size_t(entry.offset), 4)), std::string("abcd"));
    CHECK_EQ(error_text([&] { pinned_entry(archive, EntrySpec{"image.aea", 5}); }),
             std::string("restore member image.aea does not match the pinned image"));
    CHECK_EQ(error_text([&] { pinned_entry(archive, EntrySpec{"missing", 4}); }),
             std::string("restore image does not contain missing: specified file not found in "
                         "archive"));
    CHECK_EQ(error_text([&] { pinned_entry(archive, EntrySpec{"deflated.aea", 1000}); }),
             std::string("restore member deflated.aea does not match the pinned image"));
    CHECK(error_text([&] { PinnedRestore::open_source(std::make_shared<MemoryRandomAccess>(bytes)); })
              .starts_with("restore image does not contain 043-70867-640.dmg.aea"));
}

TEST(adi_remote_zip_reads_members_with_ranges) {
    ipa::host::ensure_curl_client();
    Bytes core = ipa::test::assets::make_vector("binary_mixed");
    Bytes services = ipa::test::assets::make_vector("text_large");
    std::vector<ZipMember> members = {
        {"AndroidManifest.xml", Bytes(3000, 'm'), zip::kDeflated},
        {kCoreAdiMember, core, zip::kDeflated},
        {"lib/arm64-v8a/libCoreADI.so", Bytes(5000, 'z'), zip::kDeflated},
        {kStoreServicesMember, services, zip::kStored},
    };
    for (bool zip64 : {false, true}) {
        if (zip64) members[1].method = zip::kStored;
        const std::string apk = to_string(zip64 ? build_zip64(members) : build_zip(members));
        std::atomic<size_t> requests{0};
        LocalServer server(32, [&](const std::string& head, int) {
            ++requests;
            return range_reply(head, apk);
        });
        const uint64_t before = fetched_bytes();
        auto entries = read_remote_zip_entries(server.url("/applemusic.apk"), 16 << 20);
        CHECK_EQ(entries.size(), size_t(2));
        CHECK(entries[kCoreAdiMember] == core);
        CHECK(entries[kStoreServicesMember] == services);
        // probe, tail, [locator, eocd64], central directory, 2x (local header, data)
        CHECK_EQ(requests.load(), size_t(zip64 ? 9 : 7));
        CHECK(fetched_bytes() - before < apk.size() + 70000);
        CHECK_EQ(error_text([&] { read_remote_zip_entries(server.url("/applemusic.apk"), 1000); }),
                 std::format("{} exceeds size limit ({} bytes)", kCoreAdiMember, core.size()));
    }
}

TEST(adi_remote_zip_reports_missing_members_and_bad_servers) {
    ipa::host::ensure_curl_client();
    const std::string apk = to_string(
        build_zip({{kCoreAdiMember, Bytes(100, 1), zip::kStored}}));
    {
        LocalServer server(8, [&](const std::string& head, int) { return range_reply(head, apk); });
        CHECK_EQ(error_text([&] { read_remote_zip_entries(server.url("/a.apk"), 16 << 20); }),
                 std::format("remote ZIP archive is missing {}", kStoreServicesMember));
    }
    {
        LocalServer server(1, [&](const std::string&, int) {
            return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(apk.size()) +
                   "\r\nConnection: close\r\n\r\n" + apk;
        });
        CHECK_EQ(error_text([&] { read_remote_zip_entries(server.url("/a.apk"), 16 << 20); }),
                 std::string("expected partial content response, got HTTP 200 OK"));
    }
}

TEST(adi_full_archive_fallback_extracts_members) {
    ipa::host::ensure_curl_client();
    EngineConfig config;
    config.state_dir = ipa::test::temp_dir();
    config.cache_dir = ipa::test::temp_dir();
    config.hardware_mac = "AABBCCDDEEFF";
    config.passphrase = "0123456789abcdef0123";
    set_config(config);
    Bytes core = ipa::test::assets::make_vector("binary_mixed");
    Bytes services = ipa::test::assets::make_vector("text_small");
    const std::string apk = to_string(build_zip({{kStoreServicesMember, services, zip::kDeflated},
                                                 {kCoreAdiMember, core, zip::kDeflated}}));
    {
        LocalServer server(1, [&](const std::string&, int) {
            return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(apk.size()) +
                   "\r\nConnection: close\r\n\r\n" + apk;
        });
        auto entries = download_full_archive(server.url("/a.apk"));
        CHECK(entries[kCoreAdiMember] == core);
        CHECK(entries[kStoreServicesMember] == services);
    }
    {
        LocalServer server(1, [&](const std::string&, int) {
            return std::string("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        });
        CHECK_EQ(error_text([&] { download_full_archive(server.url("/a.apk")); }),
                 std::string("Apple ADI archive download returned HTTP 404 Not Found"));
    }
    {
        const std::string partial_apk = to_string(
            build_zip({{kCoreAdiMember, core, zip::kDeflated}}));
        LocalServer server(1, [&](const std::string&, int) {
            return "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(partial_apk.size()) +
                   "\r\nConnection: close\r\n\r\n" + partial_apk;
        });
        CHECK_EQ(error_text([&] { download_full_archive(server.url("/a.apk")); }),
                 std::format("Apple ADI archive missing {}: specified file not found in archive",
                             kStoreServicesMember));
    }
}
