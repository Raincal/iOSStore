// Helpers for the SAP host tests: a local SHA-256 (independent of core/crypto),
// the pinned asset bundle read straight from build/test-cache, and fixtures.
#pragma once

#include <array>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

#include "assets/sap_assets.h"
#include "core/bytes.h"
#include "core/error.h"
#include "tests/test.h"

namespace ipa::test::sap_support {

class Sha256 {
public:
    Sha256() { reset(); }
    void update(const void* input, size_t size) {
        const uint8_t* data = static_cast<const uint8_t*>(input);
        total_ += size;
        while (size != 0) {
            size_t take = std::min(size, size_t(64) - used_);
            std::memcpy(block_ + used_, data, take);
            used_ += take;
            data += take;
            size -= take;
            if (used_ == 64) {
                compress(block_);
                used_ = 0;
            }
        }
    }
    void update(BytesView data) { update(data.data(), data.size()); }
    std::string hex() {
        uint64_t bits = total_ * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (used_ != 56) update(&zero, 1);
        uint8_t length[8];
        store_be64(length, bits);
        update(length, 8);
        uint8_t digest[32];
        for (int i = 0; i < 8; ++i) store_be32(digest + 4 * i, state_[i]);
        reset();
        return hex_lower(BytesView(digest, 32));
    }

private:
    void reset() {
        static const uint32_t init[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                         0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::memcpy(state_, init, sizeof(state_));
        used_ = 0;
        total_ = 0;
    }
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void compress(const uint8_t* block) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = be32(block + 4 * i);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t t1 = h + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g, g = f, f = e, e = d + t1, d = c, c = b, b = a, a = t1 + t2;
        }
        state_[0] += a, state_[1] += b, state_[2] += c, state_[3] += d;
        state_[4] += e, state_[5] += f, state_[6] += g, state_[7] += h;
    }
    uint32_t state_[8];
    uint8_t block_[64];
    size_t used_ = 0;
    uint64_t total_ = 0;
};

inline std::string sha256_hex(BytesView data) {
    Sha256 hasher;
    hasher.update(data);
    return hasher.hex();
}

inline Bytes read_file(const std::string& path) {
    FILE* file = std::fopen(path.c_str(), "rb");
    if (!file) bail("cannot open " + path);
    std::fseek(file, 0, SEEK_END);
    long size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    Bytes bytes(size_t(size < 0 ? 0 : size));
    size_t read = bytes.empty() ? 0 : std::fread(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
    if (read != bytes.size()) bail("short read of " + path);
    return bytes;
}

inline std::string test_cache_root() { return repo_path("build/test-cache"); }

inline std::string sap_asset_dir() {
    return test_cache_root() + "/ipatool/sap/apple-assets-macos-27-26A434-arm64-v1";
}

// The pinned bundle read directly from the extracted test cache (no hashing),
// shared by all tests in the process. nullptr when the cache is absent.
inline std::shared_ptr<const assets::SapAssetBundle> pinned_bundle() {
    static std::shared_ptr<const assets::SapAssetBundle> bundle = [] {
        std::string dir = sap_asset_dir();
        if (FILE* probe = std::fopen((dir + "/CoreFP").c_str(), "rb")) {
            std::fclose(probe);
        } else {
            return std::shared_ptr<const assets::SapAssetBundle>();
        }
        auto loaded = std::make_shared<assets::SapAssetBundle>();
        loaded->apple_media_services = read_file(dir + "/AppleMediaServices");
        loaded->commerce = read_file(dir + "/commerce");
        loaded->core_fp = read_file(dir + "/CoreFP");
        loaded->core_fp_icxs = read_file(dir + "/CoreFP.icxs");
        return std::shared_ptr<const assets::SapAssetBundle>(std::move(loaded));
    }();
    return bundle;
}

inline bool env_enabled(const char* name) {
    const char* value = std::getenv(name);
    return value && std::string(value) == "1";
}

}  // namespace ipa::test::sap_support
