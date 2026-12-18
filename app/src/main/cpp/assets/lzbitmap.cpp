// Port of ipatool-rs src/lzbitmap.rs.

#include "assets/lzbitmap.h"

#include <array>
#include <cstring>

#include "core/error.h"

namespace ipa::assets::detail {
namespace {

constexpr uint8_t kMagic[4] = {'Z', 'B', 'M', 0x09};
constexpr size_t kMaxChunk = 0x8000;

size_t u24(const uint8_t* bytes) {
    return size_t(bytes[0]) | size_t(bytes[1]) << 8 | size_t(bytes[2]) << 16;
}

struct Bitmap {
    uint8_t bits = 0;
    uint8_t period_bytes = 0;
};

struct ChunkDecoder {
    BytesView input;
    size_t end;
    Bytes& output;
    size_t remaining;
    size_t data;
    size_t meta1;
    size_t meta2;
    size_t meta3;
    bool high_nibble = false;
    size_t period = 8;
    std::array<Bitmap, 12> bitmaps{};

    void read_bitmaps() {
        size_t at = end - 17;
        unsigned bit = 0;
        for (Bitmap& bitmap : bitmaps) {
            uint8_t bits = 0;
            uint8_t period_bytes = 0;
            for (unsigned index = 0; index < 10; ++index) {
                if (at >= input.size()) bail("truncated LZBITMAP bitmap table");
                uint8_t value = (input[at] >> bit) & 1;
                if (index < 8)
                    bits |= uint8_t(value << index);
                else
                    period_bytes |= uint8_t(value << (index - 8));
                if (++bit == 8) {
                    bit = 0;
                    ++at;
                }
            }
            if (period_bytes > 2) bail("invalid LZBITMAP repetition period width");
            bitmap = Bitmap{bits, period_bytes};
        }
    }

    uint8_t read_nibble() {
        if (meta3 >= end || meta3 >= input.size()) bail("truncated LZBITMAP bitmap numbers");
        uint8_t byte = input[meta3];
        if (high_nibble) {
            high_nibble = false;
            ++meta3;
            return byte >> 4;
        }
        high_nibble = true;
        return byte & 15;
    }

    void rewind_nibble() {
        if (high_nibble) {
            high_nibble = false;
        } else {
            high_nibble = true;
            --meta3;
        }
    }

    size_t repetition_count() {
        if (remaining <= 8) return 1;
        uint8_t nibble = read_nibble();
        if (nibble != 15) {
            rewind_nibble();
            return 1;
        }
        size_t count = 4;
        while (nibble == 15) {
            nibble = read_nibble();
            count += nibble;
            if (count > kMaxChunk) bail("LZBITMAP repetition count is too large");
        }
        return count;
    }

    void apply_number(uint8_t number) {
        if (number == 15) bail("invalid LZBITMAP bitmap number");
        Bitmap bitmap;
        if (number <= 2) {
            if (meta2 >= end || meta2 >= input.size()) bail("truncated LZBITMAP inline bitmap");
            bitmap = Bitmap{input[meta2], number};
            ++meta2;
        } else {
            bitmap = bitmaps[number - 3];
        }
        apply(bitmap);
    }

    void apply(Bitmap bitmap) {
        if (bitmap.period_bytes != 0) {
            period = 0;
            for (size_t index = 0; index < bitmap.period_bytes; ++index) {
                if (meta1 >= end || meta1 >= input.size())
                    bail("truncated LZBITMAP repetition period");
                period |= size_t(input[meta1]) << (8 * index);
                ++meta1;
            }
        }
        if (period == 0) bail("zero LZBITMAP repetition period");
        for (unsigned bit = 0; bit < 8; ++bit) {
            if (remaining == 0) break;
            uint8_t byte;
            if (bitmap.bits & (1u << bit)) {
                if (data >= end || data >= input.size()) bail("truncated LZBITMAP literals");
                byte = input[data++];
            } else {
                if (output.size() < period) bail("LZBITMAP period precedes output");
                byte = output[output.size() - period];
            }
            output.push_back(byte);
            --remaining;
        }
    }
};

void decode_compressed_chunk(BytesView input, size_t pos, size_t end, size_t decoded_size,
                             Bytes& output) {
    size_t length = end - pos;
    if (length < 32) bail("LZBITMAP compressed chunk is too short");
    size_t offsets[3] = {u24(&input[pos + 6]), u24(&input[pos + 9]), u24(&input[pos + 12])};
    for (size_t offset : offsets)
        if (offset >= length) bail("LZBITMAP metadata offset exceeds chunk");
    ChunkDecoder decoder{input,           end,           output,        decoded_size, pos + 15,
                         pos + offsets[0], pos + offsets[1], pos + offsets[2]};
    decoder.read_bitmaps();
    while (decoder.remaining > 0) {
        uint8_t number = decoder.read_nibble();
        size_t repeat = decoder.repetition_count();
        for (size_t i = 0; i < repeat; ++i) decoder.apply_number(number);
    }
}

}  // namespace

Bytes lzbitmap_decompress(BytesView input, size_t maximum_size) {
    if (input.size() < 4 || std::memcmp(input.data(), kMagic, 4) != 0)
        bail("invalid LZBITMAP magic");
    Bytes output;
    output.reserve(std::min<size_t>(maximum_size, 1 << 20));
    size_t pos = 4;
    for (;;) {
        if (pos + 6 > input.size()) bail("truncated LZBITMAP chunk header");
        size_t length = u24(&input[pos]);
        size_t decoded_size = u24(&input[pos + 3]);
        size_t end = pos + length;
        if (length < 6 || end > input.size() || decoded_size > kMaxChunk)
            bail("invalid LZBITMAP chunk size");
        if (decoded_size > maximum_size || output.size() > maximum_size - decoded_size)
            bail("LZBITMAP output exceeds expected size");
        if (length == decoded_size + 6) {
            output.insert(output.end(), input.begin() + pos + 6, input.begin() + end);
        } else {
            decode_compressed_chunk(input, pos, end, decoded_size, output);
        }
        pos = end;
        if (decoded_size == 0) return output;
    }
}

}  // namespace ipa::assets::detail
