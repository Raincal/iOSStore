// Port of download_file.rs and download_file_resume.rs tests (loopback server + curl).
#include <sys/stat.h>

#include <condition_variable>
#include <thread>

#include "core/operation.h"
#include "platform/host/host_platform.h"
#include "store/download_file.h"
#include "tests/assets/local_server.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;
using ipa::test::assets::LocalServer;

namespace {

struct CurlScope {
    CurlScope() { http::set_client(host::make_curl_client()); }
    ~CurlScope() { http::set_client(nullptr); }
};

// One-shot server replying with `reply`; captures the (lowercased) request head.
struct OneShot {
    explicit OneShot(std::string reply)
        : captured(std::make_shared<std::string>()),
          server(1, [reply = std::move(reply), captured = captured](const std::string& head, int) {
              *captured = head;
              return reply;
          }) {}
    std::string url() const { return server.url("/app.ipa"); }
    std::shared_ptr<std::string> captured;
    LocalServer server;
};

bool fails(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error&) {
        return true;
    }
    return false;
}

std::string partial_path() { return fs::join(test::temp_dir(), "app.tmp"); }

}  // namespace

TEST(download_application_transfer_cancels_a_stalled_body_and_keeps_received_bytes) {
    CurlScope curl;
    std::mutex mutex;
    std::condition_variable closed;
    bool done = false;
    LocalServer server(1, [&](const std::string&, int fd) {
        std::string head = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nETag: \"fixture\"\r\n\r\npart";
        (void)::write(fd, head.data(), head.size());
        std::unique_lock lock(mutex);
        closed.wait_for(lock, std::chrono::seconds(5), [&] { return done; });
        return std::string();
    });
    std::string url = server.url("/app.ipa");
    auto received = std::make_shared<std::atomic<bool>>(false);
    auto operation = std::make_shared<op::Operation>([received](const op::Progress& progress) {
        if (progress.completed >= 4) *received = true;
    });
    auto scoped = operation->with_transfer_identity("fixture-account-and-app");
    std::thread cancel([&] {
        for (int i = 0; i < 300 && !*received; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        operation->cancel();
    });
    std::string package = fs::join(test::temp_dir(), "app.partial");
    auto started = std::chrono::steady_clock::now();
    try {
        scoped->run([&] { download_file(url, package); });
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::Cancelled));
    }
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    CHECK_EQ(read_text(package), "part");
    CHECK(load_resume_checkpoint(package, resume_identity("fixture-account-and-app", url)).has_value());
    {
        std::lock_guard lock(mutex);
        done = true;
    }
    closed.notify_all();
    cancel.join();
    server.join();
}

TEST(download_scoped_transfer_resumes_only_verified_bytes_and_restarts_changed_account_or_bytes) {
    CurlScope curl;
    std::atomic<int> failures{0};
    LocalServer server(4, [&, index = 0](const std::string& head, int) mutable {
        const char* replies[] = {
            "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nETag: \"a\"\r\nConnection: close\r\n\r\nabcd",
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4-9/10\r\nContent-Length: 6\r\nETag: \"a\"\r\nConnection: close\r\n\r\nefghij",
            "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nETag: \"b\"\r\nConnection: close\r\n\r\n0123456789",
            "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nETag: \"c\"\r\nConnection: close\r\n\r\nABCDEFGHIJ",
        };
        if (head.find(index == 1 ? "range: bytes=4-\r\n" : "range: bytes=0-\r\n") == std::string::npos) failures++;
        if ((head.find("if-range: \"a\"\r\n") != std::string::npos) != (index == 1)) failures++;
        return std::string(replies[index++]);
    });
    std::string url = server.url("/app.ipa");
    std::string package = fs::join(test::temp_dir(), "app.partial");
    auto original = op::Operation().with_transfer_identity("account-app-version");
    CHECK(fails([&] { original->run([&] { download_file(url, package); }); }));
    CHECK_EQ(read_text(package), "abcd");
    CHECK_EQ(original->run([&] { return download_file(url, package); }), uint64_t(10));
    CHECK_EQ(read_text(package), "abcdefghij");
    write_text(package, "tampered!!");
    original->run([&] { download_file(url, package); });
    CHECK_EQ(read_text(package), "0123456789");
    op::Operation().with_transfer_identity("other-account-app-version")->run([&] { download_file(url, package); });
    CHECK_EQ(read_text(package), "ABCDEFGHIJ");
    server.join();
    CHECK_EQ(failures.load(), 0);
}

TEST(download_scoped_transfer_rejects_changed_validator_or_total_before_writing_partial_bytes) {
    CurlScope curl;
    for (const char* reply :
         {"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4-9/10\r\nContent-Length: 6\r\nETag: \"changed\"\r\nConnection: close\r\n\r\nWRONG!",
          "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4-10/11\r\nContent-Length: 7\r\nETag: \"original\"\r\nConnection: close\r\n\r\nWRONG!!",
          "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */4\r\nContent-Length: 0\r\nETag: \"original\"\r\nConnection: close\r\n\r\n"}) {
        OneShot server(reply);
        std::string package = fs::join(test::temp_dir(), "partial");
        write_text(package, "abcd");
        crypto::Sha256 hash;
        hash.update(reinterpret_cast<const uint8_t*>("abcd"), 4);
        save_resume_checkpoint(package, resume_identity("fixture", server.url()), std::string("\"original\""), 4, 10, hash);
        CHECK(fails([&] { op::Operation().with_transfer_identity("fixture")->run([&] { download_file(server.url(), package); }); }));
        CHECK_EQ(read_text(package), "abcd");
        CHECK(!fs::exists(resume_checkpoint_path(package)));
        server.server.join();
        CHECK(server.captured->find("if-range: \"original\"") != std::string::npos);
    }
}

TEST(download_application_range_validation_preserves_partial_files_and_can_resume) {
    CurlScope curl;
    struct Case {
        const char* reply;
        const char* expected;
        bool succeeds;
    };
    for (const Case& item : {
             Case{"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 7-14/15\r\nContent-Length: 8\r\nConnection: close\r\n\r\ndownload",
                  "partialdownload", true},
             Case{"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-7/15\r\nContent-Length: 8\r\nConnection: close\r\n\r\ndownload",
                  "partial", false},
             Case{"HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */7\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                  "partial", true},
         }) {
        OneShot server(item.reply);
        std::string package = partial_path();
        write_text(package, "partial");
        CHECK_EQ(!fails([&] { op::Operation().run([&] { download_file(server.url(), package); }); }), item.succeeds);
        CHECK_EQ(read_text(package), item.expected);
        server.server.join();
    }
}

TEST(download_transfer_reuses_session_cookie_from_store_request) {
    CurlScope curl;
    std::atomic<int> failures{0};
    LocalServer server(2, [&, index = 0](const std::string& head, int) mutable {
        if (index++ == 0) {
            if (!head.starts_with("get /store ")) failures++;
            return std::string(
                "HTTP/1.1 200 OK\r\nSet-Cookie: session=fixture; Path=/\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
        }
        if (!head.starts_with("get /app.ipa ")) failures++;
        if (head.find("cookie: session=fixture\r\n") == std::string::npos) failures++;
        return std::string(
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-2/3\r\nContent-Length: 3\r\nConnection: close\r\n\r\nipa");
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    CHECK_EQ(to_string(transport->send(Request::get(Url::parse(server.url("/store")))).body), "ok");
    std::string package = fs::join(directory, "app.ipa");
    CHECK_EQ(download_file_with_transport(*transport, server.url("/app.ipa"), package), uint64_t(3));
    server.join();
    CHECK_EQ(read_text(package), "ipa");
    CHECK_EQ(failures.load(), 0);
}

TEST(download_authenticated_transfer_streams_package_beyond_store_body_limit) {
    CurlScope curl;
    constexpr size_t kSize = (32u << 20) + 1;
    std::atomic<bool> ranged{false};
    LocalServer server(1, [&](const std::string& head, int) {
        ranged = head.find("range: bytes=0-\r\n") != std::string::npos;
        return std::format(
                   "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-{}/{}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n",
                   kSize - 1, kSize, kSize) +
               std::string(kSize, '\x5a');
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    std::string package = fs::join(directory, "large.ipa");
    CHECK_EQ(download_file_with_transport(*transport, server.url("/large.ipa"), package), uint64_t(kSize));
    server.join();
    CHECK(ranged.load());
    CHECK_EQ_V(fs::metadata(package)->size, uint64_t(kSize));
    Bytes data = fs::read_file(package);
    CHECK_EQ(int(data.front()), 0x5a);
    CHECK_EQ(int(data.back()), 0x5a);
}

TEST(download_resumes_after_valid_range_and_reports_progress) {
    CurlScope curl;
    OneShot server(
        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 7-14/15\r\nContent-Length: 8\r\nConnection: close\r\n\r\ndownload");
    std::string path = partial_path();
    write_text(path, "partial");
    std::vector<std::pair<uint64_t, std::optional<uint64_t>>> updates;
    op::Operation operation([&](const op::Progress& progress) { updates.emplace_back(progress.completed, progress.total); });
    CHECK_EQ(operation.run([&] { return download_file(server.url(), path); }), uint64_t(15));
    CHECK(!updates.empty());
    CHECK_EQ(updates.front().first, uint64_t(7));
    CHECK_EQ(updates.front().second.value_or(0), uint64_t(15));
    CHECK_EQ(updates.back().first, uint64_t(15));
    server.server.join();
    CHECK_EQ(read_text(path), "partialdownload");
    CHECK(server.captured->starts_with("get /app.ipa http/1.1\r\n"));
    CHECK(server.captured->find("range: bytes=7-\r\n") != std::string::npos);
}

TEST(download_ignored_range_restarts_and_matching_416_preserves_complete_file) {
    CurlScope curl;
    std::string path = partial_path();
    write_text(path, "partial");
    {
        OneShot server("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\nnew");
        CHECK_EQ(download_file(server.url(), path), uint64_t(3));
    }
    CHECK_EQ(read_text(path), "new");
    {
        OneShot server("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */3\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        CHECK_EQ(download_file(server.url(), path), uint64_t(3));
    }
    CHECK_EQ(read_text(path), "new");
}

TEST(download_accepts_case_insensitive_content_range_unit_for_resumes) {
    CurlScope curl;
    std::string path = partial_path();
    write_text(path, "partial");
    {
        OneShot server(
            "HTTP/1.1 206 Partial Content\r\nContent-Range: Bytes 7-14/15\r\nContent-Length: 8\r\nConnection: close\r\n\r\ndownload");
        CHECK_EQ(download_file(server.url(), path), uint64_t(15));
    }
    CHECK_EQ(read_text(path), "partialdownload");
    {
        OneShot server("HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: BYTES */15\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        CHECK_EQ(download_file(server.url(), path), uint64_t(15));
    }
    CHECK_EQ(read_text(path), "partialdownload");
}

TEST(download_new_partial_download_limits_mode_and_existing_mode_survives_restart) {
    CurlScope curl;
    std::string path = partial_path();
    {
        OneShot server("HTTP/1.1 200 OK\r\nContent-Length: 3\r\nConnection: close\r\n\r\nnew");
        CHECK_EQ(download_file(server.url(), path), uint64_t(3));
    }
    CHECK_EQ_V(fs::metadata(path)->mode & 022, 0u);
    ::chmod(path.c_str(), 0600);
    {
        OneShot server("HTTP/1.1 200 OK\r\nContent-Length: 8\r\nConnection: close\r\n\r\nreplaced");
        CHECK_EQ(download_file(server.url(), path), uint64_t(8));
    }
    CHECK_EQ(read_text(path), "replaced");
    CHECK_EQ_V(fs::metadata(path)->mode & 0777, 0600u);
}

TEST(download_rejects_invalid_range_without_touching_partial_file) {
    CurlScope curl;
    for (const char* reply :
         {"HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-7/15\r\nContent-Length: 8\r\nConnection: close\r\n\r\ndownload",
          "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 7-14/15\r\nContent-Length: 3\r\nConnection: close\r\n\r\nbad",
          "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */15\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"}) {
        std::string path = partial_path();
        write_text(path, "partial");
        OneShot server(reply);
        CHECK(fails([&] { download_file(server.url(), path); }));
        server.server.join();
        CHECK_EQ(read_text(path), "partial");
    }
}

TEST(download_incomplete_chunked_response_keeps_bytes_for_retry) {
    CurlScope curl;
    OneShot server(
        "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 7-14/15\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n3\r\ndow\r\n0\r\n\r\n");
    std::string path = partial_path();
    write_text(path, "partial");
    CHECK(fails([&] { download_file(server.url(), path); }));
    server.server.join();
    CHECK_EQ(read_text(path), "partialdow");
}

TEST(download_retries_an_interrupted_transfer_from_the_saved_offset) {
    CurlScope curl;
    std::atomic<int> failures{0};
    LocalServer server(2, [&, attempt = 0](const std::string& head, int) mutable {
        if (attempt++ == 0) {
            if (head.find("range: bytes=0-\r\n") == std::string::npos) failures++;
            return std::string("HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\npart");
        }
        if (head.find("range: bytes=4-\r\n") == std::string::npos) failures++;
        return std::string(
            "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 4-9/10\r\nContent-Length: 6\r\nConnection: close\r\n\r\nialipa");
    });
    std::string path = partial_path();
    CHECK(fails([&] { download_file(server.url("/app.ipa"), path); }));
    CHECK_EQ(read_text(path), "part");
    CHECK_EQ(download_file(server.url("/app.ipa"), path), uint64_t(10));
    server.join();
    CHECK_EQ(read_text(path), "partialipa");
    CHECK_EQ(failures.load(), 0);
}

TEST(resume_requires_account_request_url_and_unchanged_bytes) {
    std::string package = fs::join(test::temp_dir(), "app.partial");
    write_text(package, "partial");
    std::string identity = resume_identity("account-app-version-offer", "https://example.invalid/package?token=private");
    CHECK(!load_resume_checkpoint(package, identity));
    crypto::Sha256 hash;
    hash.update(reinterpret_cast<const uint8_t*>("partial"), 7);
    save_resume_checkpoint(package, identity, std::string("\"version-a\""), 7, 10, hash);
    CHECK(load_resume_checkpoint(package, identity).has_value());
    std::string checkpoint = read_text(resume_checkpoint_path(package));
    CHECK(checkpoint.find("private") == std::string::npos);
    CHECK(!load_resume_checkpoint(package, resume_identity("other-account", "https://example.invalid/package?token=private")));
    // A re-signed URL for the same package resumes; a different package does not.
    CHECK(load_resume_checkpoint(package,
                                 resume_identity("account-app-version-offer", "https://example.invalid/package?token=replaced"))
              .has_value());
    CHECK(!load_resume_checkpoint(package,
                                  resume_identity("account-app-version-offer", "https://example.invalid/other?token=private")));
    write_text(package, "changed");
    CHECK(!load_resume_checkpoint(package, identity));
    save_resume_checkpoint(package, identity, std::nullopt, 0, std::nullopt, crypto::Sha256());
    CHECK(!fs::exists(resume_checkpoint_path(package)));
}

TEST(download_ignores_single_char_etag_without_ub) {
    CurlScope curl;
    OneShot server("HTTP/1.1 200 OK\r\nETag: \"\r\nContent-Length: 4\r\nConnection: close\r\n\r\ntest");
    std::string path = partial_path();
    CHECK_EQ(download_file(server.url(), path), uint64_t(4));
    server.server.join();
    CHECK_EQ(read_text(path), "test");
}
