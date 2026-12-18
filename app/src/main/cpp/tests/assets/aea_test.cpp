// AEA1 parsing, FCS key unwrap and authenticated segment decoding (ports of the
// ipatool-rs sap_aea.rs tests plus the remote reader).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>

#include "assets/sap_aea.h"
#include "assets/sap_remote.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/io.h"
#include "core/operation.h"
#include "platform/host/host_platform.h"
#include "tests/assets/local_server.h"
#include "tests/assets/vectors.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::assets::detail;
using ipa::test::assets::LocalServer;

namespace {

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

Bytes metadata_record(std::string_view key, std::string_view value) {
    Bytes out;
    put_le32(out, uint32_t(4 + key.size() + 1 + value.size()));
    append(out, key);
    out.push_back(0);
    append(out, value);
    return out;
}

Bytes info(std::string_view label, uint32_t index) {
    Bytes out = to_bytes(label);
    put_le32(out, index);
    return out;
}

void ctr(BytesView key80, MutableBytesView data) {
    crypto::aes_ctr_apply(key80.subspan(32, 32), key80.subspan(64, 16), data);
}

// --- RFC 9180 base-mode sender for DHKEM(P-256)/HKDF-SHA256/AES-256-GCM ------
Bytes labeled_extract(BytesView suite, BytesView salt, std::string_view label, BytesView ikm) {
    Bytes input = to_bytes(std::string_view("HPKE-v1"));
    append(input, suite);
    append(input, label);
    append(input, ikm);
    return crypto::hkdf_sha256_extract(salt, input);
}

Bytes labeled_expand(BytesView suite, BytesView prk, std::string_view label, BytesView context,
                     size_t length) {
    Bytes input;
    put_be16(input, uint16_t(length));
    append(input, std::string_view("HPKE-v1"));
    append(input, suite);
    append(input, label);
    append(input, context);
    return crypto::hkdf_sha256_expand(prk, input, length);
}

std::pair<Bytes, Bytes> hpke_seal(BytesView recipient_public, BytesView ephemeral_scalar,
                                  BytesView plaintext) {
    const Bytes kem_suite = {'K', 'E', 'M', 0x00, 0x10};
    const Bytes suite = {'H', 'P', 'K', 'E', 0x00, 0x10, 0x00, 0x01, 0x00, 0x02};
    Bytes encapsulation = crypto::p256_public_key(ephemeral_scalar);
    Bytes dh = crypto::p256_ecdh(ephemeral_scalar, recipient_public);
    Bytes kem_context = encapsulation;
    append(kem_context, recipient_public);
    Bytes eae_prk = labeled_extract(kem_suite, {}, "eae_prk", dh);
    Bytes shared = labeled_expand(kem_suite, eae_prk, "shared_secret", kem_context, 32);
    Bytes context = {0x00};
    append(context, labeled_extract(suite, {}, "psk_id_hash", {}));
    append(context, labeled_extract(suite, {}, "info_hash", {}));
    Bytes secret = labeled_extract(suite, shared, "secret", {});
    Bytes key = labeled_expand(suite, secret, "key", context, 32);
    Bytes nonce = labeled_expand(suite, secret, "base_nonce", context, 12);
    return {encapsulation, crypto::aes_gcm_encrypt(key, nonce, plaintext, {})};
}

// PKCS#8 PrivateKeyInfo for a P-256 scalar, including the optional public key
// like p256's to_pkcs8_pem().
std::string pkcs8_pem(BytesView scalar) {
    Bytes public_key = crypto::p256_public_key(scalar);
    Bytes ec = {0x30, 0x6b, 0x02, 0x01, 0x01, 0x04, 0x20};
    append(ec, scalar);
    append(ec, Bytes{0xa1, 0x44, 0x03, 0x42, 0x00});
    append(ec, public_key);
    Bytes der = {0x30, 0x81, 0x87, 0x02, 0x01, 0x00, 0x30, 0x13, 0x06, 0x07, 0x2a, 0x86, 0x48,
                 0xce, 0x3d, 0x02, 0x01, 0x06, 0x08, 0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01,
                 0x07, 0x04, 0x6d};
    append(der, ec);
    std::string body = base64_encode(der);
    std::string pem = "-----BEGIN PRIVATE KEY-----\n";
    for (size_t i = 0; i < body.size(); i += 64) pem += body.substr(i, 64) + "\n";
    return pem + "-----END PRIVATE KEY-----\n";
}

struct SingleSegmentImage {
    AeaRoot root;
    Bytes image;
};

// Port of the Rust fixture: one cluster holding one stored segment.
SingleSegmentImage single_segment_image(std::string_view payload) {
    SingleSegmentImage fixture;
    AeaRoot& root = fixture.root;
    root.file_size = payload.size();
    root.segment_size = uint32_t(payload.size());
    root.segments_per_cluster = 1;
    root.cluster_offset = 0;
    root.main_key = SecretBytes(Bytes(32, 7));
    SecretBytes cluster_key = derive_aea_cluster_key(root.main_key, 0);
    SecretBytes header_key =
        derive_aea_header_key(cluster_key, view(std::string_view("AEA_CHEK")));
    Bytes& image = fixture.image;
    image.assign(104 + payload.size(), 0);
    store_le32(&image[0], uint32_t(payload.size()));
    store_le32(&image[4], uint32_t(payload.size()));
    auto digest = crypto::sha256(view(payload));
    std::memcpy(&image[8], digest.data(), 32);
    std::memcpy(&image[104], payload.data(), payload.size());
    SecretBytes segment_key = derive_aea_header_key(cluster_key, info("AEA_SK", 0));
    ctr(segment_key, MutableBytesView(image).subspan(104));
    crypto::HmacSha256 segment_mac(BytesView(segment_key).first(32));
    segment_mac.update(BytesView(image).subspan(104));
    Bytes zero(8, 0);
    segment_mac.update(zero);
    auto mac = segment_mac.finish();
    std::memcpy(&image[72], mac.data(), 32);
    ctr(header_key, MutableBytesView(image).first(40));
    crypto::HmacSha256 header_mac(BytesView(header_key).first(32));
    header_mac.update(BytesView(image).subspan(40, 64));
    header_mac.update(BytesView(image).first(40));
    Bytes size;
    put_le64(size, 64);
    header_mac.update(size);
    root.cluster_mac = header_mac.finish();
    return fixture;
}

}  // namespace

TEST(aea_parses_bounded_metadata_and_fcs_url) {
    Bytes bytes =
        metadata_record("com.apple.wkms.fcs-key-url", "https://wkms-public.apple.com/key");
    append(bytes, metadata_record("com.apple.wkms.fcs-response", "{}"));
    AeaHeader header;
    header.profile_and_scrypt_strength = 1;
    header.metadata = parse_aea_metadata(bytes);
    header.auth_data = bytes;
    Url url = header.fcs_key_url();
    CHECK_EQ(std::string(url.host()), std::string("wkms-public.apple.com"));
    CHECK_EQ(to_string(header.fcs_response()), std::string("{}"));
    const uint8_t prefix[12] = {'A', 'E', 'A', '1', 1, 0, 0, 0, 0, 0, 0, 0};
    CHECK_EQ(validate_aea_prefix(prefix), size_t(0));
}

TEST(aea_rejects_bad_profile_record_and_key_url) {
    const uint8_t zero[12] = {};
    CHECK_EQ(error_text([&] { validate_aea_prefix(zero); }), std::string("invalid AEA magic"));
    uint8_t prefix[12] = {'A', 'E', 'A', '1', 1, 0, 0, 0, 0, 0, 0x20, 0};
    CHECK_EQ(error_text([&] { validate_aea_prefix(prefix); }),
             std::string("AEA authentication data is too large: 2097152"));
    prefix[10] = 0;
    CHECK_EQ(validate_aea_prefix(prefix), size_t(0));
    prefix[4] = 2;
    CHECK_EQ(error_text([&] { validate_aea_prefix(prefix); }),
             std::string("unsupported AEA profile 2"));
    CHECK_EQ(error_text([&] { parse_aea_metadata(Bytes{32, 0, 0, 0, 1, 2, 3, 4}); }),
             std::string("invalid AEA metadata record length 32"));
    CHECK_EQ(error_text([&] { parse_aea_metadata(Bytes{1, 0}); }),
             std::string("read AEA metadata length: truncated record"));
    CHECK_EQ(error_text([&] { parse_aea_metadata(Bytes{6, 0, 0, 0, 'k', 'v'}); }),
             std::string("invalid AEA metadata record"));
    AeaHeader header;
    header.metadata["com.apple.wkms.fcs-key-url"] =
        to_bytes(std::string_view("https://example.com/key"));
    CHECK_EQ(error_text([&] { header.fcs_key_url(); }),
             std::string("invalid Apple FCS key URL \"https://example.com/key\""));
    header.metadata["com.apple.wkms.fcs-key-url"] =
        to_bytes(std::string_view("http://wkms-public.apple.com/key"));
    CHECK_THROWS(header.fcs_key_url());
    header.metadata.clear();
    CHECK_EQ(error_text([&] { header.fcs_key_url(); }),
             std::string("AEA metadata does not contain an FCS key URL"));
    CHECK_EQ(error_text([&] { header.fcs_response(); }),
             std::string("AEA metadata does not contain an FCS response"));
}

TEST(aea_unwraps_fcs_hpke_key_and_rejects_tampering) {
    Bytes scalar(32, 7);
    Bytes ephemeral(32, 9);
    std::string pem = pkcs8_pem(scalar);
    auto [encapsulation, wrapped] =
        hpke_seal(crypto::p256_public_key(scalar), ephemeral, Bytes(32, 0x42));
    auto response = [](BytesView enc, BytesView key) {
        return to_bytes(std::format("{{\"enc-request\":\"{}\",\"wrapped-key\":\"{}\"}}",
                                    base64_encode(enc), base64_encode(key)));
    };
    AeaHeader header;
    header.profile_and_scrypt_strength = 1;
    header.metadata["com.apple.wkms.fcs-response"] = response(encapsulation, wrapped);
    CHECK(Bytes(header.unwrap_fcs_key(view(pem)).get()) == Bytes(32, 0x42));
    std::string embedded = std::string("\0prefix\0", 8) + pem + std::string("\0suffix", 7);
    CHECK(Bytes(header.unwrap_fcs_key(view(embedded)).get()) == Bytes(32, 0x42));

    Bytes tampered = wrapped;
    tampered[0] ^= 1;
    header.metadata["com.apple.wkms.fcs-response"] = response(encapsulation, tampered);
    CHECK_EQ(error_text([&] { header.unwrap_fcs_key(view(pem)); }),
             std::string("unwrap AEA symmetric key"));
    Bytes off_curve = encapsulation;
    off_curve[64] ^= 1;
    header.metadata["com.apple.wkms.fcs-response"] = response(off_curve, wrapped);
    CHECK_EQ(error_text([&] { header.unwrap_fcs_key(view(pem)); }),
             std::string("invalid AEA FCS encapsulation"));
    header.metadata["com.apple.wkms.fcs-response"] =
        to_bytes(std::string_view("{\"enc-request\":1}"));
    CHECK(error_text([&] { header.unwrap_fcs_key(view(pem)); })
              .starts_with("parse AEA FCS response"));
    CHECK_EQ(error_text([&] { header.unwrap_fcs_key(view(std::string_view("no pem here"))); }),
             std::string("Apple FCS key response is not PEM encoded"));
    std::string ec_label = "-----BEGIN EC PRIVATE KEY-----\nAA==\n-----END EC PRIVATE KEY-----\n";
    CHECK_EQ(error_text([&] { header.unwrap_fcs_key(view(ec_label)); }),
             std::string("unsupported Apple FCS PEM label \"EC PRIVATE KEY\""));
    std::string no_end = "-----BEGIN PRIVATE KEY-----\nAA==\n";
    CHECK_EQ(error_text([&] { header.unwrap_fcs_key(view(no_end)); }),
             std::string("Apple FCS key response has no PEM end marker"));
}

TEST(aea_authenticates_and_decrypts_root_header) {
    AeaHeader header;
    header.profile_and_scrypt_strength = 1;
    header.auth_data = to_bytes(std::string_view("fixture-auth-data"));
    Bytes salt(kAeaMainSaltSize, 0x12);
    Bytes symmetric_key(32, 0x34);
    Bytes main_key = crypto::hkdf_sha256(symmetric_key, salt, info("AEA_AMK", 1), 32);
    Bytes root_key = crypto::hkdf_sha256(main_key, {}, view(std::string_view("AEA_RHEK")), 80);
    Bytes encrypted(kAeaEncryptedRootSize, 0);
    store_le64(&encrypted[32], 8192);
    store_le64(&encrypted[40], 4096);
    store_le32(&encrypted[48], 4096);
    store_le32(&encrypted[52], 2);
    encrypted[56] = 'e';
    encrypted[57] = 2;
    std::fill(encrypted.begin() + 80, encrypted.end(), 0x56);
    ctr(root_key, MutableBytesView(encrypted).subspan(32, 48));
    crypto::HmacSha256 mac(BytesView(root_key).first(32));
    mac.update(BytesView(encrypted).subspan(80));
    mac.update(header.auth_data);
    mac.update(BytesView(encrypted).subspan(32, 48));
    Bytes size;
    put_le64(size, 32 + header.auth_data.size());
    mac.update(size);
    auto digest = mac.finish();
    std::memcpy(encrypted.data(), digest.data(), 32);

    AeaRoot root = decrypt_root_header(header, 4096, salt, encrypted, symmetric_key);
    CHECK_EQ(root.file_size, uint64_t(8192));
    CHECK_EQ(root.segment_size, uint32_t(4096));
    CHECK_EQ(root.segments_per_cluster, uint32_t(2));
    CHECK(std::all_of(root.cluster_mac.begin(), root.cluster_mac.end(),
                      [](uint8_t byte) { return byte == 0x56; }));
    CHECK(Bytes(root.main_key.get()) == main_key);
    CHECK_EQ(error_text([&] { decrypt_root_header(header, 4097, salt, encrypted, symmetric_key); }),
             std::string("AEA encrypted size is 4096, expected 4097"));
    CHECK_EQ(error_text([&] { decrypt_root_header(header, 4096, salt, encrypted, {}); }),
             std::string("empty AEA symmetric key"));
    encrypted[32] ^= 1;
    CHECK_EQ(error_text([&] { decrypt_root_header(header, 4096, salt, encrypted, symmetric_key); }),
             std::string("AEA root header failed authentication"));
}

TEST(aea_indexes_authenticated_cluster_and_reads_segments) {
    SingleSegmentImage fixture = single_segment_image("data");
    auto remote = std::make_shared<MemoryRandomAccess>(fixture.image);
    AeaIndex index = index_remote_clusters(*remote, ArchiveEntry{0, 108}, fixture.root);
    CHECK_EQ(index.segments.size(), size_t(1));
    const AeaSegment& segment = index.segments[0];
    CHECK(segment.present);
    CHECK_EQ(segment.input_offset, uint64_t(104));
    CHECK_EQ(segment.output_offset, uint64_t(0));
    CHECK_EQ(segment.compressed_size, uint32_t(4));
    CHECK_EQ(segment.decompressed_size, uint32_t(4));

    AeaReader reader(remote, std::move(fixture.root), std::move(index));
    uint8_t decoded[4];
    CHECK_EQ(reader.read_at(0, decoded, 4), size_t(4));
    CHECK(std::memcmp(decoded, "data", 4) == 0);
    CHECK_EQ(reader.read_at(1, decoded, 4), size_t(3));
    CHECK(std::memcmp(decoded, "ata", 3) == 0);
    CHECK_EQ(reader.read_at(2, decoded, 4), size_t(2));
    CHECK_EQ(reader.read_at(4, decoded, 4), size_t(0));
    CHECK_EQ(reader.segments_decoded(), size_t(1));
}

TEST(aea_index_rejects_tampered_cluster_header) {
    SingleSegmentImage fixture = single_segment_image("data");
    fixture.image[0] ^= 1;
    MemoryRandomAccess remote(fixture.image);
    CHECK_EQ(error_text([&] { index_remote_clusters(remote, ArchiveEntry{0, 108}, fixture.root); }),
             std::string("AEA cluster 0 failed authentication: AEA MAC mismatch"));
    CHECK_EQ(error_text([&] { index_remote_clusters(remote, ArchiveEntry{0, 200}, fixture.root); }),
             std::string("AEA archive entry exceeds remote image"));
}

TEST(aea_decodes_authenticated_plain_and_lzfse_segments) {
    Bytes main_key(32, 7);
    Bytes zeros_stream = fs::read_file(ipa::test::data_path("assets/zeros.lzfse"));
    for (int variant = 0; variant < 2; ++variant) {
        Bytes original = variant == 0 ? to_bytes(std::string_view("data")) : Bytes(200000, 0);
        Bytes compressed = variant == 0 ? original : zeros_stream;
        SecretBytes cluster_key = derive_aea_cluster_key(main_key, 0);
        SecretBytes segment_key = derive_aea_header_key(cluster_key, info("AEA_SK", 0));
        ctr(segment_key, compressed);
        crypto::HmacSha256 mac(BytesView(segment_key).first(32));
        mac.update(compressed);
        Bytes zero(8, 0);
        mac.update(zero);
        AeaSegment segment;
        segment.present = true;
        segment.compressed_size = uint32_t(compressed.size());
        segment.decompressed_size = uint32_t(original.size());
        segment.checksum = crypto::sha256(original);
        segment.mac = mac.finish();
        CHECK(decode_aea_segment(main_key, segment, compressed) == original);
        AeaSegment wrong = segment;
        wrong.checksum[0] ^= 1;
        CHECK_EQ(error_text([&] { decode_aea_segment(main_key, wrong, compressed); }),
                 std::string("AEA cluster 0 segment 0 failed checksum verification"));
        compressed[0] ^= 1;
        CHECK_EQ(error_text([&] { decode_aea_segment(main_key, segment, compressed); }),
                 std::string("AEA cluster 0 segment 0 failed authentication: AEA MAC mismatch"));
    }
}

TEST(aea_fetch_fcs_key_keeps_status_and_size_limits) {
    ipa::host::ensure_curl_client();
    struct Case {
        std::string reply;
        std::string error;  // empty: succeeds
    };
    const Case cases[] = {
        {"HTTP/1.1 200 OK\r\nContent-Length: 18\r\nConnection: close\r\n\r\nfixture-public-key", ""},
        {"HTTP/1.1 503 Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
         "Apple FCS key server returned HTTP 503 Service Unavailable"},
        // One body byte: the host curl client reports headers with the first body
        // chunk (reqwest exposed them before any body was read).
        {"HTTP/1.1 200 OK\r\nContent-Length: 65537\r\nConnection: close\r\n\r\nx",
         "Apple FCS key response is too large"},
        {"HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/plain\r\nContent-Length: 0\r\n"
         "Connection: close\r\n\r\n",
         "download Apple FCS key: Apple FCS redirect is not HTTPS"},
    };
    for (const Case& item : cases) {
        LocalServer server(1, [&](const std::string&, int) { return item.reply; });
        op::Operation operation;
        std::string error;
        SecretBytes key;
        try {
            key = operation.run(
                [&] { return fetch_fcs_key(Url::parse(server.url("/fixture-key"))); });
        } catch (const Error& failure) {
            error = failure.full();
        }
        CHECK_EQ(error, item.error);
        if (item.error.empty()) CHECK_EQ(to_string(key), std::string("fixture-public-key"));
    }
}

TEST(aea_fetch_fcs_key_cancels_a_stalled_body) {
    ipa::host::ensure_curl_client();
    std::atomic<bool> ready{false};
    std::atomic<bool> release{false};
    LocalServer server(1, [&](const std::string&, int fd) {
        std::string head = "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\npart";
        (void)::write(fd, head.data(), head.size());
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
        operation.run([&] { return fetch_fcs_key(Url::parse(server.url("/fixture-key"))); });
    } catch (const Error& error) {
        cancelled = op::is_cancellation(error);
    }
    CHECK(cancelled);
    CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(2));
    release = true;
    cancel.join();
}

TEST(aea_reader_over_http_ranges) {
    // Port of indexes_authenticated_cluster_from_remote_image: the index and
    // reader go through RemoteFile and verified HTTP ranges.
    ipa::host::ensure_curl_client();
    SingleSegmentImage fixture = single_segment_image("data");
    std::string image = to_string(fixture.image);
    LocalServer server(8, [&](const std::string& head, int) {
        return ipa::test::assets::range_reply(head, image);
    });
    auto remote = RemoteFile::open(server.url("/image"));
    CHECK_EQ(remote->size(), uint64_t(108));
    AeaIndex index = index_remote_clusters(*remote, ArchiveEntry{0, 108}, fixture.root);
    AeaReader reader(remote, std::move(fixture.root), std::move(index));
    CHECK_EQ(to_string(reader.read_bytes_at(0, 4)), std::string("data"));
    CHECK_EQ(to_string(reader.read_bytes_at(2, 2)), std::string("ta"));
    // Probe + one read-ahead window cover the whole 108-byte image.
    CHECK(remote->request_count() <= 3);
}

namespace {

// Counts positional reads against an in-memory image.
class CountingAccess final : public RandomAccess {
public:
    explicit CountingAccess(Bytes data) : inner_(std::move(data)) {}
    uint64_t size() const override { return inner_.size(); }
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override {
        ++reads;
        bytes += size;
        return inner_.read_at(offset, buffer, size);
    }
    size_t reads = 0;
    uint64_t bytes = 0;

private:
    MemoryRandomAccess inner_;
};

// Multi-cluster image of stored segments (layout as produced by Apple's
// encoder: [cluster header][segment data...] per cluster).
SingleSegmentImage multi_cluster_image(const Bytes& payload, uint32_t segment_size,
                                       uint32_t segments_per_cluster) {
    SingleSegmentImage fixture;
    AeaRoot& root = fixture.root;
    root.file_size = payload.size();
    root.segment_size = segment_size;
    root.segments_per_cluster = segments_per_cluster;
    root.main_key = SecretBytes(Bytes(32, 3));
    const size_t segments = (payload.size() + segment_size - 1) / segment_size;
    const size_t clusters = (segments + segments_per_cluster - 1) / segments_per_cluster;
    std::vector<Bytes> blobs(clusters);
    std::array<uint8_t, 32> next_mac{};
    for (size_t c = clusters; c-- > 0;) {
        SecretBytes cluster_key = derive_aea_cluster_key(root.main_key, uint32_t(c));
        SecretBytes header_key =
            derive_aea_header_key(cluster_key, view(std::string_view("AEA_CHEK")));
        Bytes records(segments_per_cluster * 40, 0), macs(segments_per_cluster * 32, 0), data;
        for (uint32_t k = 0; k < segments_per_cluster; ++k) {
            const size_t global = c * segments_per_cluster + k;
            if (global >= segments) break;
            const size_t start = global * segment_size;
            Bytes plain(payload.begin() + start,
                        payload.begin() + std::min<size_t>(payload.size(), start + segment_size));
            store_le32(&records[k * 40], uint32_t(plain.size()));
            store_le32(&records[k * 40 + 4], uint32_t(plain.size()));
            auto digest = crypto::sha256(plain);
            std::memcpy(&records[k * 40 + 8], digest.data(), 32);
            SecretBytes segment_key = derive_aea_header_key(cluster_key, info("AEA_SK", k));
            ctr(segment_key, plain);
            crypto::HmacSha256 mac(BytesView(segment_key).first(32));
            mac.update(plain);
            Bytes zero(8, 0);
            mac.update(zero);
            auto tag = mac.finish();
            std::memcpy(&macs[k * 32], tag.data(), 32);
            append(data, plain);
        }
        ctr(header_key, records);
        crypto::HmacSha256 mac(BytesView(header_key).first(32));
        mac.update(next_mac.data(), 32);
        mac.update(macs);
        mac.update(records);
        Bytes salt_size;
        put_le64(salt_size, 32 + macs.size());
        mac.update(salt_size);
        Bytes& blob = blobs[c];
        append(blob, records);
        blob.insert(blob.end(), next_mac.begin(), next_mac.end());
        append(blob, macs);
        append(blob, data);
        next_mac = mac.finish();
    }
    root.cluster_mac = next_mac;
    for (const Bytes& blob : blobs) append(fixture.image, blob);
    return fixture;
}

AeaRoot SecretRoot(const AeaRoot& root) {
    AeaRoot copy;
    copy.file_size = root.file_size;
    copy.segment_size = root.segment_size;
    copy.segments_per_cluster = root.segments_per_cluster;
    copy.cluster_offset = root.cluster_offset;
    copy.cluster_mac = root.cluster_mac;
    copy.main_key = SecretBytes(Bytes(root.main_key.get()));
    return copy;
}

}  // namespace

TEST(aea_reader_coalesces_sequential_segments_and_stays_correct) {
    Bytes payload = ipa::test::assets::make_vector("binary_mixed");  // 150000 bytes
    SingleSegmentImage fixture = multi_cluster_image(payload, 4096, 3);
    const Bytes image = fixture.image;
    const AeaRoot root_copy = SecretRoot(fixture.root);
    auto remote = std::make_shared<CountingAccess>(image);
    const ArchiveEntry entry{0, image.size()};
    AeaIndex index = index_remote_clusters(*remote, entry, fixture.root);
    const size_t segments = payload.size() / 4096 + 1;  // 37 segments in 13 clusters
    CHECK_EQ(remote->reads, size_t(13));
    AeaIndex index_copy = index;
    AeaReader reader(remote, std::move(fixture.root), std::move(index));
    // Random access: one read per segment.
    size_t before = remote->reads;
    CHECK(reader.read_bytes_at(40000, 10) == Bytes(payload.begin() + 40000, payload.begin() + 40010));
    CHECK(reader.read_bytes_at(4096 * 20 + 5, 10) ==
          Bytes(payload.begin() + 4096 * 20 + 5, payload.begin() + 4096 * 20 + 15));
    CHECK_EQ(remote->reads - before, size_t(2));
    // Small ascending reads: speculative read-ahead (2, then 4 segments per request).
    before = remote->reads;
    Bytes all(payload.size());
    for (size_t at = 0; at < all.size(); at += 1000)
        reader.read_exact_at(at, all.data() + at, std::min<size_t>(1000, all.size() - at));
    CHECK(all == payload);
    CHECK(remote->reads - before <= segments / 3);
    CHECK_EQ(reader.segments_decoded(), segments);  // each segment decoded once
    // One large read on a cold reader: the spanned segments (across cluster
    // headers) come from a single ranged read.
    auto cold_remote = std::make_shared<CountingAccess>(image);
    AeaReader cold(cold_remote, SecretRoot(root_copy), std::move(index_copy));
    CHECK(cold.read_bytes_at(4096 * 2 + 7, 4096 * 20) ==
          Bytes(payload.begin() + 4096 * 2 + 7, payload.begin() + 4096 * 22 + 7));
    CHECK_EQ(cold_remote->reads, size_t(1));
}
