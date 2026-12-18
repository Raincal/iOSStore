#include "store/credentials.h"

#include <fcntl.h>

#include "core/fmt.h"

#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "store/serde.h"

namespace ipa::store {

// --- Sealed credential files -------------------------------------------------------

namespace {
constexpr size_t kNonceBytes = 12;
constexpr size_t kTagBytes = 16;
constexpr uint64_t kMaxItemBytes = 1024 * 1024;
constexpr std::string_view kKeyLabel = "ipaengine credential store";
}  // namespace

FileCredentials::FileCredentials(std::string directory, std::string_view secret) : directory_(std::move(directory)) {
    if (secret.empty()) bail("credential secret must not be empty");
    auto meta = fs::metadata(directory_);
    if (!meta || !meta->is_dir()) bail(ipa::fmt("credential directory {} does not exist", directory_));
    key_ = SecretBytes(crypto::hkdf_sha256(view(secret), {}, view(kKeyLabel), 32));
}

FileCredentials::~FileCredentials() = default;

std::string FileCredentials::path_for(const std::string& key) const {
    bool valid = !key.empty();
    for (char c : key) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-')) valid = false;
    }
    if (!valid) bail("invalid credential item name");
    return fs::join(directory_, key);
}

std::optional<SecretBytes> FileCredentials::get(const std::string& key) {
    std::string path = path_for(key);
    int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return std::nullopt;
        Error error = Error::io(ipa::fmt("open {}", path), errno);
        throw error.context(ipa::fmt("read credential item {}", key));
    }
    fs::File file(fd);
    fs::Metadata meta = file.stat();
    if (!meta.is_file() || meta.size > kMaxItemBytes) return std::nullopt;
    Bytes sealed(size_t(meta.size));
    size_t done = 0;
    while (done < sealed.size()) {
        size_t count = with_context("read credential item",
                                    [&] { return file.pread(sealed.data() + done, sealed.size() - done, done); });
        if (count == 0) break;
        done += count;
    }
    sealed.resize(done);
    if (sealed.size() < kNonceBytes + kTagBytes) return std::nullopt;
    try {
        BytesView nonce(sealed.data(), kNonceBytes);
        BytesView body(sealed.data() + kNonceBytes, sealed.size() - kNonceBytes);
        return SecretBytes(crypto::aes_gcm_decrypt(key_, nonce, body, view(key)));
    } catch (const Error&) {
        return std::nullopt;
    }
}

void FileCredentials::set(const std::string& key, BytesView data) {
    std::string path = path_for(key);
    Bytes sealed = crypto::random_bytes(kNonceBytes);
    append(sealed, crypto::aes_gcm_encrypt(key_, sealed, data, view(key)));
    fs::TempFile temporary = with_context("create credential staging file",
                                          [&] { return fs::TempFile::create_in(directory_, ".credential-"); });
    temporary.file().set_permissions(0600);
    temporary.file().write_all(sealed.data(), sealed.size());
    temporary.file().sync();
    with_context("publish credential item", [&] { temporary.persist(path); });
}

bool FileCredentials::remove(const std::string& key) {
    std::string path = path_for(key);
    return with_context("remove credential item", [&] { return fs::remove_file(path); });
}

// --- Account -----------------------------------------------------------------------

void wipe(Account& account) {
    for (std::string* field : {&account.email, &account.password_token, &account.directory_services_id, &account.name,
                               &account.store_front, &account.password, &account.pod}) {
        secure_zero(*field);
        field->clear();
    }
}

std::string encode_account(const Account& account) {
    std::string out = "{";
    bool first = true;
    auto field = [&](const char* name, const std::string& value) {
        if (value.empty()) return;
        if (!first) out += ',';
        first = false;
        out += json_quote(name);
        out += ':';
        out += json_quote(value);
    };
    field("email", account.email);
    field("passwordToken", account.password_token);
    field("directoryServicesIdentifier", account.directory_services_id);
    field("name", account.name);
    field("storeFront", account.store_front);
    field("password", account.password);
    field("pod", account.pod);
    out += '}';
    return out;
}

Account decode_account(BytesView data) {
    return with_context("failed to decode account JSON", [&] {
        Json value = Json::parse(std::string_view(reinterpret_cast<const char*>(data.data()), data.size()));
        serde::object(value);
        auto text = [&](const char* key) {
            const Json* field = value.get(key);
            if (!field) return std::string();
            const std::string* string = field->as_string();
            if (!string) serde::invalid_type(serde::type_name(*field), "a string");
            return *string;
        };
        Account account;
        account.email = text("email");
        account.password_token = text("passwordToken");
        account.directory_services_id = text("directoryServicesIdentifier");
        account.name = text("name");
        account.store_front = text("storeFront");
        account.password = text("password");
        account.pod = text("pod");
        return account;
    });
}

Account AccountStore::load() const {
    auto account = load_optional();
    if (!account) bail(ErrorKind::AccountNotFound, "account not found in keychain");
    return std::move(*account);
}

std::optional<Account> AccountStore::load_optional() const {
    auto data = credentials_->get(kAccountKey);
    if (!data) return std::nullopt;
    return decode_account(*data);
}

void AccountStore::save(const Account& account) const {
    std::string encoded = encode_account(account);
    SecretBytes data(to_bytes(encoded));
    secure_zero(encoded);
    credentials_->set(kAccountKey, data);
}

void AccountStore::revoke() const {
    std::optional<Error> account_error;
    std::optional<Error> cache_error;
    try {
        if (!credentials_->remove(kAccountKey)) account_error = Error(ErrorKind::AccountNotFound, "account not found in keychain");
    } catch (const Error& error) {
        account_error = error;
        account_error->context("failed to remove account from keychain");
    }
    try {
        credentials_->remove(kKbsyncCacheKey);
    } catch (const Error& error) {
        cache_error = error;
        cache_error->context("failed to remove kbsync cache from keychain");
    }
    if (account_error && cache_error) {
        Error combined(ipa::fmt("{}; {}", account_error->full(), cache_error->full()));
        if (account_error->is(ErrorKind::AccountNotFound)) combined.with(ErrorKind::AccountNotFound);
        throw combined;
    }
    if (account_error) throw *account_error;
    if (cache_error) throw *cache_error;
}

}  // namespace ipa::store
