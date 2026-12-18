// Bounded parsing of AEA1 cryptex images, FCS key unwrap and authenticated
// segment decoding (port of ipatool-rs src/sap_aea.rs).
#pragma once

#include <array>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "assets/sap_archive.h"
#include "core/bytes.h"
#include "core/io.h"
#include "core/url.h"

namespace ipa::assets::detail {

inline constexpr size_t kAeaHeaderSize = 12;
inline constexpr size_t kAeaMainSaltSize = 32;
inline constexpr size_t kAeaEncryptedRootSize = 112;
inline constexpr size_t kAeaDecodedSegmentCacheCount = 64;

struct AeaRoot {
    uint64_t file_size = 0;
    uint32_t segment_size = 0;
    uint32_t segments_per_cluster = 0;
    uint64_t cluster_offset = 0;
    std::array<uint8_t, 32> cluster_mac{};
    SecretBytes main_key;
};

struct AeaSegment {
    bool present = false;
    uint64_t input_offset = 0;
    uint64_t output_offset = 0;
    uint32_t compressed_size = 0;
    uint32_t decompressed_size = 0;
    std::array<uint8_t, 32> checksum{};
    std::array<uint8_t, 32> mac{};
    uint32_t cluster = 0;
    uint32_t index = 0;
};

struct AeaIndex {
    std::vector<AeaSegment> segments;
};

struct AeaHeader {
    uint32_t profile_and_scrypt_strength = 0;
    std::map<std::string, Bytes> metadata;
    Bytes auth_data;

    Url fcs_key_url() const;
    const Bytes& fcs_response() const;
    // Fetches the Apple-published restore-image key and unwraps this image's AEA key.
    SecretBytes resolve_symmetric_key() const;
    // HPKE-unwraps the AEA key with a PKCS#8 P-256 FCS private key (PEM bytes).
    SecretBytes unwrap_fcs_key(BytesView pem) const;
};

size_t validate_aea_prefix(const uint8_t prefix[kAeaHeaderSize]);
std::map<std::string, Bytes> parse_aea_metadata(BytesView data);
// Downloads the FCS private key PEM (https-only redirects, 64 KiB cap).
SecretBytes fetch_fcs_key(const Url& url);

AeaHeader read_remote_header(RandomAccess& remote, ArchiveEntry entry);
AeaRoot read_remote_root(RandomAccess& remote, ArchiveEntry entry, const AeaHeader& header,
                         BytesView symmetric_key);
AeaRoot decrypt_root_header(const AeaHeader& header, uint64_t encrypted_size,
                            BytesView main_salt, BytesView encrypted_root,
                            BytesView symmetric_key);
AeaIndex index_remote_clusters(RandomAccess& remote, ArchiveEntry entry, const AeaRoot& root);

SecretBytes derive_aea_cluster_key(BytesView main_key, uint32_t cluster_index);
SecretBytes derive_aea_header_key(BytesView key, BytesView info);  // 80 bytes
void verify_aea_mac(BytesView key, BytesView data, const std::vector<BytesView>& salt_parts,
                    BytesView expected);
Bytes decode_aea_segment(BytesView main_key, const AeaSegment& segment, BytesView encrypted);

// Decrypted image as positional input. Decoded segments are kept in a bounded
// LRU cache (64 segments) shared by every reader of this object, which is how
// SharedAeaReader let several APFS forks share one image. Ascending segment
// misses coalesce the following segments into one ranged request (bounded
// read-ahead of encrypted bytes). Not thread-safe.
class AeaReader final : public RandomAccess {
public:
    static std::shared_ptr<AeaReader> open(std::shared_ptr<RandomAccess> remote,
                                           ArchiveEntry entry);
    AeaReader(std::shared_ptr<RandomAccess> remote, AeaRoot root, AeaIndex index);

    uint64_t size() const override { return root_.file_size; }
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override;

    uint32_t segment_size() const { return root_.segment_size; }
    uint32_t segments_per_cluster() const { return root_.segments_per_cluster; }
    size_t segments_decoded() const { return segments_decoded_; }

    static constexpr size_t kReadAheadSegments = 4;           // speculative, ascending access
    static constexpr size_t kMaxSpanSegments = 32;            // coalesced for one read_at call
    static constexpr uint64_t kMaxReadAheadGap = 1 << 20;     // cluster headers in between
    static constexpr uint64_t kMaxReadAheadBytes = 16 << 20;  // per coalesced request

private:
    const Bytes& segment(size_t index);
    Bytes encrypted_segment(size_t index);
    void prefetch_span(size_t first, size_t last);
    void fetch_run(size_t first, size_t last);
    size_t run_end(size_t first, size_t limit, size_t bound) const;

    std::shared_ptr<RandomAccess> remote_;
    AeaRoot root_;
    AeaIndex index_;
    std::unordered_map<size_t, std::pair<Bytes, std::list<size_t>::iterator>> cache_;
    std::list<size_t> cache_order_;  // least recently used first
    size_t segments_decoded_ = 0;
    // Encrypted read-ahead (bounded by kMaxSpanSegments segments).
    std::map<size_t, Bytes> prefetched_;
    size_t last_access_ = SIZE_MAX;
    size_t sequential_run_ = 0;  // consecutive ascending segment accesses
};

}  // namespace ipa::assets::detail
