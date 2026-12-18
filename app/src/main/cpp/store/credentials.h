// Encrypted credential items (the account and the kbsync cache) stored as files
// in the engine state directory.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/bytes.h"
#include "core/json.h"
#include "store/store_api.h"

namespace ipa::store {

inline constexpr const char* kAccountKey = "account";
inline constexpr const char* kKbsyncCacheKey = "kbsync-v1";

class CredentialStore {
public:
    virtual ~CredentialStore() = default;
    virtual std::optional<SecretBytes> get(const std::string& key) = 0;
    virtual void set(const std::string& key, BytesView data) = 0;
    // Returns true when an item was removed.
    virtual bool remove(const std::string& key) = 0;
};

using SharedCredentials = std::shared_ptr<CredentialStore>;

// One file per item, sealed with AES-256-GCM: nonce(12) || ciphertext || tag(16),
// with the item name as associated data. The key is derived from the host's
// credential secret (Android: 32 random bytes wrapped by an Android Keystore
// key, so no password stretching is needed). An item that does not
// authenticate (another secret, corruption) reads as absent: the user signs in
// again and the next save replaces it.
class FileCredentials final : public CredentialStore {
public:
    // Throws when the secret is empty or `directory` is not a directory.
    FileCredentials(std::string directory, std::string_view secret);
    ~FileCredentials() override;

    std::optional<SecretBytes> get(const std::string& key) override;
    void set(const std::string& key, BytesView data) override;
    bool remove(const std::string& key) override;

private:
    std::string path_for(const std::string& key) const;

    std::string directory_;
    SecretBytes key_;
};

// Account JSON (empty strings omitted).
std::string encode_account(const Account& account);
Account decode_account(BytesView data);
void wipe(Account& account);

class AccountStore {
public:
    explicit AccountStore(SharedCredentials credentials) : credentials_(std::move(credentials)) {}

    // "account not found in keychain" (ErrorKind::AccountNotFound) when missing.
    Account load() const;
    std::optional<Account> load_optional() const;
    void save(const Account& account) const;
    void revoke() const;
    CredentialStore& credentials() const { return *credentials_; }

private:
    SharedCredentials credentials_;
};

}  // namespace ipa::store
