// Port of transport.rs tests (loopback HTTP server + libcurl client).
#include "platform/host/host_platform.h"
#include "store/cookies.h"
#include "store/transport.h"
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

Response response(int status, std::string_view body) { return text_response(status, body); }

bool has_header_line(const std::string& head, const std::string& name) {
    return head.find("\r\n" + name + ": ") != std::string::npos;
}

}  // namespace

TEST(transport_verbose_http_line_omits_url_credentials_and_request_details) {
    Url url = Url::parse("https://user:secret@buy.itunes.apple.com/private/token?password=secret#fragment");
    CHECK_EQ(verbose_http_line("POST", url, "200", 12), "http POST https://buy.itunes.apple.com status=200 elapsed_ms=12");
}

TEST(transport_normalizes_apple_document_envelope_and_decodes_plist) {
    Response res = response(200, "<Document><key>answer</key><string>yes</string></Document>");
    Plist value = res.plist(false);
    CHECK_EQ_V(*value.get("answer")->as_string(), "yes");
}

TEST(transport_normalization_variants) {
    CHECK_EQ(to_string(normalize_plist_body(view(std::string_view("  <DOCUMENT x=1> <dict><key>a</key><string>b</string></dict></Document>")))),
             "<plist version=\"1.0\"><dict><key>a</key><string>b</string></dict></plist>");
    CHECK_EQ(to_string(normalize_plist_body(view(std::string_view("<html><plist version=\"1.0\"><dict/></plist></html>")))),
             "<plist version=\"1.0\"><dict/></plist>");
    CHECK_EQ(to_string(normalize_plist_body(view(std::string_view("<key>a</key><string>b</string>")))),
             "<plist version=\"1.0\"><dict><key>a</key><string>b</string></dict></plist>");
    CHECK(looks_like_plist(view(std::string_view("bplist00"))));
    CHECK(!looks_like_plist(view(std::string_view("<html>nope</html>"))));
    CHECK_EQ(body_snippet(view(std::string_view("<html>\n<b>Too</b>   many\trequests</html>"))), "Too many requests");
    std::string long_text(250, 'x');
    CHECK_EQ(body_snippet(view(long_text)), std::string(200, 'x') + "\xE2\x80\xA6");
}

TEST(transport_authentication_errors_never_echo_response_body) {
    Response res = response(200, "<html>passwordToken=private-secret</html>");
    try {
        res.plist(true);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.full().find("empty or non-plist") != std::string::npos);
        CHECK(error.full().find("private-secret") == std::string::npos);
        CHECK(error.full().find("body length=41") != std::string::npos);
        CHECK(error.full().find("content type=\"\"") != std::string::npos);
    }
}

TEST(transport_authentication_429_with_plist_keeps_server_error) {
    Response res = response(429, R"(<plist version="1.0"><dict><key>failureType</key><string>2034</string></dict></plist>)");
    Plist value = res.plist(true);
    CHECK_EQ_V(*value.get("failureType")->as_string(), "2034");
    try {
        response(429, "slow down").plist(false);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), "rate limited by Apple (HTTP 429): slow down");
    }
}

TEST(transport_redirect_allowlist_excludes_303_and_requires_location_for_authentication) {
    CHECK(is_authentication_redirect(301));
    CHECK(is_authentication_redirect(302));
    CHECK(is_authentication_redirect(307));
    CHECK(is_authentication_redirect(308));
    CHECK(!is_authentication_redirect(303));
    try {
        response(302, "sensitive").plist(true);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.full().find("missing Location") != std::string::npos);
        CHECK(error.full().find("sensitive") == std::string::npos);
    }
}

TEST(transport_raw_response_keeps_status_and_case_insensitive_headers) {
    Response res = response(206, "part");
    res.headers["content-range"] = "bytes 0-3/8";
    CHECK_EQ_V(*res.header("Content-Range"), "bytes 0-3/8");
    CHECK_EQ(to_string(res.body), "part");
}

TEST(transport_encode_store_plist_sorts_keys_recursively) {
    Json value = Json::object({{"z", Json("1")}, {"a", Json::object({{"y", Json(2)}, {"b", Json(true)}})}});
    std::string xml = to_string(encode_store_plist(value));
    CHECK(xml.find("<key>a</key>") < xml.find("<key>z</key>"));
    CHECK(xml.find("<key>b</key>") < xml.find("<key>y</key>"));
}

TEST(transport_preserves_all_set_cookie_headers_for_store_guest) {
    CurlScope curl;
    LocalServer server(1, [](const std::string&, int) {
        return std::string(
            "HTTP/1.1 200 OK\r\nSet-Cookie: one=1; Path=/\r\nSet-Cookie: two=2; Path=/\r\nContent-Length: 2\r\n"
            "Connection: close\r\n\r\nok");
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    Response result = transport->send_store(Request::get(Url::parse(server.url("/cookies"))));
    server.join();
    CHECK_EQ(result.content_length, int64_t(2));
    CHECK_EQ(result.set_cookie_headers.size(), size_t(2));
    CHECK_EQ(result.set_cookie_headers[0], "one=1; Path=/");
    CHECK_EQ(result.set_cookie_headers[1], "two=2; Path=/");
    CHECK_EQ_V(*result.header("set-cookie"), "one=1; Path=/, two=2; Path=/");
    std::string header = transport->cookie_header(Url::parse(server.url("/cookies"))).value_or("");
    CHECK(header.find("one=1") != std::string::npos);
    CHECK(header.find("two=2") != std::string::npos);
}

TEST(transport_chunked_store_response_has_unknown_content_length) {
    CurlScope curl;
    LocalServer server(1, [](const std::string&, int) {
        return std::string(
            "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n2\r\nok\r\n0\r\n\r\n");
    });
    Response result = Transport::create()->send_store(Request::get(Url::parse(server.url("/chunked"))));
    server.join();
    CHECK_EQ(to_string(result.body), "ok");
    CHECK_EQ(result.content_length, int64_t(-1));
}

TEST(transport_cookie_transport_saves_and_replays_cookie_across_redirect) {
    CurlScope curl;
    std::atomic<bool> replayed{false};
    LocalServer server(2, [&](const std::string& head, int) {
        if (head.starts_with("get /start ")) {
            return std::string(
                "HTTP/1.1 302 Found\r\nLocation: /next\r\nSet-Cookie: sid=dummy-value; Max-Age=3600; Path=/\r\n"
                "Content-Length: 0\r\nConnection: close\r\n\r\n");
        }
        replayed = head.starts_with("get /next ") && head.find("\r\ncookie: sid=dummy-value") != std::string::npos;
        return std::string("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    Response result = transport->send(Request::get(Url::parse(server.url("/start"))));
    server.join();
    CHECK_EQ(result.status, 200);
    CHECK_EQ(to_string(result.body), "ok");
    CHECK(replayed.load());
    CHECK_EQ_V(SavedCookies::open(directory).header_for(Url::parse(server.url("/next")), timeutil::now()).value_or(""),
             "sid=dummy-value");
}

TEST(transport_cross_host_redirect_drops_store_account_headers) {
    CurlScope curl;
    std::atomic<int> failures{0};
    std::atomic<int> hop{0};
    int port = 0;
    LocalServer server(3, [&](const std::string& head, int) {
        int index = hop++;
        if (!has_header_line(head, "x-ordinary")) failures++;
        for (const char* name : {"x-token", "x-dsid", "icloud-dsid"}) {
            if (has_header_line(head, name) != (index < 2)) failures++;
        }
        if (index == 0)
            return std::string("HTTP/1.1 302 Found\r\nLocation: /same\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
        if (index == 1)
            return std::format(
                "HTTP/1.1 302 Found\r\nLocation: http://localhost:{}/cross\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                port);
        return std::string("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
    });
    port = Url::parse(server.url("/")).port().value_or(0);
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    Request request = Request::get(Url::parse(server.url("/start")));
    for (const char* name : {"x-token", "x-dsid", "icloud-dsid", "x-ordinary"}) request.headers.set(name, "fixture");
    Response result = transport->send(request);
    server.join();
    CHECK_EQ(to_string(result.body), "ok");
    CHECK_EQ(failures.load(), 0);
}

TEST(transport_store_api_redirects_require_apple_https) {
    for (const char* allowed :
         {"https://buy.itunes.apple.com/next", "https://s.mzstatic.com/next", "https://assets.cdn-apple.com/next"}) {
        CHECK(allowed_store_api_redirect(Url::parse(allowed)));
    }
    for (const char* rejected : {"http://buy.itunes.apple.com/next", "https://example.com/next",
                                 "https://user:password@buy.itunes.apple.com/next",
                                 "https://buy.itunes.apple.com/next#fragment"}) {
        CHECK(!allowed_store_api_redirect(Url::parse(rejected)));
    }
    CurlScope curl;
    LocalServer server(1, [](const std::string&, int) {
        return std::string(
            "HTTP/1.1 302 Found\r\nLocation: http://example.com/next\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    try {
        transport->send_store(Request::get(Url::parse(server.url("/store"))));
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.full().find("invalid Store redirect destination") != std::string::npos);
    }
    server.join();
}

TEST(transport_separate_store_clients_share_session_cookies_only_within_state_directory) {
    CurlScope curl;
    std::atomic<bool> replayed{false};
    LocalServer server(2, [&](const std::string& head, int) {
        if (head.starts_with("get /login ")) {
            return std::string(
                "HTTP/1.1 200 OK\r\nSet-Cookie: session=fixture; Path=/\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
        }
        replayed = head.starts_with("get /purchase ") && head.find("\r\ncookie: session=fixture") != std::string::npos;
        return std::string("HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok");
    });
    std::string directory = test::temp_dir();
    std::string separate = test::temp_dir();
    auto login = Transport::with_cookies(directory);
    auto purchase = Transport::with_cookies(directory);
    auto unrelated = Transport::with_cookies(separate);
    CHECK(login->shares_jar_with(*purchase));
    CHECK(!login->shares_jar_with(*unrelated));
    login->send(Request::get(Url::parse(server.url("/login"))));
    purchase->send(Request::get(Url::parse(server.url("/purchase"))));
    server.join();
    CHECK(replayed.load());
    CHECK(!unrelated->cookie_header(Url::parse(server.url("/purchase"))));
}

TEST(transport_shared_jar_is_dropped_when_last_transport_goes_away) {
    std::string directory = test::temp_dir();
    auto first = Transport::with_cookies(directory);
    std::weak_ptr<Transport> weak = first;
    auto second = Transport::with_cookies(directory);
    CHECK(first->shares_jar_with(*second));
    first.reset();
    second.reset();
    auto third = Transport::with_cookies(directory);
    auto fourth = Transport::with_cookies(directory);
    CHECK(third->shares_jar_with(*fourth));
}

TEST(transport_authentication_style_no_redirects_still_saves_cookie) {
    CurlScope curl;
    LocalServer server(1, [](const std::string&, int) {
        return std::string(
            "HTTP/1.1 302 Found\r\nLocation: /login-next\r\nSet-Cookie: auth=dummy; Max-Age=3600; Path=/\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n");
    });
    std::string directory = test::temp_dir();
    auto transport = Transport::with_cookies(directory);
    Url url = Url::parse(server.url("/login"));
    Request request = Request::get(url);
    request.no_redirects = true;
    CHECK_EQ_V(transport->send(request).status, 302);
    server.join();
    CHECK_EQ_V(SavedCookies::open(directory).header_for(url, timeutil::now()).value_or(""), "auth=dummy");
}

TEST(transport_store_response_limit_keeps_server_error_body) {
    CurlScope curl;
    std::atomic<int> index{0};
    LocalServer server(2, [&](const std::string&, int) {
        if (index++ == 0) return std::string("HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\n12345");
        return std::string("HTTP/1.1 500 Error\r\nContent-Length: 4\r\nConnection: close\r\n\r\noops");
    });
    auto transport = Transport::create();
    Url url = Url::parse(server.url("/store"));
    try {
        transport->send_store_with_limit(Request::get(url), 4);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.full().find("response exceeds size limit") != std::string::npos);
    }
    Response result = transport->send_store_with_limit(Request::get(url), 4);
    CHECK_EQ(result.status, 500);
    CHECK_EQ(to_string(result.body), "oops");
    server.join();
}

TEST(transport_sap_policy_drops_non_200_bodies_and_bounds_success) {
    ScopedClient client([](const RecordedRequest& request) {
        if (request.url.ends_with("/fail")) return respond(500, "error body");
        return respond(200, "0123456789");
    });
    auto transport = Transport::create();
    Response failed = transport->send_bounded(Request::get(Url::parse("https://fpinit.itunes.apple.com/fail")), 4);
    CHECK_EQ(failed.status, 500);
    CHECK(failed.body.empty());
    try {
        transport->send_bounded(Request::get(Url::parse("https://fpinit.itunes.apple.com/ok")), 4);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), "Apple response exceeds 4 bytes");
    }
}
