// Sealed credential files and AccountStore.
#include <unistd.h>

#include "store/credentials.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {
std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}
}  // namespace

TEST(credential_files_roundtrip_and_never_store_plaintext) {
    std::string directory = test::temp_dir();
    FileCredentials store(directory, "test secret");
    CHECK(!store.get("account"));
    store.set("account", view(std::string_view("plain account data")));
    CHECK_EQ(to_string(*store.get("account")), "plain account data");
    CHECK(to_string(fs::read_file(fs::join(directory, "account"))).find("plain account") == std::string::npos);
    CHECK_EQ_V(fs::metadata(fs::join(directory, "account"))->mode & 0777, 0600u);
    // Overwrite, reopen and remove.
    store.set("account", view(std::string_view("second")));
    CHECK_EQ(to_string(*FileCredentials(directory, "test secret").get("account")), "second");
    CHECK(store.remove("account"));
    CHECK(!store.remove("account"));
    CHECK(!store.get("account"));
    CHECK_EQ(fs::list_dir(directory).size(), size_t(0));  // no staging files left behind
}

TEST(credential_files_read_unauthenticated_items_as_absent) {
    std::string directory = test::temp_dir();
    FileCredentials store(directory, "test secret");
    store.set("account", view(std::string_view("data")));
    // Another secret, a file moved to another item name, tampering, foreign formats.
    CHECK(!FileCredentials(directory, "other secret").get("account"));
    fs::rename(fs::join(directory, "account"), fs::join(directory, "kbsync-v1"));
    CHECK(!store.get("kbsync-v1"));
    fs::rename(fs::join(directory, "kbsync-v1"), fs::join(directory, "account"));
    Bytes sealed = fs::read_file(fs::join(directory, "account"));
    sealed.back() ^= 1;
    write_text(fs::join(directory, "account"), to_string(sealed));
    CHECK(!store.get("account"));
    write_text(fs::join(directory, "account"), "eyJhbGciOiJQQkVTMi.a.b.c.d");
    CHECK(!store.get("account"));
    write_text(fs::join(directory, "account"), "");
    CHECK(!store.get("account"));
    // The next save replaces the unreadable item.
    store.set("account", view(std::string_view("fresh")));
    CHECK_EQ(to_string(*store.get("account")), "fresh");
}

TEST(credential_files_reject_bad_names_symlinks_and_setup) {
    std::string directory = test::temp_dir();
    FileCredentials store(directory, "test secret");
    CHECK_EQ(error_of([&] { store.get("../account"); }), "invalid credential item name");
    CHECK_EQ(error_of([&] { store.set("a/b", view(std::string_view("x"))); }), "invalid credential item name");
    store.set("kbsync-v1", view(std::string_view("x")));
    CHECK_EQ(::symlink(fs::join(directory, "kbsync-v1").c_str(), fs::join(directory, "account").c_str()), 0);
    CHECK(error_of([&] { store.get("account"); }).starts_with("read credential item account"));
    CHECK_EQ(error_of([&] { FileCredentials(directory, ""); }), "credential secret must not be empty");
    CHECK(error_of([&] { FileCredentials(fs::join(directory, "missing"), "secret"); }).ends_with("does not exist"));
}

TEST(account_store_roundtrips_through_credential_files) {
    std::string directory = test::temp_dir();
    AccountStore store(std::make_shared<FileCredentials>(directory, "test secret"));
    Account account;
    account.email = "person@example.test";
    account.password_token = "token";
    store.save(account);
    AccountStore reopened(std::make_shared<FileCredentials>(directory, "test secret"));
    CHECK_EQ(reopened.load().email, "person@example.test");
    CHECK_EQ(reopened.load().password_token, "token");
    CHECK(!AccountStore(std::make_shared<FileCredentials>(directory, "lost secret")).load_optional());
}

TEST(account_store_optional_load_distinguishes_missing_from_invalid_data) {
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore store(memory);
    CHECK(!store.load_optional());
    memory->set(kAccountKey, view(std::string_view("not-json")));
    CHECK(error_of([&] { store.load_optional(); }).starts_with("failed to decode account JSON"));
    memory->set(kAccountKey, view(std::string_view(R"({"email":"person@example.test"})")));
    CHECK_EQ_V(store.load_optional()->email, "person@example.test");
    memory->set(kAccountKey, view(std::string_view(R"({"email":null})")));
    CHECK(error_of([&] { store.load_optional(); }).starts_with("failed to decode account JSON"));
}

TEST(account_store_reads_account_fields) {
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore store(memory);
    memory->set(kAccountKey, view(std::string_view(
                                 R"({"email":"person@example.test","passwordToken":"secret-token","directoryServicesIdentifier":"123","name":"Person","storeFront":"143441","password":"secret-password","pod":"42","extra":1})")));
    Account account = store.load();
    CHECK_EQ(account.name, "Person");
    CHECK_EQ(account.directory_services_id, "123");
    CHECK_EQ(account.store_front, "143441");
    CHECK_EQ(account.pod, "42");
    CHECK_EQ(account.password, "secret-password");
}

TEST(account_store_revoke_removes_account_and_kbsync_cache) {
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore store(memory);
    memory->set(kAccountKey, view(std::string_view("account")));
    memory->set(kKbsyncCacheKey, view(std::string_view("cache")));
    store.revoke();
    CHECK(!memory->get(kAccountKey));
    CHECK(!memory->get(kKbsyncCacheKey));
    try {
        store.revoke();
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(error.full(), "account not found in keychain");
        CHECK(error.is(ErrorKind::AccountNotFound));
    }
    try {
        store.load();
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AccountNotFound));
    }
}

TEST(account_store_saves_compact_account_json) {
    auto memory = std::make_shared<MemoryCredentials>();
    AccountStore store(memory);
    Account account;
    account.email = "person@example.test";
    account.password_token = "token";
    store.save(account);
    CHECK_EQ(to_string(*memory->get(kAccountKey)), R"({"email":"person@example.test","passwordToken":"token"})");
    Account full{"e", "t", "1", "n", "143441-1,29", "p", "7"};
    store.save(full);
    CHECK_EQ(to_string(*memory->get(kAccountKey)),
             R"({"email":"e","passwordToken":"t","directoryServicesIdentifier":"1","name":"n","storeFront":"143441-1,29","password":"p","pod":"7"})");
}
