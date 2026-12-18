// Port of ipatool-rs src/sap_aea.rs.

#include "assets/sap_aea.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include "core/fmt.h"

#include "assets/lzfse.h"
#include "assets/sap_remote.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/http.h"
#include "core/json.h"
#include "core/operation.h"
#include "core/strings.h"

namespace ipa::assets::detail {
namespace {

constexpr size_t kMaxAuthData = 1 << 20;
constexpr uint64_t kMaxFcsKeySize = 64 << 10;

// Rust `{:?}` of a str.
std::string debug_quote(std::string_view text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\0': out += "\\0"; break;
            default:
                if (c < 0x20 || c == 0x7f)
                    out += ipa::fmt("\\u{{{:x}}}", unsigned(c));
                else
                    out += char(c);
        }
    }
    return out + "\"";
}

Bytes info_with_index(std::string_view label, uint32_t index) {
    Bytes info = to_bytes(label);
    put_le32(info, index);
    return info;
}

void read_exact_remote(RandomAccess& remote, uint8_t* buffer, size_t size, uint64_t offset) {
    if (remote.read_at(offset, buffer, size) != size)
        bail(ipa::fmt("short AEA archive read at {}", offset));
}

void aes_ctr(BytesView key80, MutableBytesView data) {
    crypto::aes_ctr_apply(key80.subspan(32, 32), key80.subspan(64, 16), data);
}

}  // namespace

// --- header / metadata ---------------------------------------------------------
size_t validate_aea_prefix(const uint8_t prefix[kAeaHeaderSize]) {
    if (std::memcmp(prefix, "AEA1", 4) != 0) bail("invalid AEA magic");
    uint32_t profile = le32(prefix + 4);
    if ((profile & 0x00ffffff) != 1)
        bail(ipa::fmt("unsupported AEA profile {}", profile & 0x00ffffff));
    size_t auth_size = le32(prefix + 8);
    if (auth_size > kMaxAuthData)
        bail(ipa::fmt("AEA authentication data is too large: {}", auth_size));
    return auth_size;
}

std::map<std::string, Bytes> parse_aea_metadata(BytesView data) {
    std::map<std::string, Bytes> metadata;
    size_t cursor = 0;
    while (cursor < data.size()) {
        if (data.size() - cursor < 4) bail("read AEA metadata length: truncated record");
        size_t length = le32(&data[cursor]);
        if (length < 5 || length > data.size() - cursor)
            bail(ipa::fmt("invalid AEA metadata record length {}", length));
        BytesView record = data.subspan(cursor + 4, length - 4);
        auto separator = std::find(record.begin(), record.end(), 0);
        if (separator == record.end() || separator == record.begin())
            bail("invalid AEA metadata record");
        std::string key(record.begin(), separator);
        if (!str::is_valid_utf8(key)) {
            Error error("invalid utf-8 sequence");
            error.context("invalid AEA metadata key");
            throw error;
        }
        metadata[key] = Bytes(separator + 1, record.end());
        cursor += length;
    }
    return metadata;
}

Url AeaHeader::fcs_key_url() const {
    auto found = metadata.find("com.apple.wkms.fcs-key-url");
    if (found == metadata.end()) bail("AEA metadata does not contain an FCS key URL");
    std::string text = to_string(found->second);
    if (!str::is_valid_utf8(text)) bail("invalid Apple FCS key URL");
    Url url = with_context("invalid Apple FCS key URL", [&] { return Url::parse(text); });
    if (url.scheme() != "https" || url.host() != "wkms-public.apple.com" ||
        !url.username().empty() || url.password().has_value())
        bail("invalid Apple FCS key URL " + debug_quote(text));
    return url;
}

const Bytes& AeaHeader::fcs_response() const {
    auto found = metadata.find("com.apple.wkms.fcs-response");
    if (found == metadata.end()) bail("AEA metadata does not contain an FCS response");
    return found->second;
}

SecretBytes AeaHeader::resolve_symmetric_key() const {
    Url url = fcs_key_url();
    SecretBytes pem = fetch_fcs_key(url);
    return unwrap_fcs_key(pem);
}

SecretBytes fetch_fcs_key(const Url& start_url) {
    op::check();
    // reqwest Policy::custom: at most 10 redirects, every hop must be HTTPS.
    std::string url = start_url.str();
    std::unique_ptr<http::StreamResponse> response;
    for (int redirects = 0;; ++redirects) {
        http::Request request = http::Request::get(url);
        request.follow_redirects = false;
        request.timeout = std::chrono::seconds(30);
        request.connect_timeout = std::chrono::seconds(15);
        response = with_context("download Apple FCS key", [&] { return http::open(request); });
        int status = response->status;
        bool redirect = status == 301 || status == 302 || status == 303 || status == 307 ||
                        status == 308;
        auto location = response->header("Location");
        if (!redirect || !location) break;
        Url next = with_context("download Apple FCS key",
                                [&] { return Url::parse(response->url.empty() ? url : response->url)
                                                 .join(*location); });
        response->cancel();
        if (redirects >= 10) {
            Error error("too many Apple FCS redirects");
            error.context("download Apple FCS key");
            throw error;
        }
        if (next.scheme() != "https") {
            Error error("Apple FCS redirect is not HTTPS");
            error.context("download Apple FCS key");
            throw error;
        }
        url = next.str();
    }
    if (response->status != 200)
        bailf("Apple FCS key server returned HTTP {}", status_display(response->status));
    if (response->content_length > int64_t(kMaxFcsKeySize))
        bail("Apple FCS key response is too large");
    SecretBytes pem;
    uint8_t chunk[4096];
    for (;;) {
        size_t count = with_context("read Apple FCS key", [&] {
            return response->read(chunk, sizeof(chunk));
        });
        if (count == 0) break;
        if (pem.size() + count > kMaxFcsKeySize) {
            secure_zero(chunk, sizeof(chunk));
            bail("Apple FCS key response is too large");
        }
        pem.get().insert(pem.get().end(), chunk, chunk + count);
    }
    secure_zero(chunk, sizeof(chunk));
    return pem;
}

SecretBytes AeaHeader::unwrap_fcs_key(BytesView pem_bytes) const {
    if (pem_bytes.size() > kMaxFcsKeySize) bail("Apple FCS key response is too large");
    std::string_view pem(reinterpret_cast<const char*>(pem_bytes.data()), pem_bytes.size());
    if (!str::is_valid_utf8(pem)) bail("Apple FCS key is not PEM encoded");
    size_t begin = pem.find("-----BEGIN ");
    if (begin == std::string_view::npos) bail("Apple FCS key response is not PEM encoded");
    size_t label_start = begin + std::strlen("-----BEGIN ");
    size_t label_end = pem.find("-----", label_start);
    if (label_end == std::string_view::npos) bail("Apple FCS key response has no PEM label");
    std::string_view label = pem.substr(label_start, label_end - label_start);
    if (label != "PRIVATE KEY") bail("unsupported Apple FCS PEM label " + debug_quote(label));
    constexpr std::string_view kEndMarker = "-----END PRIVATE KEY-----";
    size_t end = pem.find(kEndMarker, begin);
    if (end == std::string_view::npos) bail("Apple FCS key response has no PEM end marker");
    end += kEndMarker.size();

    SecretBytes scalar = with_context("Apple FCS key is not a PKCS#8 P-256 private key", [&] {
        SecretBytes der(crypto::pem_decode(pem.substr(begin, end - begin), "PRIVATE KEY"));
        return SecretBytes(crypto::p256_private_scalar_from_der(der));
    });

    Json wrapped = with_context("parse AEA FCS response", [&] {
        Json value = Json::parse(to_string(fcs_response()));
        for (const char* field : {"enc-request", "wrapped-key"}) {
            const Json* item = value.get(field);
            if (!item) bailf("missing field `{}`", field);
            if (!item->is_string()) bailf("invalid type for field `{}`, expected a string", field);
        }
        return value;
    });
    Bytes encapsulation = with_context("decode AEA FCS encapsulation", [&] {
        return base64_decode(*wrapped["enc-request"].as_string());
    });
    Bytes ciphertext = with_context("decode AEA wrapped key", [&] {
        return base64_decode(*wrapped["wrapped-key"].as_string());
    });
    if (scalar.size() != 32) bail("load AEA FCS private key");
    if (encapsulation.size() != 65 || encapsulation[0] != 0x04)
        bail("invalid AEA FCS encapsulation");
    try {
        // PublicKey::from_bytes in the Rust hpke crate rejects off-curve points.
        SecretBytes probe(crypto::p256_ecdh(scalar, encapsulation));
    } catch (const Error&) {
        bail("invalid AEA FCS encapsulation");
    }
    try {
        return SecretBytes(
            crypto::hpke_p256_aes256gcm_open(scalar, encapsulation, {}, {}, ciphertext));
    } catch (const Error&) {
        bail("unwrap AEA symmetric key");
    }
}

// --- remote header / root / index ---------------------------------------------
AeaHeader read_remote_header(RandomAccess& remote, ArchiveEntry entry) {
    if (entry.size < kAeaHeaderSize || entry.offset > UINT64_MAX - entry.size ||
        entry.offset + entry.size > remote.size())
        bail("AEA archive entry exceeds remote image");
    uint8_t prefix[kAeaHeaderSize];
    read_exact_remote(remote, prefix, sizeof(prefix), entry.offset);
    size_t auth_size = validate_aea_prefix(prefix);
    if (auth_size > entry.size - kAeaHeaderSize)
        bail("AEA authentication data exceeds archive entry");
    AeaHeader header;
    header.auth_data.resize(auth_size);
    if (auth_size)
        read_exact_remote(remote, header.auth_data.data(), auth_size, entry.offset + kAeaHeaderSize);
    header.profile_and_scrypt_strength = le32(prefix + 4);
    header.metadata = parse_aea_metadata(header.auth_data);
    return header;
}

AeaRoot read_remote_root(RandomAccess& remote, ArchiveEntry entry, const AeaHeader& header,
                         BytesView symmetric_key) {
    if (entry.offset > UINT64_MAX - entry.size || entry.offset + entry.size > remote.size())
        bail("AEA archive entry exceeds remote image");
    const uint64_t salt_offset = kAeaHeaderSize + uint64_t(header.auth_data.size());
    const uint64_t cluster_offset = salt_offset + kAeaMainSaltSize + kAeaEncryptedRootSize;
    if (cluster_offset > entry.size) bail("AEA root header exceeds archive entry");
    uint8_t salt[kAeaMainSaltSize];
    uint8_t encrypted_root[kAeaEncryptedRootSize];
    read_exact_remote(remote, salt, sizeof(salt), entry.offset + salt_offset);
    read_exact_remote(remote, encrypted_root, sizeof(encrypted_root),
                      entry.offset + salt_offset + kAeaMainSaltSize);
    AeaRoot root = decrypt_root_header(header, entry.size, BytesView(salt, sizeof(salt)),
                                       BytesView(encrypted_root, sizeof(encrypted_root)),
                                       symmetric_key);
    root.cluster_offset = entry.offset + cluster_offset;
    return root;
}

AeaRoot decrypt_root_header(const AeaHeader& header, uint64_t encrypted_size,
                            BytesView main_salt, BytesView encrypted_root,
                            BytesView symmetric_key) {
    if (symmetric_key.empty()) bail("empty AEA symmetric key");
    if (main_salt.size() != kAeaMainSaltSize || encrypted_root.size() != kAeaEncryptedRootSize)
        bail("invalid AEA root header size");
    Bytes info = info_with_index("AEA_AMK", header.profile_and_scrypt_strength);
    SecretBytes main_key(crypto::hkdf_sha256(symmetric_key, main_salt, info, symmetric_key.size()));
    SecretBytes root_key(crypto::hkdf_sha256(main_key, {}, view(std::string_view("AEA_RHEK")), 80));

    BytesView expected_mac = encrypted_root.subspan(0, 32);
    BytesView ciphertext = encrypted_root.subspan(32, 48);
    BytesView cluster_mac = encrypted_root.subspan(80, 32);
    crypto::HmacSha256 mac(BytesView(root_key).subspan(0, 32));
    mac.update(cluster_mac);
    mac.update(header.auth_data);
    mac.update(ciphertext);
    uint8_t salt_size[8];
    store_le64(salt_size, cluster_mac.size() + header.auth_data.size());
    mac.update(salt_size, 8);
    auto digest = mac.finish();
    if (!crypto::constant_time_equal(digest, expected_mac))
        bail("AEA root header failed authentication");

    SecretBytes plain(Bytes(ciphertext.begin(), ciphertext.end()));
    aes_ctr(root_key, plain.get());
    const uint64_t file_size = le64(plain.data());
    const uint64_t actual_encrypted_size = le64(plain.data() + 8);
    const uint32_t segment_size = le32(plain.data() + 16);
    const uint32_t segments_per_cluster = le32(plain.data() + 20);
    if (file_size == 0 || file_size > uint64_t(INT64_MAX))
        bail(ipa::fmt("invalid AEA output size {}", file_size));
    if (actual_encrypted_size != encrypted_size)
        bail(ipa::fmt("AEA encrypted size is {}, expected {}", actual_encrypted_size,
                         encrypted_size));
    if (segment_size == 0 || segments_per_cluster == 0) bail("AEA has an invalid segment layout");
    if (plain[24] != 'e' || plain[25] != 2) bail("unsupported AEA encoding");
    AeaRoot root;
    root.file_size = file_size;
    root.segment_size = segment_size;
    root.segments_per_cluster = segments_per_cluster;
    std::copy(cluster_mac.begin(), cluster_mac.end(), root.cluster_mac.begin());
    root.main_key = std::move(main_key);
    return root;
}

AeaIndex index_remote_clusters(RandomAccess& remote, ArchiveEntry entry, const AeaRoot& root) {
    if (entry.offset > UINT64_MAX - entry.size || entry.offset + entry.size > remote.size())
        bail("AEA archive entry exceeds remote image");
    const uint64_t entry_end = entry.offset + entry.size;
    if (root.cluster_offset < entry.offset || root.cluster_offset > entry_end)
        bail("AEA cluster offset exceeds archive entry");
    if (root.segment_size == 0 || root.segments_per_cluster == 0)
        bail("AEA has an invalid segment layout");
    const uint64_t segment_count =
        root.file_size / root.segment_size + (root.file_size % root.segment_size != 0);
    if (segment_count > 10000000) bail("AEA segment count is too large");
    AeaIndex index;
    index.segments.resize(size_t(segment_count));
    const uint64_t cluster_segments = root.segments_per_cluster;
    const uint64_t encrypted_headers_size = cluster_segments * 40;
    const uint64_t header_size = cluster_segments * 72 + 32;
    if (header_size > (16u << 20) || header_size > entry.size) bail("AEA cluster header is too large");

    std::array<uint8_t, 32> cluster_mac = root.cluster_mac;
    uint64_t offset = root.cluster_offset;
    uint64_t output_size = 0;
    uint32_t cluster_index = 0;
    Bytes header_data(static_cast<size_t>(header_size));
    while (output_size < root.file_size) {
        op::check();
        if (offset > entry_end || header_size > entry_end - offset)
            bail("AEA cluster header extends beyond encrypted image");
        read_exact_remote(remote, header_data.data(), header_data.size(), offset);
        SecretBytes cluster_key = derive_aea_cluster_key(root.main_key, cluster_index);
        SecretBytes header_key = derive_aea_header_key(cluster_key, view(std::string_view("AEA_CHEK")));
        BytesView all(header_data);
        BytesView encrypted_headers = all.subspan(0, size_t(encrypted_headers_size));
        BytesView next_cluster_mac = all.subspan(size_t(encrypted_headers_size), 32);
        BytesView segment_mac_data = all.subspan(size_t(encrypted_headers_size) + 32);
        with_context_lazy([&] { return ipa::fmt("AEA cluster {} failed authentication",
                                                   cluster_index); },
                          [&] {
                              verify_aea_mac(BytesView(header_key).subspan(0, 32),
                                             encrypted_headers,
                                             {next_cluster_mac, segment_mac_data}, cluster_mac);
                          });
        Bytes plain(encrypted_headers.begin(), encrypted_headers.end());
        aes_ctr(header_key, plain);
        uint64_t data_offset = offset + header_size;
        for (uint64_t segment_index = 0; segment_index < cluster_segments; ++segment_index) {
            const uint8_t* record = &plain[size_t(segment_index * 40)];
            const uint32_t decompressed_size = le32(record);
            const uint32_t compressed_size = le32(record + 4);
            if (decompressed_size == 0) {
                if (compressed_size != 0)
                    bailf("AEA cluster {} segment {} has compressed data without output",
                          cluster_index, segment_index);
                continue;
            }
            if (decompressed_size > root.segment_size || compressed_size == 0)
                bailf("AEA cluster {} segment {} has invalid sizes", cluster_index, segment_index);
            if (data_offset > entry_end || compressed_size > entry_end - data_offset)
                bailf("AEA cluster {} segment {} exceeds encrypted image", cluster_index,
                      segment_index);
            const uint64_t global_index = uint64_t(cluster_index) * cluster_segments + segment_index;
            if (global_index >= index.segments.size())
                bailf("AEA cluster {} segment {} is outside declared output", cluster_index,
                      segment_index);
            const uint64_t output_offset = global_index * root.segment_size;
            if (output_offset + decompressed_size > root.file_size)
                bailf("AEA cluster {} segment {} exceeds declared output", cluster_index,
                      segment_index);
            AeaSegment& segment = index.segments[size_t(global_index)];
            segment.present = true;
            segment.input_offset = data_offset;
            segment.output_offset = output_offset;
            segment.compressed_size = compressed_size;
            segment.decompressed_size = decompressed_size;
            std::memcpy(segment.checksum.data(), record + 8, 32);
            std::memcpy(segment.mac.data(), &segment_mac_data[size_t(segment_index * 32)], 32);
            segment.cluster = cluster_index;
            segment.index = uint32_t(segment_index);
            data_offset += compressed_size;
            output_size += decompressed_size;
            if (output_size > root.file_size) bail("AEA segment data exceeds declared output size");
        }
        offset = data_offset;
        std::copy(next_cluster_mac.begin(), next_cluster_mac.end(), cluster_mac.begin());
        if (cluster_index == UINT32_MAX) bail("AEA cluster count overflow");
        ++cluster_index;
    }
    return index;
}

// --- keys / MACs / segments ---------------------------------------------------------
SecretBytes derive_aea_cluster_key(BytesView main_key, uint32_t cluster_index) {
    return SecretBytes(crypto::hkdf_sha256(main_key, {}, info_with_index("AEA_CK", cluster_index),
                                           main_key.size()));
}

SecretBytes derive_aea_header_key(BytesView key, BytesView info) {
    return SecretBytes(crypto::hkdf_sha256(key, {}, info, 80));
}

void verify_aea_mac(BytesView key, BytesView data, const std::vector<BytesView>& salt_parts,
                    BytesView expected) {
    crypto::HmacSha256 mac(key);
    uint64_t salt_size = 0;
    for (BytesView salt : salt_parts) {
        mac.update(salt);
        salt_size += salt.size();
    }
    mac.update(data);
    uint8_t size_bytes[8];
    store_le64(size_bytes, salt_size);
    mac.update(size_bytes, 8);
    auto digest = mac.finish();
    if (!crypto::constant_time_equal(digest, expected)) bail("AEA MAC mismatch");
}

Bytes decode_aea_segment(BytesView main_key, const AeaSegment& segment, BytesView encrypted) {
    if (encrypted.size() != segment.compressed_size) bail("AEA segment size mismatch");
    SecretBytes cluster_key = derive_aea_cluster_key(main_key, segment.cluster);
    SecretBytes segment_key =
        derive_aea_header_key(cluster_key, info_with_index("AEA_SK", segment.index));
    with_context_lazy(
        [&] {
            return ipa::fmt("AEA cluster {} segment {} failed authentication", segment.cluster,
                               segment.index);
        },
        [&] { verify_aea_mac(BytesView(segment_key).subspan(0, 32), encrypted, {}, segment.mac); });
    Bytes compressed(encrypted.begin(), encrypted.end());
    aes_ctr(segment_key, compressed);
    Bytes decoded;
    if (segment.compressed_size == segment.decompressed_size) {
        decoded = std::move(compressed);
    } else {
        decoded = with_context_lazy(
            [&] {
                return ipa::fmt("decompress AEA cluster {} segment {}", segment.cluster,
                                   segment.index);
            },
            [&] {
                // Exact capacity: decoded segments sit in the 64-entry cache.
                Bytes out;
                out.reserve(segment.decompressed_size);
                lzfse_decode(compressed, out, segment.decompressed_size);
                return out;
            });
    }
    if (decoded.size() != segment.decompressed_size)
        bailf("AEA cluster {} segment {} decoded to {} bytes, expected {}", segment.cluster,
              segment.index, decoded.size(), segment.decompressed_size);
    auto digest = crypto::sha256(decoded);
    if (std::memcmp(digest.data(), segment.checksum.data(), 32) != 0)
        bailf("AEA cluster {} segment {} failed checksum verification", segment.cluster,
              segment.index);
    return decoded;
}

// --- AeaReader --------------------------------------------------------------------
std::shared_ptr<AeaReader> AeaReader::open(std::shared_ptr<RandomAccess> remote,
                                           ArchiveEntry entry) {
    AeaHeader header = read_remote_header(*remote, entry);
    SecretBytes symmetric_key = header.resolve_symmetric_key();
    AeaRoot root = read_remote_root(*remote, entry, header, symmetric_key);
    AeaIndex index = index_remote_clusters(*remote, entry, root);
    return std::make_shared<AeaReader>(std::move(remote), std::move(root), std::move(index));
}

AeaReader::AeaReader(std::shared_ptr<RandomAccess> remote, AeaRoot root, AeaIndex index)
    : remote_(std::move(remote)), root_(std::move(root)), index_(std::move(index)) {}

// Deviation (performance): the Rust reader issued one ranged GET per segment.
// When segments are missed in ascending order (file data), the encrypted bytes
// of the following segments are fetched in the same request (2, 4, then up to
// kReadAheadSegments segments, skipping cluster headers between them). Random
// access (APFS metadata) still fetches single segments. Each segment is still
// authenticated and checksummed on its own when it is decoded.
// Fetches the encrypted bytes of segments [first, last] (ascending, present,
// gaps checked by the caller) in one ranged read into prefetched_.
void AeaReader::fetch_run(size_t first_index, size_t last_index) {
    const AeaSegment& first = index_.segments[first_index];
    const AeaSegment& last = index_.segments[last_index];
    Bytes run(size_t(last.input_offset + last.compressed_size - first.input_offset));
    read_exact_remote(*remote_, run.data(), run.size(), first.input_offset);
    for (size_t index = first_index; index <= last_index; ++index) {
        const AeaSegment& item = index_.segments[index];
        const size_t at = size_t(item.input_offset - first.input_offset);
        prefetched_.insert_or_assign(
            index, Bytes(run.begin() + at, run.begin() + at + item.compressed_size));
    }
}

// Extends a run of segments starting at `first_index` while the next segment
// follows closely in the remote image, up to `limit` segments.
size_t AeaReader::run_end(size_t first_index, size_t limit, size_t bound) const {
    const AeaSegment& first = index_.segments[first_index];
    uint64_t end = first.input_offset + first.compressed_size;
    size_t last = first_index;
    while (last + 1 - first_index < limit && last + 1 <= bound) {
        const AeaSegment& next = index_.segments[last + 1];
        if (!next.present || next.input_offset < end || next.input_offset - end > kMaxReadAheadGap ||
            next.input_offset + next.compressed_size - first.input_offset > kMaxReadAheadBytes)
            break;
        end = next.input_offset + next.compressed_size;
        ++last;
    }
    return last;
}

// Deviation (performance): the Rust reader issued one ranged GET per segment.
// Here (a) a read spanning several missing segments fetches them in one
// request (prefetch_span), and (b) when segments are accessed in ascending
// order the next 1, 3, then 3 following segments are fetched with the missed
// one. Every segment is still authenticated and checksummed when decoded.
Bytes AeaReader::encrypted_segment(size_t segment_index) {
    if (auto found = prefetched_.find(segment_index); found != prefetched_.end()) {
        Bytes encrypted = std::move(found->second);
        prefetched_.erase(found);
        return encrypted;
    }
    prefetched_.clear();
    const size_t limit =
        sequential_run_ > 0
            ? std::min<size_t>(kReadAheadSegments,
                               size_t(2) << std::min<size_t>(sequential_run_ - 1, 1))
            : 1;
    const size_t last = run_end(segment_index, limit, index_.segments.size() - 1);
    if (last == segment_index) {
        const AeaSegment& first = index_.segments[segment_index];
        Bytes encrypted(first.compressed_size);
        read_exact_remote(*remote_, encrypted.data(), encrypted.size(), first.input_offset);
        return encrypted;
    }
    fetch_run(segment_index, last);
    Bytes encrypted = std::move(prefetched_[segment_index]);
    prefetched_.erase(segment_index);
    return encrypted;
}

void AeaReader::prefetch_span(size_t first_index, size_t last_index) {
    size_t missing = 0;
    for (size_t index = first_index; index <= last_index; ++index)
        if (!cache_.count(index) && !prefetched_.count(index)) ++missing;
    if (missing < 2) return;
    prefetched_.clear();
    for (size_t index = first_index; index <= last_index;) {
        if (cache_.count(index) || !index_.segments[index].present) {
            ++index;
            continue;
        }
        size_t last = run_end(index, SIZE_MAX, last_index);
        while (last > index && cache_.count(last)) --last;
        fetch_run(index, last);
        index = last + 1;
    }
}

const Bytes& AeaReader::segment(size_t segment_index) {
    if (segment_index != last_access_) {
        const bool next = last_access_ != SIZE_MAX && segment_index == last_access_ + 1;
        sequential_run_ = next ? sequential_run_ + 1 : 0;
        last_access_ = segment_index;
    }
    if (auto found = cache_.find(segment_index); found != cache_.end()) {
        cache_order_.splice(cache_order_.end(), cache_order_, found->second.second);
        return found->second.first;
    }
    if (segment_index >= index_.segments.size() || !index_.segments[segment_index].present)
        bail(ipa::fmt("AEA segment {} is missing", segment_index));
    const AeaSegment& segment = index_.segments[segment_index];
    Bytes encrypted = encrypted_segment(segment_index);
    Bytes decoded = decode_aea_segment(root_.main_key, segment, encrypted);
    ++segments_decoded_;
    if (cache_order_.size() == kAeaDecodedSegmentCacheCount) {
        cache_.erase(cache_order_.front());
        cache_order_.pop_front();
    }
    auto position = cache_order_.insert(cache_order_.end(), segment_index);
    return cache_.emplace(segment_index, std::make_pair(std::move(decoded), position))
        .first->second.first;
}

size_t AeaReader::read_at(uint64_t offset, uint8_t* buffer, size_t size) {
    if (size == 0 || offset >= root_.file_size) return 0;
    const size_t wanted = size_t(std::min<uint64_t>(size, root_.file_size - offset));
    const size_t first_segment = size_t(offset / root_.segment_size);
    const size_t last_segment = size_t((offset + wanted - 1) / root_.segment_size);
    if (last_segment > first_segment && last_segment < index_.segments.size() &&
        last_segment - first_segment < kMaxSpanSegments)
        prefetch_span(first_segment, last_segment);
    size_t written = 0;
    while (written < wanted) {
        op::check();
        const uint64_t position = offset + written;
        const size_t segment_index = size_t(position / root_.segment_size);
        const Bytes& decoded = segment(segment_index);
        const AeaSegment& info = index_.segments[segment_index];
        if (position < info.output_offset) bail("AEA segment has an invalid output offset");
        const uint64_t inside = position - info.output_offset;
        if (inside >= decoded.size())
            bail(ipa::fmt("AEA segment {} has an invalid output offset", segment_index));
        const size_t count = std::min<size_t>(wanted - written, decoded.size() - size_t(inside));
        std::memcpy(buffer + written, decoded.data() + inside, count);
        written += count;
    }
    return written;
}

}  // namespace ipa::assets::detail
