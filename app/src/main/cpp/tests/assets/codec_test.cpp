// LZFSE / LZVN / LZBITMAP / decmpfs decoders.

#include <cstring>
#include <memory>
#include <string>

#include "assets/decmpfs.h"
#include "assets/lzbitmap.h"
#include "assets/lzfse.h"
#include "core/compress.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/io.h"
#include "tests/assets/vectors.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::assets::detail;
using ipa::test::assets::make_vector;

namespace {

Bytes fixture(const std::string& name) {
    return fs::read_file(ipa::test::data_path("assets/" + name));
}

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

Bytes decmpfs_header(uint32_t type, uint64_t size) {
    Bytes header = to_bytes(std::string_view("fpmc"));
    put_le32(header, type);
    put_le64(header, size);
    return header;
}

// zlib stream with one stored block.
Bytes zlib_stored(BytesView data) {
    Bytes out = {0x78, 0x01, 0x01};
    put_le16(out, uint16_t(data.size()));
    put_le16(out, uint16_t(~data.size()));
    append(out, data);
    uint32_t a = 1, b = 0;
    for (uint8_t byte : data) {
        a = (a + byte) % 65521;
        b = (b + a) % 65521;
    }
    uint32_t adler = (b << 16) | a;
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(uint8_t(adler >> shift));
    return out;
}

}  // namespace

// --- LZFSE ------------------------------------------------------------------

TEST(lzfse_decodes_compression_tool_fixtures) {
    for (const char* kind : ipa::test::assets::kVectorKinds) {
        Bytes expected = make_vector(kind);
        Bytes decoded = lzfse_decode(fixture(std::string(kind) + ".lzfse"));
        CHECK_EQ(decoded.size(), expected.size());
        CHECK(decoded == expected);
    }
}

TEST(lzfse_decodes_v1_headers) {
    Bytes v1 = fixture("text_large_v1.lzfse");
    CHECK(std::memcmp(v1.data(), "bvx1", 4) == 0);
    CHECK(lzfse_decode(v1) == make_vector("text_large"));
}

TEST(lzfse_decodes_raw_blocks_and_appends_to_output) {
    Bytes stream = to_bytes(std::string_view("bvx-"));
    put_le32(stream, 5);
    append(stream, std::string_view("hello"));
    append(stream, std::string_view("bvx-"));
    put_le32(stream, 0);
    append(stream, std::string_view("bvx$"));
    Bytes out = to_bytes(std::string_view(">>"));
    lzfse_decode(stream, out);
    CHECK_EQ(to_string(out), std::string(">>hello"));
}

TEST(lzfse_accepts_short_fse_literal_stream) {
    // Port of the Rust lzfse_rust regression: four extra literal payload bytes
    // after the header must still decode (n_literal_payload_bytes > needed).
    Bytes encoded = fixture("zeros.lzfse");
    CHECK(std::memcmp(encoded.data(), "bvx2", 4) == 0);
    uint64_t word = le64(&encoded[8]);
    CHECK_EQ((word >> 20) & 0xfffff, uint64_t(0));
    size_t header = le32(&encoded[24]);
    Bytes shorter(encoded.begin(), encoded.begin() + header);
    shorter.insert(shorter.end(), 4, 0);
    shorter.insert(shorter.end(), encoded.begin() + header, encoded.end());
    store_le64(&shorter[8], word | (uint64_t(4) << 20));
    CHECK(lzfse_decode(shorter) == make_vector("zeros"));
}

TEST(lzfse_rejects_truncated_trailing_and_oversized_streams) {
    Bytes encoded = fixture("text_large.lzfse");
    Bytes truncated(encoded.begin(), encoded.end() - 1);
    CHECK(error_text([&] { lzfse_decode(truncated); }).starts_with("lzfse: "));
    Bytes missing_header(encoded.begin(), encoded.begin() + 20);
    CHECK_THROWS(lzfse_decode(missing_header));
    Bytes trailing = encoded;
    trailing.push_back(0);
    CHECK_THROWS(lzfse_decode(trailing));
    CHECK_THROWS(lzfse_decode(encoded, make_vector("text_large").size() - 1));
    CHECK_THROWS(lzfse_decode(to_bytes(std::string_view("bvx?xxxx"))));
    CHECK_THROWS(lzfse_decode(Bytes{}));
}

TEST(lzfse_survives_corrupted_inputs) {
    // Bit flips must produce errors or (bounded) output, never crashes.
    test::assets::Rng rng{42};
    size_t failures = 0, total = 0;
    for (const char* name : {"text_large.lzfse", "binary_mixed.lzfse", "text_large_v1.lzfse",
                             "text_small.lzfse", "zeros.lzfse"}) {
        Bytes original = fixture(name);
        for (int round = 0; round < 120; ++round) {
            Bytes mutated = original;
            int flips = 1 + int(rng.next() % 4);
            for (int i = 0; i < flips; ++i) {
                // Bias towards headers where the tables live.
                size_t limit = (rng.next() & 1) ? std::min<size_t>(mutated.size(), 1024)
                                                : mutated.size();
                mutated[rng.next() % limit] ^= uint8_t(1u << (rng.next() % 8));
            }
            ++total;
            try {
                Bytes out = lzfse_decode(mutated, 1 << 20);
                CHECK(out.size() <= (1u << 20));
            } catch (const Error&) {
                ++failures;
            }
        }
    }
    CHECK(failures > total / 4);
}

TEST(lzvn_decodes_raw_payload) {
    Bytes stream = fixture("text_small.lzfse");
    CHECK(std::memcmp(stream.data(), "bvxn", 4) == 0);
    size_t raw = le32(&stream[4]);
    size_t payload = le32(&stream[8]);
    Bytes expected = make_vector("text_small");
    CHECK_EQ(raw, expected.size());
    Bytes out(raw);
    CHECK_EQ(lzvn_decode_into(BytesView(stream).subspan(12, payload), out), raw);
    CHECK(out == expected);
    // Output too small for the stream.
    Bytes small(raw - 1);
    CHECK_THROWS(lzvn_decode_into(BytesView(stream).subspan(12, payload), small));
}

// --- LZBITMAP ---------------------------------------------------------------

TEST(lzbitmap_decodes_plain_chunk_and_rejects_invalid_lengths) {
    const std::string_view text("ZBM\x09\x0b\0\0\x05\0\0hello\x06\0\0\0\0\0", 21);
    Bytes stream = to_bytes(text);
    CHECK_EQ(to_string(lzbitmap_decompress(stream, 5)), std::string("hello"));
    CHECK_THROWS(lzbitmap_decompress(stream, 4));
    CHECK_THROWS(lzbitmap_decompress(BytesView(stream).first(stream.size() - 1), 5));
}

TEST(lzbitmap_decodes_compressed_go_vector) {
    Bytes encoded = from_hex(
        "5a424d092b0000000100170000170000170000616263616263616234ff0c00fc03000000000000000000000000"
        "0000060000000000");
    std::string expected;
    for (int i = 0; i < 32; ++i) expected += "abcabcab";
    CHECK_EQ(to_string(lzbitmap_decompress(encoded, expected.size())), expected);
    Bytes corrupted = encoded;
    corrupted[12] = 0xff;
    CHECK_THROWS(lzbitmap_decompress(corrupted, expected.size()));
}

// --- decmpfs ----------------------------------------------------------------

TEST(decmpfs_parses_header_and_storage) {
    Bytes xattr = decmpfs_header(14, 1234);
    CompressionHeader header = CompressionHeader::parse(xattr);
    CHECK_EQ(header.compression_type, uint32_t(14));
    CHECK_EQ(header.uncompressed_size, uint64_t(1234));
    CHECK(header.storage() == CompressionStorage::ResourceFork);
    CHECK((CompressionHeader{7, 0}.storage() == CompressionStorage::Xattr));
    CHECK((CompressionHeader{0x80000001u, 0}.storage() == CompressionStorage::Dataless));
    CHECK((CompressionHeader{99, 0}.storage() == CompressionStorage::Unknown));
    Bytes bad = xattr;
    bad[0] = 'x';
    CHECK(error_text([&] { CompressionHeader::parse(bad); }).starts_with("not a decmpfs attribute"));
    CHECK(error_text([&] { CompressionHeader::parse(BytesView(xattr).first(10)); })
              .starts_with("decmpfs attribute truncated"));
}

TEST(decmpfs_decodes_inline_payloads) {
    Bytes text = make_vector("text_small");
    Bytes lzfse_stream = fixture("text_small.lzfse");
    // Type 1: stored.
    Bytes xattr = decmpfs_header(1, 5);
    append(xattr, std::string_view("hello"));
    CHECK_EQ(to_string(decmpfs_decompress(xattr, nullptr)), std::string("hello"));
    // Type 3: zlib, and the 0xFF raw marker.
    xattr = decmpfs_header(3, text.size());
    append(xattr, zlib_stored(text));
    CHECK(decmpfs_decompress(xattr, nullptr) == text);
    xattr = decmpfs_header(3, 3);
    append(xattr, Bytes{0xff, 'a', 'b', 'c'});
    CHECK_EQ(to_string(decmpfs_decompress(xattr, nullptr)), std::string("abc"));
    // Type 7: LZVN, and the 0x06 raw marker.
    xattr = decmpfs_header(7, text.size());
    append(xattr, BytesView(lzfse_stream).subspan(12, le32(&lzfse_stream[8])));
    CHECK(decmpfs_decompress(xattr, nullptr) == text);
    xattr = decmpfs_header(7, 2);
    append(xattr, Bytes{0x06, 'o', 'k'});
    CHECK_EQ(to_string(decmpfs_decompress(xattr, nullptr)), std::string("ok"));
    // Type 9: stored with 0xCC marker.
    xattr = decmpfs_header(9, 2);
    append(xattr, Bytes{0xcc, 'h', 'i'});
    CHECK_EQ(to_string(decmpfs_decompress(xattr, nullptr)), std::string("hi"));
    xattr = decmpfs_header(9, 2);
    append(xattr, Bytes{0xcd, 'h', 'i'});
    CHECK(error_text([&] { decmpfs_decompress(xattr, nullptr); }).starts_with("corrupted data"));
    // Type 11: LZFSE.
    xattr = decmpfs_header(11, text.size());
    append(xattr, lzfse_stream);
    CHECK(decmpfs_decompress(xattr, nullptr) == text);
    // Declared size mismatch.
    xattr = decmpfs_header(1, 6);
    append(xattr, std::string_view("hello"));
    CHECK(error_text([&] { decmpfs_decompress(xattr, nullptr); }).starts_with("corrupted data"));
    // Unsupported / dataless / missing fork.
    CHECK_EQ(error_text([&] { decmpfs_decompress(decmpfs_header(13, 1), nullptr); }),
             std::string("unsupported compression type: 13"));
    CHECK(error_text([&] { decmpfs_decompress(decmpfs_header(0x80000001u, 1), nullptr); })
              .starts_with("file is dataless"));
    CHECK(error_text([&] { decmpfs_decompress(decmpfs_header(4, 1), nullptr); })
              .find("resource fork") != std::string::npos);
}

TEST(decmpfs_decodes_resource_forks) {
    Bytes text = make_vector("text_small");
    Bytes lzfse_stream = fixture("text_small.lzfse");
    BytesView lzvn = BytesView(lzfse_stream).subspan(12, le32(&lzfse_stream[8]));

    // Type 4: zlib fork (big-endian data offset, table of (offset, length)).
    Bytes rsrc;
    put_be32(rsrc, 0x100);
    rsrc.resize(0x100, 0);
    Bytes block = zlib_stored(text);
    Bytes table;
    put_le32(table, 1);
    put_le32(table, 4 + 8);
    put_le32(table, uint32_t(block.size()));
    put_le32(rsrc, uint32_t(table.size() + block.size()));
    append(rsrc, table);
    append(rsrc, block);
    Bytes xattr = decmpfs_header(4, text.size());
    CHECK(decmpfs_decompress(xattr, &rsrc) == text);

    // Types 8 (LZVN), 10 (stored) and 12 (LZFSE): u32 offset table.
    auto offset_fork = [](const std::vector<Bytes>& blocks) {
        Bytes fork;
        uint32_t offset = uint32_t((blocks.size() + 1) * 4);
        put_le32(fork, offset);
        for (const Bytes& item : blocks) put_le32(fork, offset += uint32_t(item.size()));
        for (const Bytes& item : blocks) append(fork, item);
        return fork;
    };
    rsrc = offset_fork({Bytes(lzvn.begin(), lzvn.end())});
    CHECK(decmpfs_decompress(decmpfs_header(8, text.size()), &rsrc) == text);
    rsrc = offset_fork({lzfse_stream});
    CHECK(decmpfs_decompress(decmpfs_header(12, text.size()), &rsrc) == text);

    Bytes big = make_vector("binary_mixed");
    big.resize(65536 + 100);
    Bytes first{0xcc}, second{0xcc};
    first.insert(first.end(), big.begin(), big.begin() + 65536);
    second.insert(second.end(), big.begin() + 65536, big.end());
    rsrc = offset_fork({first, second});
    CHECK(decmpfs_decompress(decmpfs_header(10, big.size()), &rsrc) == big);
    // Offsets running backwards.
    Bytes broken = rsrc;
    store_le32(&broken[4], 4);
    CHECK(error_text([&] { decmpfs_decompress(decmpfs_header(10, big.size()), &broken); })
              .starts_with("corrupted data"));
}

TEST(lzbitmap_fork_reads_stored_block_and_rejects_bad_index) {
    Bytes bytes;
    put_le32(bytes, 8);
    put_le32(bytes, 12);
    append(bytes, Bytes{0xff, 'a', 'b', 'c'});
    LzBitmapForkReader reader(std::make_shared<MemoryRandomAccess>(bytes), 3);
    uint8_t out[2];
    reader.read_exact_at(1, out, 2);
    CHECK(std::memcmp(out, "bc", 2) == 0);
    CHECK_EQ(reader.read_at(0, out, 2), size_t(2));
    CHECK(std::memcmp(out, "ab", 2) == 0);
    CHECK_EQ(reader.read_at(3, out, 2), size_t(0));
    CHECK_THROWS(LzBitmapForkReader(std::make_shared<MemoryRandomAccess>(bytes), 65537));
}

TEST(lzbitmap_fork_decodes_compressed_blocks_across_boundaries) {
    // Block 0: 65536 stored bytes; block 1: the Go LZBITMAP vector (256 bytes).
    Bytes plain = make_vector("binary_mixed");
    plain.resize(65536);
    Bytes compressed = from_hex(
        "5a424d092b0000000100170000170000170000616263616263616234ff0c00fc03000000000000000000000000"
        "0000060000000000");
    Bytes fork;
    put_le32(fork, 12);
    put_le32(fork, 12 + 65537);
    put_le32(fork, uint32_t(12 + 65537 + compressed.size()));
    fork.push_back(0xff);
    append(fork, plain);
    append(fork, compressed);
    LzBitmapForkReader reader(std::make_shared<MemoryRandomAccess>(fork), 65536 + 256);
    Bytes span(16);
    reader.read_exact_at(65536 - 8, span.data(), span.size());
    CHECK(std::equal(span.begin(), span.begin() + 8, plain.end() - 8));
    CHECK_EQ(to_string(BytesView(span).subspan(8)), std::string("abcabcab"));
    // Wrong declared output size for the final block.
    LzBitmapForkReader wrong(std::make_shared<MemoryRandomAccess>(fork), 65536 + 255);
    CHECK(error_text([&] { wrong.read_bytes_at(65536, 8); }).find("LZBITMAP block 1") !=
          std::string::npos);
    // Index that does not cover the fork.
    Bytes shortened = fork;
    shortened.push_back(0);
    CHECK_EQ(error_text([&] {
                 LzBitmapForkReader(std::make_shared<MemoryRandomAccess>(shortened), 65536 + 256);
             }),
             std::string("LZBITMAP index does not cover the resource fork"));
}
