// core/compress: zlib-backed inflate/deflate, streaming adapters and CRC-32.
#include <algorithm>
#include <format>
#include <random>

#include "core/bytes.h"
#include "core/compress.h"
#include "core/error.h"
#include "core/io.h"
#include "tests/test.h"

using namespace ipa;

namespace {

const std::string kText = "hello hello hello hello, iDroid Store!";

Bytes pseudo_random(size_t size, uint32_t seed, bool compressible) {
    std::mt19937 rng(seed);
    Bytes out(size);
    for (size_t i = 0; i < size; ++i) {
        out[i] = compressible ? uint8_t("abcdefgh"[rng() % 8]) : uint8_t(rng());
    }
    return out;
}

// Reader that hands out at most `step` bytes per read() call.
class TrickleReader final : public Reader {
public:
    TrickleReader(BytesView data, size_t step) : data_(data), step_(step) {}
    size_t read(uint8_t* buffer, size_t size) override {
        size_t count = std::min({size, step_, data_.size() - position_});
        std::memcpy(buffer, data_.data() + position_, count);
        position_ += count;
        return count;
    }

private:
    BytesView data_;
    size_t step_;
    size_t position_ = 0;
};

}  // namespace

TEST(compress_inflates_python_zlib_vectors) {
    // Produced by CPython's zlib/gzip (system zlib), level 6.
    CHECK_EQ(to_string(compress::inflate(from_hex("789ccb48cdc9c957c840277514325d8af2335314824bf28b521501106a0da6"),
                                         compress::Format::Zlib)),
             kText);
    CHECK_EQ(to_string(compress::inflate(from_hex("cb48cdc9c957c840277514325d8af2335314824bf28b521501"))), kText);
    Bytes gzip = from_hex("1f8b08000000000002ffcb48cdc9c957c840277514325d8af2335314824bf28b521501855a9c7f26000000");
    CHECK_EQ(to_string(compress::inflate(gzip, compress::Format::Gzip)), kText);
    CHECK_EQ(to_string(compress::inflate(gzip, compress::Format::Auto)), kText);
    CHECK_EQ(to_string(compress::inflate(from_hex("789ccb48cdc9c957c840277514325d8af2335314824bf28b521501106a0da6"),
                                         compress::Format::Auto)),
             kText);
    CHECK_EQ(compress::crc32(view(std::string_view("123456789"))), 0xCBF43926u);
    CHECK_EQ(compress::crc32(BytesView{}), 0u);
    // Incremental CRC equals one-shot CRC.
    uint32_t crc = compress::crc32(0, reinterpret_cast<const uint8_t*>("1234"), 4);
    crc = compress::crc32(crc, reinterpret_cast<const uint8_t*>("56789"), 5);
    CHECK_EQ(crc, 0xCBF43926u);
}

TEST(compress_round_trips_every_format) {
    for (auto format : {compress::Format::Raw, compress::Format::Zlib, compress::Format::Gzip}) {
        for (size_t size : {size_t(0), size_t(1), size_t(1000), size_t(300000)}) {
            for (bool compressible : {true, false}) {
                Bytes data = pseudo_random(size, uint32_t(size + 7), compressible);
                for (int level : {0, 1, 6, 9}) {
                    Bytes packed = compress::deflate(data, format, level);
                    CHECK(compress::inflate(packed, format) == data);
                    if (format != compress::Format::Raw) CHECK(compress::inflate(packed, compress::Format::Auto) == data);
                }
            }
        }
    }
    // Raw deflate of the default level matches zlib's own output for the same input.
    CHECK_EQ(hex_lower(compress::deflate(view(kText))), std::string("cb48cdc9c957c840277514325d8af2335314824bf28b521501"));
}

TEST(compress_rejects_corrupt_truncated_and_oversized_data) {
    Bytes data = pseudo_random(100000, 3, true);
    Bytes packed = compress::deflate(data);
    Bytes truncated(packed.begin(), packed.begin() + long(packed.size() / 2));
    CHECK_THROWS(compress::inflate(truncated));
    CHECK_THROWS(compress::inflate(Bytes{0xff, 0xff, 0xff, 0xff}));
    CHECK_THROWS(compress::inflate(packed, compress::Format::Zlib));  // missing zlib header
    // Limits: exact size passes, one byte less fails.
    CHECK(compress::inflate(packed, compress::Format::Raw, data.size()) == data);
    CHECK_THROWS(compress::inflate(packed, compress::Format::Raw, data.size() - 1));
    CHECK(compress::inflate(compress::deflate(BytesView{}), compress::Format::Raw, 0).empty());
    try {
        compress::inflate(packed, compress::Format::Raw, 10);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.message().find("limit") != std::string::npos);
    }
    // Streaming reader detects truncation too.
    MemoryReader reader(truncated);
    compress::InflateReader inflater(reader);
    CHECK_THROWS(inflater.read_to_end());
}

TEST(compress_streaming_reader_and_writer) {
    Bytes data = pseudo_random(3 * 1024 * 1024 + 17, 11, true);
    Bytes packed;
    VectorWriter sink(packed);
    {
        compress::DeflateWriter writer(sink, 6);
        // Uneven chunk sizes.
        size_t offset = 0, step = 1;
        while (offset < data.size()) {
            size_t count = std::min(step, data.size() - offset);
            writer.write(data.data() + offset, count);
            offset += count;
            step = step * 3 % 100003 + 1;
        }
        writer.finish();
        writer.finish();  // idempotent
        CHECK_EQ(writer.total_in(), uint64_t(data.size()));
        CHECK_EQ(writer.total_out(), uint64_t(packed.size()));
        CHECK_THROWS(writer.write(data.data(), 1));
    }
    CHECK(compress::inflate(packed) == data);

    // Trailing bytes after the deflate stream are not consumed into the output.
    Bytes with_tail = packed;
    with_tail.push_back(0xAA);
    for (size_t step : {size_t(1), size_t(7), size_t(65536), size_t(1 << 20)}) {
        TrickleReader source(step == 1 ? BytesView(packed) : BytesView(with_tail), step);
        compress::InflateReader inflater(source);
        Bytes out;
        uint8_t buffer[4096];
        for (;;) {
            size_t count = inflater.read(buffer, step == 1 ? 1 : sizeof buffer);
            if (count == 0) break;
            out.insert(out.end(), buffer, buffer + count);
            if (step == 1 && out.size() > 70000) break;  // keep the 1-byte case fast
        }
        if (step == 1) {
            CHECK(std::equal(out.begin(), out.end(), data.begin()));
        } else {
            CHECK(out == data);
            CHECK_EQ(inflater.total_in(), uint64_t(packed.size()));
            CHECK_EQ(inflater.read(buffer, sizeof buffer), size_t(0));
        }
    }

    // Gzip and zlib through the streaming writer.
    for (auto format : {compress::Format::Zlib, compress::Format::Gzip}) {
        Bytes framed;
        VectorWriter framed_sink(framed);
        compress::DeflateWriter writer(framed_sink, 9, format);
        writer.write(view(kText));
        writer.finish();
        MemoryReader source(framed);
        compress::InflateReader inflater(source, compress::Format::Auto);
        CHECK_EQ(to_string(inflater.read_to_end()), kText);
    }
}

namespace {
ipa::Bytes parallel_deflate(ipa::BytesView input, unsigned threads, size_t piece) {
    ipa::Bytes out;
    ipa::VectorWriter sink(out);
    ipa::compress::ParallelDeflateWriter writer(sink, 6, threads);
    for (size_t at = 0; at < input.size(); at += piece) {
        size_t n = std::min(piece, input.size() - at);
        writer.write(input.data() + at, n);
    }
    writer.finish();
    return out;
}
}  // namespace

TEST(compress_parallel_deflate_round_trips_and_is_deterministic) {
    using namespace ipa;
    constexpr size_t B = compress::ParallelDeflateWriter::kBlockSize;
    // Compressible text with some randomness, spanning several blocks.
    Bytes big;
    uint32_t seed = 12345;
    while (big.size() < 5 * B + 777) {
        seed = seed * 1103515245u + 12345u;
        std::string word = std::format("record {} value {} ", seed % 1000, (seed >> 8) % 97);
        big.insert(big.end(), word.begin(), word.end());
        if (seed % 7 == 0) big.push_back(uint8_t(seed >> 16));
    }
    for (size_t size : {size_t(0), size_t(1), B - 1, B, B + 1, 2 * B, big.size()}) {
        BytesView input(big.data(), size);
        Bytes two = parallel_deflate(input, 2, 4096);
        Bytes eight = parallel_deflate(input, 8, 300000);
        CHECK(two == eight);  // block layout is independent of threads and write sizes
        Bytes back = compress::inflate(two, compress::Format::Raw);
        CHECK(back == Bytes(input.begin(), input.end()));
    }
    Bytes serial = compress::deflate(big, compress::Format::Raw, 6);
    Bytes parallel = parallel_deflate(big, 4, 65536);
    // Dictionary priming keeps the ratio within 1% of serial deflate.
    CHECK(parallel.size() < serial.size() + serial.size() / 100);
}
