// Cookie jar matching, persistence, and Set-Cookie / public-suffix parsing.
#include "store/cookies.h"
#include "store/state.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

int64_t date_seconds(std::string_view text) {
    auto date = parse_cookie_date(text);
    return date ? date->seconds : -1;
}

std::string jar_path(const std::string& directory) { return fs::join(directory, kCookieJarFileName); }

}  // namespace

TEST(cookies_match_domain_path_scheme_and_order_by_path_then_creation) {
    SavedCookies jar = SavedCookies::open(test::temp_dir());
    auto now = at("2026-01-01T00:00:00Z");
    Url origin = Url::parse("https://p25-buy.itunes.apple.com/account/home");
    jar.set_cookie(origin, "wide=1; Domain=.apple.com; Path=/; Max-Age=3600; Secure", now);
    jar.set_cookie(origin, "deep=2; Path=/account; Max-Age=3600", now);
    jar.set_cookie(origin, "early=3; Domain=apple.com; Path=/", now);
    CHECK_EQ(jar.header_for(origin, now).value_or(""), "deep=2; wide=1; early=3");
    // Domain cookies reach sibling hosts; host-only and path-scoped ones do not.
    CHECK_EQ(jar.header_for(Url::parse("https://init.itunes.apple.com/"), now).value_or(""), "wide=1; early=3");
    CHECK_EQ(jar.header_for(Url::parse("http://p25-buy.itunes.apple.com/account"), now).value_or(""), "deep=2; early=3");
    CHECK_EQ(jar.header_for(Url::parse("https://p25-buy.itunes.apple.com/accounts"), now).value_or(""), "wide=1; early=3");
    CHECK(!jar.header_for(Url::parse("https://apple.com.evil.test/"), now));
    // Replacing a cookie keeps its creation-order position.
    jar.set_cookie(origin, "wide=4; Domain=apple.com; Path=/; Max-Age=3600; Secure", now);
    CHECK_EQ(jar.header_for(origin, now).value_or(""), "deep=2; wide=4; early=3");
    CHECK(jar.header_for(origin, at("2027-01-01T00:00:00Z")).value_or("").find("deep") == std::string::npos);
}

TEST(cookies_save_persistent_cookies_atomically_and_keep_session_cookies_in_memory) {
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/account/login");
    auto now = at("2026-01-01T00:00:00Z");
    SavedCookies jar = SavedCookies::open(directory);
    jar.set_cookie(url, "persistent=one; Path=/account; Max-Age=3600; Secure; HttpOnly", now);
    jar.set_cookie(url, "session=two; Path=/account", now);
    jar.set_cookie(url, "dated=three; Path=/; Expires=Wed, 21 Oct 2037 07:28:00 GMT", now);
    CHECK_EQ(jar.header_for(url, now).value_or(""), "persistent=one; session=two; dated=three");
    jar.save(now);
    std::string saved = read_text(jar_path(directory));
    CHECK(saved.find("\"name\":\"persistent\"") != std::string::npos);
    CHECK(saved.find("session") == std::string::npos);
    CHECK(saved.ends_with("]\n"));
    CHECK_EQ_V(fs::metadata(jar_path(directory))->mode & 0777, 0600u);
    CHECK_EQ(fs::list_dir(directory).size(), size_t(1));  // no staging files left behind
    SavedCookies reopened = SavedCookies::open(directory);
    CHECK_EQ(reopened.header_for(url, now).value_or(""), "persistent=one; dated=three");
    CHECK(reopened.entries()[0].secure && reopened.entries()[0].http_only);
    // Expired cookies are dropped on save.
    reopened.save(at("2030-01-01T00:00:00Z"));
    CHECK_EQ(SavedCookies::open(directory).entries().size(), size_t(1));
}

TEST(cookies_expired_set_cookie_deletes_stored_cookie) {
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/");
    auto now = at("2026-01-01T00:00:00Z");
    SavedCookies jar = SavedCookies::open(directory);
    jar.set_cookie(url, "token=secret; Max-Age=3600", now);
    jar.set_cookie(url, "keep=1; Max-Age=3600", now);
    jar.save(now);
    jar.set_cookie(url, "token=deleted; Max-Age=0", now);
    jar.set_cookie(url, "gone=x; Expires=Wed, 21 Oct 2015 07:28:00 GMT", now);
    CHECK_EQ(jar.header_for(url, now).value_or(""), "keep=1");
    jar.save(now);
    CHECK(read_text(jar_path(directory)).find("secret") == std::string::npos);
    CHECK_EQ(SavedCookies::open(directory).header_for(url, now).value_or(""), "keep=1");
}

TEST(cookies_sends_unexpired_empty_value_cookie) {
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/store");
    auto now = at("2026-01-01T00:00:00Z");
    SavedCookies jar = SavedCookies::open(directory);
    jar.set_cookie(url, "empty=; Path=/; Max-Age=3600", now);
    CHECK_EQ(jar.header_for(url, now).value_or("<none>"), "empty=");
    jar.save(now);
    SavedCookies reopened = SavedCookies::open(directory);
    CHECK_EQ(reopened.header_for(url, now).value_or("<none>"), "empty=");
    CHECK(!reopened.header_for(url, timeutil::Timestamp{now.seconds + 7200, 0}));
}

TEST(cookies_unreadable_or_foreign_files_load_as_empty_jar) {
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/");
    auto now = at("2026-01-01T00:00:00Z");
    for (const char* content : {"secret-invalid-json", "{}", R"([{"Name":"a","Value":"b"}])", R"([{"name":1}])", ""}) {
        write_text(jar_path(directory), content);
        CHECK(SavedCookies::open(directory).entries().empty());
    }
    // A bad entry is skipped without dropping the good ones.
    write_text(jar_path(directory),
               R"([{"name":"bad","value":"x;y","domain":"example.test","path":"/","expires":4000000000},)"
               R"({"name":"ok","value":"1","domain":"example.test","path":"/","hostOnly":true,"expires":4000000000}])");
    CHECK_EQ(SavedCookies::open(directory).header_for(url, now).value_or(""), "ok=1");
    CHECK(SavedCookies::open(test::temp_dir()).entries().empty());
}

TEST(cookies_rejects_public_suffix_domain_and_keeps_suffix_host_cookie_local) {
    std::string directory = test::temp_dir();
    auto now = at("2026-01-01T00:00:00Z");
    Url origin = Url::parse("https://shop.example.co.uk/");
    Url sibling = Url::parse("https://other.co.uk/");
    Url suffix = Url::parse("https://co.uk/");
    Url suffix_child = Url::parse("https://sub.co.uk/");
    SavedCookies jar = SavedCookies::open(directory);
    jar.set_cookie(origin, "wide=1; Domain=co.uk; Path=/", now);
    jar.set_cookie(origin, "site=2; Domain=example.co.uk; Path=/", now);
    jar.set_cookie(origin, "other=3; Domain=other.co.uk; Path=/", now);
    CHECK_EQ(jar.header_for(origin, now).value_or(""), "site=2");
    CHECK(!jar.header_for(sibling, now));
    jar.set_cookie(suffix, "direct=3; Domain=co.uk; Path=/", now);
    CHECK_EQ(jar.header_for(suffix, now).value_or(""), "direct=3");
    CHECK(!jar.header_for(suffix_child, now));
}

TEST(cookies_quotes_values_with_spaces_or_commas) {
    CHECK(valid_cookie_pair("good_name", "a b"));
    CHECK(!valid_cookie_pair("bad,name", "value"));
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/store");
    auto now = at("2026-01-01T00:00:00Z");
    SavedCookies jar = SavedCookies::open(directory);
    for (const char* raw : {"simple=\"abc\"; Path=/; Max-Age=3600", "spaced=\"a b\"; Path=/; Max-Age=3600",
                            "comma=\"a,b\"; Path=/; Max-Age=3600", "plain=a b; Path=/; Max-Age=3600"}) {
        jar.set_cookie(url, raw, now);
    }
    std::string expected = "simple=abc; spaced=\"a b\"; comma=\"a,b\"; plain=\"a b\"";
    CHECK_EQ(jar.header_for(url, now).value_or(""), expected);
    jar.save(now);
    CHECK_EQ_V(SavedCookies::open(directory).header_for(url, now).value_or(""), expected);
}

TEST(cookies_parse_set_cookie_attributes_like_cookie_crate) {
    auto cookie = parse_set_cookie(" name = \"v a\" ; Domain=.Example.TEST; Path=/p; Max-Age=-5; Secure; HTTPONLY");
    CHECK(cookie.has_value());
    CHECK_EQ(cookie->name, "name");
    CHECK_EQ(cookie->value, "v a");
    CHECK_EQ(cookie->domain.value_or(""), "Example.TEST");
    CHECK_EQ(cookie->path.value_or(""), "/p");
    CHECK_EQ(cookie->max_age_seconds.value_or(-1), int64_t(0));
    CHECK(cookie->secure && cookie->http_only);
    CHECK(!parse_set_cookie("novalue"));
    CHECK(!parse_set_cookie("=value"));
    auto big = parse_set_cookie("a=b; Max-Age=99999999999999999999999");
    CHECK_EQ(big->max_age_seconds.value_or(0), INT64_MAX);
    auto skipped = parse_set_cookie("a=b; Max-Age=1x");
    CHECK(!skipped->max_age_seconds);
    // Expires formats FMT1..FMT4.
    CHECK_EQ(date_seconds("Wed, 21 Oct 2015 07:28:00 GMT"), 1445412480);
    CHECK_EQ(date_seconds("Wednesday, 21-Oct-15 07:28:00 GMT"), 1445412480);
    CHECK_EQ(date_seconds("Wed Oct 21 07:28:00 2015"), 1445412480);
    CHECK_EQ(date_seconds("Wed, 21-Oct-2015 07:28:00 GMT"), 1445412480);
    CHECK_EQ(date_seconds("21 Oct 69 07:28:00 GMT"), timeutil::from_civil({2069, 10, 21, 7, 28, 0}));
    CHECK(!parse_cookie_date("Wed, 21 Oct 2015 07:28:00 UTC"));
}

TEST(cookies_public_suffix_subset_matches_store_hosts) {
    CHECK_EQ_V(public_suffix("buy.itunes.apple.com").value_or(""), "com");
    CHECK_EQ_V(public_suffix("s.mzstatic.com").value_or(""), "com");
    CHECK_EQ_V(public_suffix("shop.example.co.uk").value_or(""), "co.uk");
    CHECK_EQ_V(public_suffix("co.uk").value_or(""), "co.uk");
    CHECK_EQ_V(public_suffix("com").value_or(""), "com");
    CHECK(is_ip_address("10.0.0.1"));
    CHECK(!is_ip_address("10.0.0.01"));
    CHECK(is_ip_address("::1"));
    CHECK(!is_ip_address("example.test"));
}

TEST(cookies_max_age_zero_and_save_if_dirty_skips_unmodified_writes) {
    std::string directory = test::temp_dir();
    Url url = Url::parse("https://example.test/");
    auto now = at("2026-01-01T00:00:00Z");
    SavedCookies jar = SavedCookies::open(directory);

    // Session-only cookie should not mark persistent store dirty.
    jar.set_cookie(url, "sess=1; Path=/", now);
    jar.save_if_dirty(now);
    CHECK(!fs::exists(jar_path(directory)));

    // Persistent cookie marks dirty and writes on save_if_dirty.
    jar.set_cookie(url, "persist=1; Path=/; Max-Age=3600", now);
    jar.save_if_dirty(now);
    CHECK(fs::exists(jar_path(directory)));
    CHECK_EQ(SavedCookies::open(directory).header_for(url, now).value_or(""), "persist=1");

    // Re-saving without persistent changes is a no-op (file removed externally stays absent).
    fs::remove_file(jar_path(directory));
    jar.save_if_dirty(now);
    CHECK(!fs::exists(jar_path(directory)));

    // Max-Age=0 and negative Max-Age expire the existing cookie without underflow and mark dirty.
    jar.set_cookie(url, "persist=gone; Path=/; Max-Age=0", now);
    CHECK_EQ(jar.header_for(url, now).value_or(""), "sess=1");
    jar.save_if_dirty(now);
    CHECK(fs::exists(jar_path(directory)));
    CHECK(!SavedCookies::open(directory).header_for(url, now).has_value());
}
