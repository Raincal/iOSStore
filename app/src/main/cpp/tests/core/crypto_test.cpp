// Tests for core/crypto: official vectors (FIPS 180-4, RFC 1321, RFC 4231,
// RFC 2202, RFC 5869, RFC 7914, RFC 6070, FIPS 197, SP 800-38A, GCM spec +
// CAVS via BoringSSL, RFC 3394, NIST CAVS P-256 ECDH, Wycheproof, RFC 9180),
// ring's RSA PKCS#1 verification vectors and differential fixtures generated
// with the Rust `hpke`/`p256` crates and OpenSSL. Hardware (ARMv8 CE) and
// portable code paths are both exercised where the CPU has the extensions.
#include <algorithm>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/crypto.h"
#include "core/crypto_internal.h"
#include "core/der.h"
#include "core/error.h"
#include "tests/test.h"

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define IPA_TEST_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define IPA_TEST_ASAN 1
#endif

using namespace ipa;
namespace cr = ipa::crypto;

namespace {

Bytes hx(std::string_view text) {
    std::string clean;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c))) clean += c;
    if (clean == "\"\"" || clean == "-") return {};
    return from_hex(clean);
}

std::string hex(BytesView bytes) { return hex_lower(bytes); }
template <size_t N>
std::string hex(const std::array<uint8_t, N>& bytes) {
    return hex_lower(BytesView(bytes.data(), N));
}

std::string read_text(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw ipa::Error("cannot open fixture " + path);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

Bytes read_binary(const std::string& path) { return to_bytes(read_text(path)); }

using Record = std::map<std::string, std::string>;

// Blank-line separated records of "key = value" or "KEY: value" lines; '#' comments.
std::vector<Record> read_records(const std::string& relative) {
    std::istringstream in(read_text(test::data_path(relative)));
    std::vector<Record> records;
    Record current;
    std::string line;
    auto flush = [&] {
        if (!current.empty()) records.push_back(std::move(current));
        current.clear();
    };
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) {
            flush();
            continue;
        }
        if (line[0] == '#' || line[0] == '[') continue;
        size_t eq = line.find(" = ");
        size_t sep = 3;
        if (eq == std::string::npos) {
            eq = line.find(": ");
            sep = 2;
        }
        if (eq == std::string::npos) {
            if (line.back() == '=' || line.back() == ':') {  // "key =" / "KEY:" with empty value
                std::string key = line.substr(0, line.size() - 1);
                while (!key.empty() && key.back() == ' ') key.pop_back();
                current[key] = "";
            }
            continue;
        }
        current[line.substr(0, eq)] = line.substr(eq + sep);
    }
    flush();
    return records;
}

// Deterministic test data.
struct Rng {
    uint64_t state;
    uint64_t next() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    Bytes bytes(size_t n) {
        Bytes out(n);
        for (auto& b : out) b = uint8_t(next());
        return out;
    }
};

// Runs `body` with the hardware paths enabled (when present) and with the
// portable implementation forced; restores the default afterwards.
template <typename F>
void for_each_implementation(F&& body) {
    struct Restore {
        ~Restore() { cr::detail::set_hardware_acceleration(true); }
    } restore;
    cr::detail::set_hardware_acceleration(true);
    body();
    cr::detail::set_hardware_acceleration(false);
    body();
}

}  // namespace

// --- Hashes -------------------------------------------------------------------

TEST(crypto_sha256_fips180_vectors) {
    for_each_implementation([] {
        CHECK_EQ(cr::sha256_hex({}), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
        CHECK_EQ(cr::sha256_hex(view(std::string_view("abc"))),
                 std::string("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
        CHECK_EQ(hex(cr::sha256(view(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")))),
                 std::string("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
        CHECK_EQ(hex(cr::sha256(view(std::string_view(
                     "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu")))),
                 std::string("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"));
        cr::Sha256 million;
        std::string chunk(1000, 'a');
        for (int i = 0; i < 1000; ++i) million.update(std::string_view(chunk));
        CHECK_EQ(hex(million.finish()), std::string("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
        // finish() resets the object for reuse.
        CHECK_EQ(hex(million.finish()), std::string("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    });
}

TEST(crypto_sha1_fips180_vectors) {
    CHECK_EQ(hex(cr::sha1({})), std::string("da39a3ee5e6b4b0d3255bfef95601890afd80709"));
    CHECK_EQ(hex(cr::sha1(view(std::string_view("abc")))), std::string("a9993e364706816aba3e25717850c26c9cd0d89d"));
    CHECK_EQ(hex(cr::sha1(view(std::string_view("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")))),
             std::string("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));
    CHECK_EQ(hex(cr::sha1(view(std::string_view(
                 "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu")))),
             std::string("a49b2446a02c645bf419f995b67091253a04a259"));
    cr::Sha1 million;
    Bytes chunk(1000, 'a');
    for (int i = 0; i < 1000; ++i) million.update(chunk);
    CHECK_EQ(hex(million.finish()), std::string("34aa973cd4c4daa4f61eeb2bdbad27316534016f"));
}

TEST(crypto_md5_rfc1321_suite) {
    const std::pair<const char*, const char*> cases[] = {
        {"", "d41d8cd98f00b204e9800998ecf8427e"},
        {"a", "0cc175b9c0f1b6a831c399e269772661"},
        {"abc", "900150983cd24fb0d6963f7d28e17f72"},
        {"message digest", "f96b697d7cb7938d525a2f31aaf161d0"},
        {"abcdefghijklmnopqrstuvwxyz", "c3fcd3d76192e4007dfb496cca67e13b"},
        {"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789", "d174ab98d277d9f5a5611c2c9f419d9f"},
        {"12345678901234567890123456789012345678901234567890123456789012345678901234567890",
         "57edf4a22be3c955ac49da2e2107b67a"},
    };
    for (auto& [message, digest] : cases) CHECK_EQ(hex(cr::md5(view(std::string_view(message)))), std::string(digest));
    cr::Md5 million;
    Bytes chunk(1000, 'a');
    for (int i = 0; i < 1000; ++i) million.update(chunk);
    CHECK_EQ(hex(million.finish()), std::string("7707d6ae4e027c70eea2a935c2296f21"));
}

TEST(crypto_hash_streaming_matches_one_shot) {
    Rng rng{1};
    for (size_t size : {0u, 1u, 55u, 56u, 63u, 64u, 65u, 119u, 120u, 128u, 1000u, 4099u}) {
        Bytes data = rng.bytes(size);
        std::string sha256_hw, sha256_sw;
        for_each_implementation([&] {
            cr::Sha256 s256;
            cr::Sha1 s1;
            cr::Md5 m5;
            size_t offset = 0;
            while (offset < size) {
                size_t take = std::min<size_t>(size - offset, 1 + rng.next() % 97);
                s256.update(data.data() + offset, take);
                s1.update(data.data() + offset, take);
                m5.update(data.data() + offset, take);
                offset += take;
            }
            std::string got = hex(s256.finish());
            CHECK_EQ(got, hex(cr::sha256(data)));
            CHECK_EQ(hex(s1.finish()), hex(cr::sha1(data)));
            CHECK_EQ(hex(m5.finish()), hex(cr::md5(data)));
            (sha256_hw.empty() ? sha256_hw : sha256_sw) = got;
        });
        CHECK_EQ(sha256_hw, sha256_sw);
    }
}

// --- MAC / KDF ------------------------------------------------------------------

TEST(crypto_hmac_sha256_rfc4231) {
    struct Case {
        Bytes key, data;
        const char* mac;
    };
    Bytes key131(131, 0xaa);
    const Case cases[] = {
        {Bytes(20, 0x0b), to_bytes("Hi There"), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7"},
        {to_bytes("Jefe"), to_bytes("what do ya want for nothing?"),
         "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843"},
        {Bytes(20, 0xaa), Bytes(50, 0xdd), "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe"},
        {hx("0102030405060708090a0b0c0d0e0f10111213141516171819"), Bytes(50, 0xcd),
         "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b"},
        {key131, to_bytes("Test Using Larger Than Block-Size Key - Hash Key First"),
         "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54"},
        {key131,
         to_bytes("This is a test using a larger than block-size key and a larger than block-size data. The key needs "
                  "to be hashed before being used by the HMAC algorithm."),
         "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2"},
    };
    for (const auto& c : cases) {
        CHECK_EQ(hex(cr::hmac_sha256(c.key, c.data)), std::string(c.mac));
        cr::HmacSha256 mac(c.key);
        mac.update(c.data.data(), c.data.size() / 2);
        mac.update(BytesView(c.data).subspan(c.data.size() / 2));
        CHECK_EQ(hex(mac.finish()), std::string(c.mac));
    }
    // Test case 5 (truncated to 128 bits).
    auto truncated = cr::hmac_sha256(Bytes(20, 0x0c), to_bytes("Test With Truncation"));
    CHECK_EQ(hex(BytesView(truncated.data(), 16)), std::string("a3b6167473100ee06e0c796c2955552b"));
}

TEST(crypto_hmac_sha1_rfc2202) {
    struct Case {
        Bytes key, data;
        const char* mac;
    };
    const Case cases[] = {
        {Bytes(20, 0x0b), to_bytes("Hi There"), "b617318655057264e28bc0b6fb378c8ef146be00"},
        {to_bytes("Jefe"), to_bytes("what do ya want for nothing?"), "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"},
        {Bytes(20, 0xaa), Bytes(50, 0xdd), "125d7342b9ac11cd91a39af48aa17b4f63f175d3"},
        {hx("0102030405060708090a0b0c0d0e0f10111213141516171819"), Bytes(50, 0xcd),
         "4c9007f4026250c6bc8414f9bf50c86c2d7235da"},
        {Bytes(20, 0x0c), to_bytes("Test With Truncation"), "4c1a03424b55e07fe7f27be1d58bb9324a9a5a04"},
        {Bytes(80, 0xaa), to_bytes("Test Using Larger Than Block-Size Key - Hash Key First"),
         "aa4ae5e15272d00e95705637ce8a3b55ed402112"},
        {Bytes(80, 0xaa), to_bytes("Test Using Larger Than Block-Size Key and Larger Than One Block-Size Data"),
         "e8e99d0f45237d786d6bbaa7965c7808bbff1a91"},
    };
    for (const auto& c : cases) CHECK_EQ(hex(cr::hmac_sha1(c.key, c.data)), std::string(c.mac));
}

TEST(crypto_hkdf_sha256_rfc5869) {
    struct Case {
        Bytes ikm, salt, info;
        size_t length;
        const char* prk;
        const char* okm;
    };
    Bytes ikm2, salt2, info2;
    for (int i = 0; i < 80; ++i) {
        ikm2.push_back(uint8_t(i));
        salt2.push_back(uint8_t(0x60 + i));
        info2.push_back(uint8_t(0xb0 + i));
    }
    const Case cases[] = {
        {Bytes(22, 0x0b), hx("000102030405060708090a0b0c"), hx("f0f1f2f3f4f5f6f7f8f9"), 42,
         "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5",
         "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865"},
        {ikm2, salt2, info2, 82, "06a6b88c5853361a06104c9ceb35b45cef760014904671014a193f40c15fc244",
         "b11e398dc80327a1c8e7f78c596a49344f012eda2d4efad8a050cc4c19afa97c59045a99cac7827271cb41c65e590e09"
         "da3275600c2f09b8367793a9aca3db71cc30c58179ec3e87c14c01d5c1f3434f1d87"},
        {Bytes(22, 0x0b), {}, {}, 42, "19ef24a32c717b167f33a91d6f648bdf96596776afdb6377ac434c1c293ccb04",
         "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8"},
    };
    for (const auto& c : cases) {
        Bytes prk = cr::hkdf_sha256_extract(c.salt, c.ikm);
        CHECK_EQ(hex(prk), std::string(c.prk));
        CHECK_EQ(hex(cr::hkdf_sha256_expand(prk, c.info, c.length)), std::string(c.okm));
        CHECK_EQ(hex(cr::hkdf_sha256(c.ikm, c.salt, c.info, c.length)), std::string(c.okm));
    }
    // Empty salt == HashLen zero bytes.
    CHECK(cr::hkdf_sha256_extract({}, Bytes(22, 0x0b)) == cr::hkdf_sha256_extract(Bytes(32, 0), Bytes(22, 0x0b)));
    Bytes prk(32, 7);
    CHECK_EQ(cr::hkdf_sha256_expand(prk, {}, 255 * 32).size(), size_t(255 * 32));
    CHECK(cr::hkdf_sha256_expand(prk, {}, 0).empty());
    CHECK_THROWS(cr::hkdf_sha256_expand(prk, {}, 255 * 32 + 1));
    CHECK_THROWS(cr::hkdf_sha256(Bytes(1), {}, {}, 255 * 32 + 1));
}

TEST(crypto_constant_time_equal) {
    CHECK(cr::constant_time_equal({}, {}));
    CHECK(cr::constant_time_equal(hx("00ff10"), hx("00ff10")));
    CHECK(!cr::constant_time_equal(hx("00ff10"), hx("00ff11")));
    CHECK(!cr::constant_time_equal(hx("80ff10"), hx("00ff10")));
    CHECK(!cr::constant_time_equal(hx("00ff"), hx("00ff10")));
}

// --- AES ------------------------------------------------------------------------

TEST(crypto_aes_fips197_appendix_c) {
    const std::pair<const char*, const char*> cases[] = {
        {"000102030405060708090a0b0c0d0e0f", "69c4e0d86a7b0430d8cdb78070b4c55a"},
        {"000102030405060708090a0b0c0d0e0f1011121314151617", "dda97ca4864cdfe06eaf70a0ec0d7191"},
        {"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f", "8ea2b7ca516745bfeafc49904b496089"},
    };
    for_each_implementation([&] {
        for (auto& [key, expected] : cases) {
            cr::Aes aes(hx(key));
            Bytes block = hx("00112233445566778899aabbccddeeff");
            uint8_t out[16];
            aes.encrypt_block(block.data(), out);
            CHECK_EQ(hex(BytesView(out, 16)), std::string(expected));
            aes.decrypt_block(out);
            CHECK_EQ(hex(BytesView(out, 16)), std::string("00112233445566778899aabbccddeeff"));
        }
    });
    CHECK_THROWS(cr::Aes(Bytes(15)));
    CHECK_THROWS(cr::Aes(Bytes(17)));
    CHECK_THROWS(cr::Aes(Bytes(0)));
}

namespace {
const char* kSp800Plain =
    "6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710";
const char* kSp800Keys[3] = {"2b7e151628aed2a6abf7158809cf4f3c", "8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b",
                             "603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4"};
}  // namespace

TEST(crypto_aes_sp800_38a_ecb_cbc_ctr) {
    const char* ecb[3] = {
        "3ad77bb40d7a3660a89ecaf32466ef97f5d3d58503b9699de785895a96fdbaaf43b1cd7f598ece23881b00e3ed0306887b0c785e27e8ad3f8223207104725dd4",
        "bd334f1d6e45f25ff712a214571fa5cc974104846d0ad3ad7734ecb3ecee4eefef7afd2270e2e60adce0ba2face6444e9a4b41ba738d6c72fb16691603c18e0e",
        "f3eed1bdb5d2a03c064b5a7e3db181f8591ccb10d410ed26dc5ba74a31362870b6ed21b99ca6f4f9f153e7b1beafed1d23304b7a39f9f3ff067d8d8f9e24ecc7"};
    const char* cbc[3] = {
        "7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b273bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7",
        "4f021db243bc633d7178183a9fa071e8b4d9ada9ad7dedf4e5e738763f69145a571b242012fb7ae07fa9baac3df102e008b0e27988598881d920a9e64f5615cd",
        "f58c4c04d6e5f1ba779eabfb5f7bfbd69cfc4e967edb808d679f777bc6702c7d39f23369a9d9bacfa530e26304231461b2eb05e2c39be9fcda6c19078c6a9d1b"};
    const char* ctr[3] = {
        "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee",
        "1abc932417521ca24f2b0459fe7e6e0b090339ec0aa6faefd5ccc2c6f4ce8e941e36b26bd1ebc670d1bd1d665620abf74f78a7f6d29809585a97daec58c6b050",
        "601ec313775789a5b7a7f504bbf3d228f443e3ca4d62b59aca84e990cacaf5c52b0930daa23de94ce87017ba2d84988ddfc9c58db67aada613c2dd08457941a6"};
    Bytes cbc_iv = hx("000102030405060708090a0b0c0d0e0f");
    Bytes ctr_iv = hx("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff");
    for_each_implementation([&] {
        for (int k = 0; k < 3; ++k) {
            Bytes key = hx(kSp800Keys[k]);
            Bytes data = hx(kSp800Plain);
            cr::aes_ecb_encrypt(key, data);
            CHECK_EQ(hex(data), std::string(ecb[k]));
            cr::aes_ecb_decrypt(key, data);
            CHECK_EQ(hex(data), std::string(kSp800Plain));
            cr::aes_cbc_encrypt(key, cbc_iv, data);
            CHECK_EQ(hex(data), std::string(cbc[k]));
            cr::aes_cbc_decrypt(key, cbc_iv, data);
            CHECK_EQ(hex(data), std::string(kSp800Plain));
            cr::aes_ctr_apply(key, ctr_iv, data);
            CHECK_EQ(hex(data), std::string(ctr[k]));
            cr::aes_ctr_apply(key, ctr_iv, data);
            CHECK_EQ(hex(data), std::string(kSp800Plain));
            // Random access: the keystream from byte 23 on.
            Bytes tail = hx(kSp800Plain);
            tail.erase(tail.begin(), tail.begin() + 23);
            cr::aes_ctr_apply(key, ctr_iv, tail, 23);
            CHECK_EQ(hex(tail), std::string(ctr[k]).substr(46));
        }
    });
}

TEST(crypto_aes_ctr_offsets_counter_carry_and_implementations_agree) {
    Rng rng{7};
    Bytes key = rng.bytes(32);
    Bytes iv = rng.bytes(16);
    Bytes plain = rng.bytes(100003);
    Bytes reference;
    for_each_implementation([&] {
        Bytes whole = plain;
        cr::aes_ctr_apply(key, iv, whole);
        if (reference.empty())
            reference = whole;
        else
            CHECK(whole == reference);
        // Piecewise at arbitrary offsets (including mid-block starts and tails).
        Bytes pieces = plain;
        size_t offset = 0;
        while (offset < pieces.size()) {
            size_t take = std::min<size_t>(pieces.size() - offset, rng.next() % 300);
            cr::aes_ctr_apply(key, iv, MutableBytesView(pieces.data() + offset, take), offset);
            offset += take;
        }
        CHECK(pieces == reference);
        // Every block count 0..20 with and without partial tails.
        for (size_t size = 0; size < 20 * 16 + 9; size += 7) {
            Bytes part(plain.begin(), plain.begin() + long(size));
            cr::aes_ctr_apply(key, iv, part);
            CHECK(std::equal(part.begin(), part.end(), reference.begin()));
        }
        // 128-bit counter: low half carries into the high half, and wraps mod 2^128.
        for (const char* iv_hex : {"0000000000000000ffffffffffffffff", "ffffffffffffffffffffffffffffffff",
                                   "00112233445566778899aabbccddeeff"}) {
            Bytes start = hx(iv_hex);
            Bytes stream(16 * 20, 0);
            cr::aes_ctr_apply(key, start, stream);
            cr::Aes aes(key);
            uint64_t hi = be64(start.data()), lo = be64(start.data() + 8);
            for (int i = 0; i < 20; ++i) {
                uint8_t counter[16];
                store_be64(counter, hi);
                store_be64(counter + 8, lo);
                aes.encrypt_block(counter);
                CHECK(std::equal(counter, counter + 16, stream.begin() + 16 * i));
                if (++lo == 0) ++hi;
            }
        }
    });
    CHECK_THROWS(cr::aes_ctr_apply(key, Bytes(15), plain));
    CHECK_THROWS(cr::aes_ctr_apply(Bytes(20), iv, plain));
}

TEST(crypto_aes_cbc_ecb_implementations_agree) {
    Rng rng{11};
    for (size_t key_size : {16u, 24u, 32u}) {
        Bytes key = rng.bytes(key_size);
        Bytes iv = rng.bytes(16);
        for (size_t blocks = 0; blocks <= 11; ++blocks) {
            Bytes plain = rng.bytes(16 * blocks);
            std::vector<Bytes> results;
            for_each_implementation([&] {
                Bytes cbc = plain, ecb = plain;
                cr::aes_cbc_encrypt(key, iv, cbc);
                cr::aes_ecb_encrypt(key, ecb);
                results.push_back(cbc);
                results.push_back(ecb);
                cr::aes_cbc_decrypt(key, iv, cbc);
                cr::aes_ecb_decrypt(key, ecb);
                CHECK(cbc == plain);
                CHECK(ecb == plain);
            });
            CHECK(results[0] == results[2]);
            CHECK(results[1] == results[3]);
        }
    }
    Bytes odd(17);
    CHECK_THROWS(cr::aes_cbc_decrypt(Bytes(16), Bytes(16), odd));
    CHECK_THROWS(cr::aes_cbc_encrypt(Bytes(16), Bytes(16), odd));
    CHECK_THROWS(cr::aes_ecb_decrypt(Bytes(16), odd));
    CHECK_THROWS(cr::aes_ecb_encrypt(Bytes(16), odd));
    Bytes ok(16);
    CHECK_THROWS(cr::aes_cbc_decrypt(Bytes(16), Bytes(8), ok));
}

TEST(crypto_aes_gcm_spec_and_cavs_vectors) {
    size_t count = 0;
    for (const char* file : {"core/crypto_aes_128_gcm_boringssl.txt", "core/crypto_aes_256_gcm_boringssl.txt"}) {
        for (const auto& r : read_records(file)) {
            Bytes key = hx(r.at("KEY")), nonce = hx(r.at("NONCE")), in = hx(r.at("IN")), ad = hx(r.at("AD"));
            Bytes expected = hx(r.at("CT"));
            append(expected, hx(r.at("TAG")));
            CHECK_EQ(hex(cr::aes_gcm_encrypt(key, nonce, in, ad)), hex(expected));
            CHECK(cr::aes_gcm_decrypt(key, nonce, expected, ad) == in);
            Bytes bad_tag = expected;
            bad_tag.back() ^= 0x01;
            CHECK_THROWS(cr::aes_gcm_decrypt(key, nonce, bad_tag, ad));
            if (!in.empty()) {
                Bytes bad_ct = expected;
                bad_ct[0] ^= 0x80;
                CHECK_THROWS(cr::aes_gcm_decrypt(key, nonce, bad_ct, ad));
            }
            Bytes bad_ad = ad;
            bad_ad.push_back(0);
            CHECK_THROWS(cr::aes_gcm_decrypt(key, nonce, expected, bad_ad));
            ++count;
        }
    }
    CHECK_EQ(count, size_t(140));
}

TEST(crypto_aes_gcm_nonstandard_nonces_and_errors) {
    // Go crypto/cipher vectors: 1-byte and 128-byte nonces.
    CHECK_EQ(hex(cr::aes_gcm_encrypt(hx("1672c3537afa82004c6b8a46f6f0d026"), hx("05"), {}, {})),
             std::string("8e2ad721f9455f74d8b53d3141f27e8e"));
    CHECK_EQ(hex(cr::aes_gcm_encrypt(hx("9a4fea86a621a91ab371e492457796c0"), hx("75"),
                                     hx("ca6131faf0ff210e4e693d6c31c109fc5b6f54224eb120f37de31dc59ec669b6"),
                                     hx("4f6e2585c161f05a9ae1f2f894e9f0ab52b45d0f"))),
             std::string("5698c0a384241d30004290aac56bb3ece6fe8eacc5c4be98954deb9c3ff6aebf5d50e1af100509e1fba2a5e8a0af9670"));
    CHECK_EQ(hex(cr::aes_gcm_encrypt(
                 hx("d0f1f4defa1e8c08b4b26d576392027c"),
                 hx("42b4f01eb9f5a1ea5b1eb73b0fb0baed54f387ecaa0393c7d7dffc6af50146ecc021abf7eb9038d4303d91f8d741a11743166c"
                    "0860208bcc02c6258fd9511a2fa626f96d60b72fcff773af4e88e7a923506e4916ecbd814651e9f445adef4ad6a6b6c7290cc"
                    "13b956130eef5b837c939fcac0cbbcc9656cd75b13823ee5acdac"),
                 {}, {})),
             std::string("7ab49b57ddf5f62c427950111c5c4f0d"));
    CHECK_THROWS(cr::aes_gcm_encrypt(Bytes(16), {}, Bytes(4), {}));
    CHECK_THROWS(cr::aes_gcm_decrypt(Bytes(16), Bytes(12), Bytes(15), {}));
    CHECK_THROWS(cr::aes_gcm_encrypt(Bytes(20), Bytes(12), Bytes(4), {}));
    // Larger round trip across both AES implementations.
    Rng rng{3};
    Bytes key = rng.bytes(32), nonce = rng.bytes(12), aad = rng.bytes(33), plain = rng.bytes(5000);
    Bytes sealed;
    for_each_implementation([&] {
        Bytes now = cr::aes_gcm_encrypt(key, nonce, plain, aad);
        if (sealed.empty()) sealed = now;
        CHECK(now == sealed);
        CHECK(cr::aes_gcm_decrypt(key, nonce, now, aad) == plain);
    });
}

TEST(crypto_random_bytes) {
    Bytes a = cr::random_bytes(32), b = cr::random_bytes(32);
    CHECK_EQ(a.size(), size_t(32));
    CHECK(a != b);
    CHECK(cr::random_bytes(0).empty());
    Bytes big = cr::random_bytes(1 << 20);
    size_t zeros = 0;
    for (uint8_t byte : big) zeros += byte == 0;
    CHECK(zeros < 6000);  // ~4096 expected
}

// --- P-256 ------------------------------------------------------------------------

TEST(crypto_p256_nist_cavs_ecdh) {
    size_t count = 0;
    for (const auto& r : read_records("core/crypto_ecdh_p256_cavs.txt")) {
        Bytes d = hx(r.at("dIUT"));
        Bytes peer{0x04};
        append(peer, hx(r.at("QCAVSx")));
        append(peer, hx(r.at("QCAVSy")));
        Bytes ours{0x04};
        append(ours, hx(r.at("QIUTx")));
        append(ours, hx(r.at("QIUTy")));
        CHECK_EQ(hex(cr::p256_public_key(d)), hex(ours));
        CHECK_EQ(hex(cr::p256_ecdh(d, peer)), hex(hx(r.at("ZIUT"))));
        // Same point in compressed form.
        Bytes compressed{uint8_t(0x02 | (peer.back() & 1))};
        compressed.insert(compressed.end(), peer.begin() + 1, peer.begin() + 33);
        CHECK_EQ(hex(cr::p256_ecdh(d, compressed)), hex(hx(r.at("ZIUT"))));
        CHECK_EQ(hex(cr::detail::p256_decode_point(compressed)), hex(peer));
        ++count;
    }
    CHECK_EQ(count, size_t(25));
}

TEST(crypto_p256_wycheproof_ecdh) {
    std::istringstream in(read_text(test::data_path("core/crypto_ecdh_p256_wycheproof.txt")));
    std::string line;
    size_t valid = 0, invalid = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream fields(line);
        std::string id, result, priv, pub, shared;
        fields >> id >> result >> priv >> pub >> shared;
        Bytes d = hx(priv), q = hx(pub);
        if (result == "invalid") {
            bool threw = false;
            try {
                cr::p256_ecdh(d, q);
            } catch (const ipa::Error&) {
                threw = true;
            }
            if (!threw) throw test::Failure{"wycheproof tcId " + id + " should be rejected"};
            ++invalid;
        } else {
            std::string got = hex(cr::p256_ecdh(d, q));
            if (got != hex(hx(shared))) throw test::Failure{"wycheproof tcId " + id + " shared secret mismatch"};
            ++valid;
        }
    }
    CHECK_EQ(valid, size_t(331));
    CHECK_EQ(invalid, size_t(24));
}

TEST(crypto_p256_rejects_invalid_scalars_and_points) {
    Bytes g = hx("046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
    Bytes one(32, 0);
    one[31] = 1;
    CHECK_EQ(hex(cr::p256_public_key(one)), hex(g));
    CHECK_EQ(hex(cr::p256_ecdh(one, g)), hex(BytesView(g).subspan(1, 32)));
    Bytes n = hx("ffffffff00000000ffffffffffffffffbce6faada7179e84f3b9cac2fc632551");
    Bytes n_minus_1 = n;
    n_minus_1[31] -= 1;
    // (n-1)G = -G: same x, negated y.
    Bytes neg_g = cr::p256_public_key(n_minus_1);
    CHECK(std::equal(neg_g.begin(), neg_g.begin() + 33, g.begin()));
    CHECK(!std::equal(neg_g.begin() + 33, neg_g.end(), g.begin() + 33));
    // 2G via ECDH(2, G) and public key.
    Bytes two(32, 0);
    two[31] = 2;
    CHECK_EQ(hex(cr::p256_public_key(two)),
             std::string("047cf27b188d034f7e8a52380304b51ac3c08969e277f21b35a60b48fc47669978"
                         "07775510db8ed040293d9ac69f7430dbba7dade63ce982299e04b79d227873d1"));
    CHECK_THROWS(cr::p256_public_key(Bytes(32, 0)));
    CHECK_THROWS(cr::p256_public_key(n));
    CHECK_THROWS(cr::p256_public_key(Bytes(32, 0xff)));
    CHECK_THROWS(cr::p256_public_key(Bytes(31, 1)));
    CHECK_THROWS(cr::p256_ecdh(n, g));
    CHECK_THROWS(cr::p256_ecdh(one, Bytes{0x00}));
    CHECK_THROWS(cr::p256_ecdh(one, Bytes{}));
    CHECK_THROWS(cr::p256_ecdh(one, Bytes{0x04}));
    Bytes bad = g;
    bad[64] ^= 1;  // off the curve
    CHECK_THROWS(cr::p256_ecdh(one, bad));
    bad = g;
    bad[0] = 0x05;
    CHECK_THROWS(cr::p256_ecdh(one, bad));
    CHECK_THROWS(cr::p256_ecdh(one, Bytes(g.begin(), g.end() - 1)));
    Bytes big_x{0x04};
    append(big_x, Bytes(64, 0xff));  // coordinates >= p
    CHECK_THROWS(cr::p256_ecdh(one, big_x));
    Bytes compressed_bad = hx("02ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff");
    CHECK_THROWS(cr::p256_ecdh(one, compressed_bad));
    CHECK(cr::detail::p256_scalar_valid(n_minus_1));
    CHECK(!cr::detail::p256_scalar_valid(n));
}

TEST(crypto_p256_private_key_decoding_and_pem) {
    std::string pkcs8_pem = read_text(test::data_path("core/crypto_p256_pkcs8.pem"));
    std::string sec1_pem = read_text(test::data_path("core/crypto_p256_sec1.pem"));
    std::string scalar_hex = read_text(test::data_path("core/crypto_p256_scalar.hex"));
    std::string public_hex = read_text(test::data_path("core/crypto_p256_public.hex"));
    Bytes from_pkcs8 = cr::p256_private_scalar_from_der(cr::pem_decode(pkcs8_pem, "PRIVATE KEY"));
    Bytes from_sec1 = cr::p256_private_scalar_from_der(cr::pem_decode(sec1_pem, "EC PRIVATE KEY"));
    CHECK_EQ(hex(from_pkcs8), hex(hx(scalar_hex)));
    CHECK_EQ(hex(from_sec1), hex(hx(scalar_hex)));
    CHECK_EQ(hex(cr::p256_public_key(from_pkcs8)), hex(hx(public_hex)));
    // Surrounding garbage (as in the Rust unwrap_fcs_key test) is ignored.
    Bytes prefixed = cr::pem_decode(std::string("\0prefix\0", 8) + pkcs8_pem + std::string("\0suffix", 7), "PRIVATE KEY");
    CHECK_EQ(hex(cr::p256_private_scalar_from_der(prefixed)), hex(from_pkcs8));
    CHECK_THROWS(cr::pem_decode(pkcs8_pem, "EC PRIVATE KEY"));
    CHECK_THROWS(cr::pem_decode("-----BEGIN PRIVATE KEY-----\nAAAA\n", "PRIVATE KEY"));
    CHECK_THROWS(cr::pem_decode("-----BEGIN PRIVATE KEY-----\n!!!!\n-----END PRIVATE KEY-----\n", "PRIVATE KEY"));
    // P-384 keys are rejected by the curve check.
    std::string p384 = read_text(test::data_path("core/crypto_p384_pkcs8.pem"));
    try {
        cr::p256_private_scalar_from_der(cr::pem_decode(p384, "PRIVATE KEY"));
        CHECK(false);
    } catch (const ipa::Error& error) {
        CHECK(error.chain_contains("1.3.132.0.34"));
    }
    // Tampering with the embedded public key or the DER structure is detected.
    Bytes der = cr::pem_decode(pkcs8_pem, "PRIVATE KEY");
    Bytes tampered = der;
    tampered.back() ^= 0x01;
    CHECK_THROWS(cr::p256_private_scalar_from_der(tampered));
    Bytes truncated(der.begin(), der.end() - 1);
    CHECK_THROWS(cr::p256_private_scalar_from_der(truncated));
    Bytes trailing = der;
    trailing.push_back(0);
    CHECK_THROWS(cr::p256_private_scalar_from_der(trailing));
    // Minimal PKCS#8 without the optional public key, built by hand.
    Bytes scalar = hx(scalar_hex);
    Bytes ec_private{0x30, 0x25, 0x02, 0x01, 0x01, 0x04, 0x20};
    append(ec_private, scalar);
    Bytes minimal = hx("3041020100301306072a8648ce3d020106082a8648ce3d030107042730250201010420");
    append(minimal, scalar);
    CHECK_EQ(hex(cr::p256_private_scalar_from_der(minimal)), hex(scalar));
    CHECK_EQ(hex(cr::p256_private_scalar_from_der(ec_private)), hex(scalar));
    // Zero scalar is rejected.
    Bytes zero_key = hx("3041020100301306072a8648ce3d020106082a8648ce3d030107042730250201010420");
    append(zero_key, Bytes(32, 0));
    CHECK_THROWS(cr::p256_private_scalar_from_der(zero_key));
}

// --- HPKE -------------------------------------------------------------------------

TEST(crypto_hpke_rfc9180_test_vectors) {
    size_t count = 0;
    for (const auto& r : read_records("core/crypto_hpke_rfc9180.txt")) {
        uint16_t aead = uint16_t(std::stoi(r.at("aead_id")));
        Bytes sk = hx(r.at("skRm"));
        CHECK_EQ(hex(cr::p256_public_key(sk)), r.at("pkRm"));
        auto context = cr::detail::hpke_p256_setup_receiver(aead, sk, hx(r.at("enc")), hx(r.at("info")));
        CHECK_EQ(hex(context.shared_secret), r.at("shared_secret"));
        CHECK_EQ(hex(context.key), r.at("key"));
        CHECK_EQ(hex(context.base_nonce), r.at("base_nonce"));
        for (int seq = 0; seq < 2; ++seq) {
            std::string s = std::to_string(seq);
            Bytes pt = cr::detail::hpke_open(context, uint64_t(seq), hx(r.at("aad" + s)), hx(r.at("ct" + s)));
            CHECK_EQ(hex(pt), r.at("pt" + s));
        }
        if (aead == cr::detail::kHpkeAeadAes256Gcm) {
            Bytes pt = cr::hpke_p256_aes256gcm_open(sk, hx(r.at("enc")), hx(r.at("info")), hx(r.at("aad0")),
                                                    hx(r.at("ct0")));
            CHECK_EQ(hex(pt), r.at("pt0"));
            // Sequence 1 ciphertext does not open as sequence 0.
            CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, hx(r.at("enc")), hx(r.at("info")), hx(r.at("aad1")),
                                                      hx(r.at("ct1"))));
        }
        ++count;
    }
    CHECK_EQ(count, size_t(2));
}

TEST(crypto_hpke_differential_rust_hpke_crate) {
    size_t count = 0;
    for (const auto& r : read_records("core/crypto_hpke_p256_aes256gcm_rust.txt")) {
        std::string pem = r.at("pem");
        for (auto& c : pem)
            if (c == '|') c = '\n';
        Bytes der = cr::pem_decode(pem, "PRIVATE KEY");
        CHECK_EQ(hex(der), r.at("pkcs8"));
        Bytes sk = cr::p256_private_scalar_from_der(der);
        CHECK_EQ(hex(sk), r.at("sk"));
        CHECK_EQ(hex(cr::p256_public_key(sk)), r.at("pk"));
        CHECK_EQ(hex(cr::p256_ecdh(sk, hx(r.at("peer")))), r.at("shared"));
        CHECK_EQ(hex(cr::p256_ecdh(sk, hx(r.at("peer_compressed")))), r.at("shared"));

        Bytes enc = hx(r.at("enc")), info = hx(r.at("info")), aad = hx(r.at("aad")), ct = hx(r.at("ct"));
        CHECK_EQ(hex(cr::hpke_p256_aes256gcm_open(sk, enc, info, aad, ct)), r.at("pt"));
        Bytes bad = ct;
        bad[bad.size() / 2] ^= 1;
        CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, enc, info, aad, bad));
        Bytes bad_aad = aad;
        bad_aad.push_back(1);
        CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, enc, info, bad_aad, ct));
        Bytes bad_info = info;
        bad_info.push_back(1);
        CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, enc, bad_info, aad, ct));
        Bytes bad_enc = enc;
        bad_enc[64] ^= 1;  // off-curve encapsulation
        CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, bad_enc, info, aad, ct));
        Bytes compressed_enc{uint8_t(0x02 | (enc.back() & 1))};
        compressed_enc.insert(compressed_enc.end(), enc.begin() + 1, enc.begin() + 33);
        CHECK_EQ(hex(cr::detail::p256_decode_point(compressed_enc)), hex(enc));
        CHECK_THROWS(cr::hpke_p256_aes256gcm_open(sk, compressed_enc, info, aad, ct));  // Npk = 65 only
        ++count;
    }
    CHECK_EQ(count, size_t(10));
}

// --- RSA --------------------------------------------------------------------------

TEST(crypto_rsa_pkcs1_ring_vectors) {
    size_t count = 0, accepted = 0;
    for (const auto& r : read_records("core/crypto_rsa_pkcs1_ring.txt")) {
        std::string hash = r.at("Digest") == "SHA1" ? "sha1" : "sha256";
        Bytes key = hx(r.at("Key"));
        der::Reader outer(key);
        der::Element sequence = outer.expect(der::kSequence);
        outer.finish();
        der::Reader fields(sequence.value);
        BytesView n = der::unsigned_integer(fields.expect(der::kInteger));
        BytesView e = der::unsigned_integer(fields.expect(der::kInteger));
        fields.finish();
        size_t bits = 8 * n.size() - size_t(std::countl_zero(n[0]));
        bool expected = r.at("Result") == "P" && bits >= 1024;
        bool got = cr::rsa_pkcs1_verify(n, e, hash, hx(r.at("Msg")), hx(r.at("Sig")));
        if (got != expected)
            throw test::Failure{"ring vector #" + std::to_string(count) + " (" + r.at("Digest") + ", " +
                                std::to_string(bits) + " bits): expected " + (expected ? "valid" : "invalid")};
        accepted += got;
        ++count;
    }
    CHECK_EQ(count, size_t(124));
    CHECK(accepted > 10);
}

TEST(crypto_rsa_pkcs1_openssl_vectors) {
    size_t count = 0;
    for (const auto& r : read_records("core/crypto_rsa_pkcs1_openssl.txt")) {
        Bytes n = hx(r.at("n")), e = hx(r.at("e")), msg = hx(r.at("msg")), sig = hx(r.at("sig"));
        const std::string& hash = r.at("hash");
        CHECK(cr::rsa_pkcs1_verify(n, e, hash, msg, sig));
        std::string other = hash == "sha1" ? "sha256" : "sha1";
        CHECK(!cr::rsa_pkcs1_verify(n, e, other, msg, sig));
        Bytes bad_sig = sig;
        bad_sig[bad_sig.size() - 1] ^= 1;
        CHECK(!cr::rsa_pkcs1_verify(n, e, hash, msg, bad_sig));
        Bytes bad_msg = msg;
        bad_msg.push_back(0);
        CHECK(!cr::rsa_pkcs1_verify(n, e, hash, bad_msg, sig));
        Bytes long_sig{0};
        append(long_sig, sig);
        CHECK(!cr::rsa_pkcs1_verify(n, e, hash, msg, long_sig));
        CHECK(!cr::rsa_pkcs1_verify(n, e, hash, msg, n));  // s >= n
        Bytes padded_n{0};
        append(padded_n, n);
        CHECK(!cr::rsa_pkcs1_verify(padded_n, e, hash, msg, long_sig));  // leading zero modulus
        Bytes padded_e{0};
        append(padded_e, e);
        CHECK(!cr::rsa_pkcs1_verify(n, padded_e, hash, msg, sig));
        ++count;
    }
    CHECK_EQ(count, size_t(32));
    CHECK_THROWS(cr::rsa_pkcs1_verify(Bytes(128, 0xff), hx("010001"), "md5", {}, Bytes(128)));
}

// --- Throughput (sanity; asserts only in optimized, non-sanitized builds) ----------

TEST(crypto_throughput_sanity) {
    Bytes key(32, 0x11), iv(16, 0x22);
    Bytes data(64 << 20, 0x5a);
    auto seconds = [](auto start) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    auto start = std::chrono::steady_clock::now();
    cr::aes_ctr_apply(key, iv, data);
    double ctr = seconds(start);
    start = std::chrono::steady_clock::now();
    auto digest = cr::sha256(data);
    double sha = seconds(start);
    start = std::chrono::steady_clock::now();
    cr::aes_cbc_decrypt(BytesView(key).first(16), iv, MutableBytesView(data).first(16 << 20));
    double cbc = seconds(start);
    std::printf("     AES-256-CTR 64 MiB: %.3f s (%.0f MiB/s), SHA-256 64 MiB: %.3f s (%.0f MiB/s), "
                "AES-128-CBC-dec 16 MiB: %.3f s [hw aes=%d sha2=%d]\n",
                ctr, 64 / ctr, sha, 64 / sha, cbc, int(cr::detail::hardware_aes_available()),
                int(cr::detail::hardware_sha256_available()));
    (void)digest;
    // Portable code paths (used where the CPU lacks the ARMv8 Cryptography Extensions).
    double ctr_sw = 0, sha_sw = 0;
    {
        struct Restore {
            ~Restore() { cr::detail::set_hardware_acceleration(true); }
        } restore;
        cr::detail::set_hardware_acceleration(false);
        MutableBytesView part = MutableBytesView(data).first(8 << 20);
        start = std::chrono::steady_clock::now();
        cr::aes_ctr_apply(key, iv, part);
        ctr_sw = seconds(start);
        start = std::chrono::steady_clock::now();
        digest = cr::sha256(part);
        sha_sw = seconds(start);
    }
    std::printf("     portable: AES-256-CTR %.0f MiB/s, SHA-256 %.0f MiB/s\n", 8 / ctr_sw, 8 / sha_sw);
#if defined(NDEBUG) && !defined(IPA_TEST_ASAN)
    CHECK(ctr < 2.0);
    CHECK(sha < 2.0);
#endif
}

TEST(crypto_sha1_hardware_matches_portable_on_random_inputs) {
    Rng rng{0x5a1};
    for (size_t size : {size_t(0), size_t(1), size_t(55), size_t(56), size_t(63), size_t(64), size_t(65), size_t(1000),
                        size_t(4096), size_t(65537)}) {
        Bytes data = rng.bytes(size);
        std::string results[2];
        int slot = 0;
        for_each_implementation([&] {
            cr::Sha1 hash;
            // Feed in uneven pieces to cross block boundaries.
            size_t at = 0, piece = 1;
            while (at < data.size()) {
                size_t n = std::min(piece, data.size() - at);
                hash.update(data.data() + at, n);
                at += n;
                piece = piece * 3 + 1;
            }
            results[slot++] = hex(hash.finish());
        });
        CHECK_EQ(results[0], results[1]);
    }
}
