// Deterministic inputs for the LZFSE/LZVN fixtures in tests/data/assets.
// The compressed fixtures were produced on macOS with
//   compression_tool -encode -a lzfse -i <input> -o <name>.lzfse
// from exactly these generators (see tests/data/assets/README.md).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "core/bytes.h"

namespace ipa::test::assets {

struct Rng {
    uint64_t state;
    uint64_t next() {
        state ^= state >> 12;
        state ^= state << 25;
        state ^= state >> 27;
        return state * 0x2545F4914F6CDD1DULL;
    }
};

inline Bytes make_vector(std::string_view kind) {
    Bytes out;
    Rng rng{0x9e3779b97f4a7c15ULL};
    static const char* const kWords[] = {
        "apple",  "store",   "fair",    "play",   "segment", "cluster", "volume", "catalog",
        "extent", "inode",   "decmpfs", "lzfse",  "bitmap",  "dyld",    "cache",  "image",
        "header", "payload", "android", "phone",  "kernel",  "signal",  "zero",   "one",
        "lorem",  "ipsum",   "dolor",   "sit",    "amet",    "the",     "quick",  "brown"};
    auto words = [&](size_t size) {
        while (out.size() < size) {
            const char* word = kWords[rng.next() % 32];
            append(out, std::string_view(word));
            uint64_t r = rng.next() % 16;
            out.push_back(r == 0 ? '\n' : r == 1 ? '.' : ' ');
        }
        out.resize(size);
    };
    if (kind == "text_small") {
        words(300);
    } else if (kind == "text_large") {
        words(200000);
    } else if (kind == "zeros") {
        out.assign(200000, 0);
    } else if (kind == "random") {
        while (out.size() < 30000) out.push_back(uint8_t(rng.next() >> 56));
    } else if (kind == "binary_mixed") {
        // Struct-like records with small integers, pointers and string tables.
        uint64_t pointer = 0x1000000000ULL;
        while (out.size() < 150000) {
            uint64_t r = rng.next();
            switch (r % 4) {
                case 0:
                    pointer += (r >> 8) % 4096;
                    put_le64(out, pointer);
                    break;
                case 1:
                    put_le32(out, uint32_t((r >> 16) % 300));
                    put_le32(out, 0);
                    break;
                case 2:
                    append(out, std::string_view(kWords[(r >> 20) % 32]));
                    out.push_back(0);
                    break;
                default:
                    for (int i = 0; i < 8; ++i) out.push_back(uint8_t(rng.next() >> 60));
            }
        }
        out.resize(150000);
    }
    return out;
}

inline const char* const kVectorKinds[] = {"text_small", "text_large", "zeros", "random",
                                           "binary_mixed"};

}  // namespace ipa::test::assets
