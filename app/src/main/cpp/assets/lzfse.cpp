// LZFSE / LZVN decoding (see lzfse.h). Written from Apple's lzfse reference
// format; validation mirrors the lzfse_rust 0.2 decoder used by ipatool-rs.

#include "assets/lzfse.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <string>
#include <vector>

#include "core/error.h"

namespace ipa::assets::detail {
namespace {

constexpr uint32_t kMagicEos = 0x24787662;  // "bvx$"
constexpr uint32_t kMagicRaw = 0x2d787662;  // "bvx-"
constexpr uint32_t kMagicV1 = 0x31787662;   // "bvx1"
constexpr uint32_t kMagicV2 = 0x32787662;   // "bvx2"
constexpr uint32_t kMagicVn = 0x6e787662;   // "bvxn"

constexpr uint32_t kLmdsPerBlock = 10000;
constexpr uint32_t kLiteralsPerBlock = 4 * kLmdsPerBlock;

constexpr int kLSymbols = 20;
constexpr int kMSymbols = 20;
constexpr int kDSymbols = 64;
constexpr int kUSymbols = 256;
constexpr int kLStates = 64;
constexpr int kMStates = 64;
constexpr int kDStates = 256;
constexpr int kUStates = 1024;
constexpr uint32_t kMaxLBits = 14;
constexpr uint32_t kMaxMBits = 17;
constexpr uint32_t kMaxDBits = 23;
constexpr uint32_t kMaxUBits = 10;
constexpr uint32_t kMaxMValue = 2359;

constexpr int kNWeights = kLSymbols + kMSymbols + kDSymbols + kUSymbols;  // 360
constexpr int kLOffset = 0;
constexpr int kMOffset = kLSymbols;
constexpr int kDOffset = kMOffset + kMSymbols;
constexpr int kUOffset = kDOffset + kDSymbols;

constexpr size_t kV1HeaderSize = 0x32;
constexpr size_t kV1WeightPayloadBytes = kNWeights * 2 + 2;
constexpr size_t kV2HeaderSize = 0x20;
constexpr size_t kV2WeightPayloadBytesMax = (kNWeights * 14 + 7) / 8;
constexpr size_t kVnHeaderSize = 0x0c;
constexpr size_t kRawHeaderSize = 0x08;

constexpr std::array<uint8_t, kLSymbols> kLExtraBits = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                        0, 0, 0, 0, 0, 0, 2, 3, 5, 8};
constexpr std::array<int32_t, kLSymbols> kLBaseValue = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                        10, 11, 12, 13, 14, 15, 16, 20, 28, 60};
constexpr std::array<uint8_t, kMSymbols> kMExtraBits = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                                        0, 0, 0, 0, 0, 0, 3, 5, 8, 11};
constexpr std::array<int32_t, kMSymbols> kMBaseValue = {0,  1,  2,  3,  4,  5,  6,  7,  8,  9,
                                                        10, 11, 12, 13, 14, 15, 16, 24, 56, 312};
constexpr std::array<uint8_t, kDSymbols> kDExtraBits = {
    0,  0,  0,  0,  1,  1,  1,  1,  2,  2,  2,  2,  3,  3,  3,  3,  4,  4,  4,  4,  5,  5,
    5,  5,  6,  6,  6,  6,  7,  7,  7,  7,  8,  8,  8,  8,  9,  9,  9,  9,  10, 10, 10, 10,
    11, 11, 11, 11, 12, 12, 12, 12, 13, 13, 13, 13, 14, 14, 14, 14, 15, 15, 15, 15};
constexpr std::array<int32_t, kDSymbols> kDBaseValue = {
    0,      1,      2,      3,      4,      6,      8,      10,     12,    16,    20,
    24,     28,     36,     44,     52,     60,     76,     92,     108,   124,   156,
    188,    220,    252,    316,    380,    444,    508,    636,    764,   892,   1020,
    1276,   1532,   1788,   2044,   2556,   3068,   3580,   4092,   5116,  6140,  7164,
    8188,   10236,  12284,  14332,  16380,  20476,  24572,  28668,  32764, 40956, 49148,
    57340,  65532,  81916,  98300,  114684, 131068, 163836, 196604, 229372};

constexpr std::array<uint8_t, 32> kWeightBits = {2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14,
                                                 2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14};
constexpr std::array<int8_t, 32> kWeightValues = {0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1,
                                                  0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1};

[[noreturn]] void fail(std::string_view what) { bail("lzfse: " + std::string(what)); }

uint32_t get_bits(uint64_t value, unsigned offset, unsigned count) {
    return uint32_t((value >> offset) & ((uint64_t(1) << count) - 1));
}

// Backward bit stream: bits are consumed from the end of `view` towards its
// start, the most recently loaded byte being the most significant. The first
// 64 bits of the view are a guard region that must never be consumed (the
// encoder pads literal streams with the preceding header bytes and LMD streams
// with 8 leading zero bytes), matching lzfse_rust's BitReader::finalize.
class BitReader {
public:
    BitReader(const uint8_t* view, size_t length, unsigned off) : view_(view), length_(length) {
        if (length < 8) fail("bit stream is shorter than 8 bytes");
        position_ = uint64_t(length) * 8 - off;
        if (off != 0 && (view[length - 1] >> (8 - off)) != 0) fail("bad bit stream");
    }

    uint32_t pull(unsigned count) {
        if (uint64_t(count) + 64 > position_) fail("bit stream underflow");
        position_ -= count;
        size_t byte = size_t(position_ >> 3);
        uint64_t word;
        if (byte + 8 <= length_) {
            word = le64(view_ + byte);
        } else {
            word = 0;
            for (size_t i = byte; i < length_; ++i) word |= uint64_t(view_[i]) << (8 * (i - byte));
        }
        return uint32_t((word >> (position_ & 7)) & ((uint64_t(1) << count) - 1));
    }

private:
    const uint8_t* view_;
    size_t length_;
    uint64_t position_;
};

struct LiteralEntry {
    uint8_t k = 0;
    uint8_t symbol = 0;
    int16_t delta = 0;
};

struct ValueEntry {
    uint8_t total_bits = 0;
    uint8_t value_bits = 0;
    int16_t delta = 0;
    int32_t base = 0;
};

void build_literal_table(const uint16_t* weights, std::array<LiteralEntry, kUStates>& table) {
    const uint32_t n_states = kUStates;
    const int n_clz = std::countl_zero(n_states);
    uint32_t total = 0;
    for (int i = 0; i < kUSymbols; ++i) {
        uint32_t w = weights[i];
        if (w == 0) continue;
        int k = std::countl_zero(w) - n_clz;
        uint32_t x = ((n_states << 1) >> k) - w;
        for (uint32_t j = 0; j < w; ++j) {
            LiteralEntry& e = table[total + j];
            e.symbol = uint8_t(i);
            if (j < x) {
                e.k = uint8_t(k);
                e.delta = int16_t(int32_t((w + j) << k) - int32_t(n_states));
            } else {
                e.k = uint8_t(k - 1);
                e.delta = int16_t((j - x) << (k - 1));
            }
        }
        total += w;
    }
    for (uint32_t i = total; i < n_states; ++i) table[i] = LiteralEntry{0, 0, int16_t(i)};
}

template <size_t N>
void build_value_table(const uint16_t* weights, int n_symbols, const uint8_t* extra_bits,
                       const int32_t* base_values, std::array<ValueEntry, N>& table) {
    const uint32_t n_states = N;
    const int n_clz = std::countl_zero(n_states);
    uint32_t total = 0;
    for (int i = 0; i < n_symbols; ++i) {
        uint32_t w = weights[i];
        if (w == 0) continue;
        int k = std::countl_zero(w) - n_clz;
        uint32_t x = ((n_states << 1) >> k) - w;
        for (uint32_t j = 0; j < w; ++j) {
            ValueEntry& e = table[total + j];
            e.value_bits = extra_bits[i];
            e.base = base_values[i];
            if (j < x) {
                e.total_bits = uint8_t(k + extra_bits[i]);
                e.delta = int16_t(int32_t((w + j) << k) - int32_t(n_states));
            } else {
                e.total_bits = uint8_t(k - 1 + extra_bits[i]);
                e.delta = int16_t((j - x) << (k - 1));
            }
        }
        total += w;
    }
    for (uint32_t i = total; i < n_states; ++i) table[i] = ValueEntry{0, 0, int16_t(i), 0};
}

inline uint8_t decode_literal(const std::array<LiteralEntry, kUStates>& table, uint32_t& state,
                              BitReader& bits) {
    const LiteralEntry e = table[state];
    state = uint32_t(int32_t(bits.pull(e.k)) + e.delta);
    return e.symbol;
}

template <size_t N>
inline uint32_t decode_value(const std::array<ValueEntry, N>& table, uint32_t& state,
                             BitReader& bits) {
    const ValueEntry e = table[state];
    uint32_t state_and_value = bits.pull(e.total_bits);
    state = uint32_t(int32_t(state_and_value >> e.value_bits) + e.delta);
    return uint32_t(e.base) + (state_and_value & ((uint32_t(1) << e.value_bits) - 1));
}

struct LiteralParam {
    uint32_t num = 0;
    uint32_t n_payload_bytes = 0;
    uint32_t bits = 0;
    std::array<uint16_t, 4> state{};
};

struct LmdParam {
    uint32_t num = 0;
    uint32_t n_payload_bytes = 0;
    uint32_t bits = 0;
    std::array<uint16_t, 3> state{};
};

struct FseHeader {
    uint32_t n_raw_bytes = 0;
    LiteralParam literal;
    LmdParam lmd;
    size_t header_size = 0;  // literal payload starts here
    std::array<uint16_t, kNWeights> weights{};
};

void validate(const FseHeader& h) {
    const LmdParam& lmd = h.lmd;
    if (lmd.num > kLmdsPerBlock || lmd.n_payload_bytes < 8 ||
        uint64_t(lmd.n_payload_bytes) >
            1024 + 8 + (uint64_t(lmd.num) * (kMaxLBits + kMaxMBits + kMaxDBits) + 7) / 8)
        fail("bad LMD count " + std::to_string(lmd.num));
    if (lmd.bits > 7) fail("bad LMD bits");
    if (lmd.state[0] >= kLStates || lmd.state[1] >= kMStates || lmd.state[2] >= kDStates)
        fail("bad LMD state");
    const LiteralParam& lit = h.literal;
    if (lit.num % 4 != 0 || lit.num > kLiteralsPerBlock ||
        uint64_t(lit.n_payload_bytes) > 1024 + (uint64_t(lit.num) * kMaxUBits + 7) / 8)
        fail("bad literal count " + std::to_string(lit.num));
    if (lit.bits > 7) fail("bad literal bits");
    for (uint16_t s : lit.state)
        if (s >= kUStates) fail("bad literal state");
    if (uint64_t(h.n_raw_bytes) > uint64_t(lit.num) + uint64_t(lmd.num) * kMaxMValue)
        fail("bad raw byte count");
}

void check_weight_totals(const std::array<uint16_t, kNWeights>& w) {
    auto total = [&](int offset, int count) {
        uint32_t sum = 0;
        for (int i = 0; i < count; ++i) sum += w[offset + i];
        return sum;
    };
    if (total(kLOffset, kLSymbols) > kLStates || total(kMOffset, kMSymbols) > kMStates ||
        total(kDOffset, kDSymbols) > kDStates || total(kUOffset, kUSymbols) > kUStates)
        fail("bad weight payload");
}

FseHeader parse_v1(const uint8_t* p, size_t available) {
    if (available < kV1HeaderSize + kV1WeightPayloadBytes) fail("truncated v1 block header");
    FseHeader h;
    h.n_raw_bytes = le32(p + 4);
    uint32_t n_payload_bytes = le32(p + 8);
    h.literal.num = le32(p + 12);
    h.lmd.num = le32(p + 16);
    h.literal.n_payload_bytes = le32(p + 20);
    h.lmd.n_payload_bytes = le32(p + 24);
    h.literal.bits = uint32_t(0) - le32(p + 28);
    for (int i = 0; i < 4; ++i) h.literal.state[i] = le16(p + 32 + 2 * i);
    h.lmd.bits = uint32_t(0) - le32(p + 40);
    for (int i = 0; i < 3; ++i) h.lmd.state[i] = le16(p + 44 + 2 * i);
    if (n_payload_bytes < h.literal.n_payload_bytes + h.lmd.n_payload_bytes)
        fail("bad payload count");
    validate(h);
    for (int i = 0; i < kNWeights; ++i) h.weights[i] = le16(p + kV1HeaderSize + 2 * i);
    check_weight_totals(h.weights);
    h.header_size = kV1HeaderSize + kV1WeightPayloadBytes;
    return h;
}

FseHeader parse_v2(const uint8_t* p, size_t available) {
    if (available < kV2HeaderSize) fail("truncated v2 block header");
    FseHeader h;
    h.n_raw_bytes = le32(p + 4);
    uint64_t v0 = le64(p + 8);
    h.literal.num = get_bits(v0, 0, 20);
    h.literal.n_payload_bytes = get_bits(v0, 20, 20);
    h.lmd.num = get_bits(v0, 40, 20);
    h.literal.bits = 7 - get_bits(v0, 60, 3);
    uint64_t v1 = le64(p + 16);
    for (int i = 0; i < 4; ++i) h.literal.state[i] = uint16_t(get_bits(v1, 10 * i, 10));
    h.lmd.n_payload_bytes = get_bits(v1, 40, 20);
    h.lmd.bits = 7 - get_bits(v1, 60, 3);
    uint64_t v2 = le64(p + 24);
    uint32_t header_size = get_bits(v2, 0, 32);
    h.lmd.state[0] = uint16_t(get_bits(v2, 32, 10));
    h.lmd.state[1] = uint16_t(get_bits(v2, 42, 10));
    h.lmd.state[2] = uint16_t(get_bits(v2, 52, 10));
    if (header_size < kV2HeaderSize) fail("bad weight payload");
    uint32_t n_weight_bytes = header_size - uint32_t(kV2HeaderSize);
    if (n_weight_bytes > kV2WeightPayloadBytesMax) fail("bad weight payload");
    validate(h);
    if (available < kV2HeaderSize + n_weight_bytes) fail("truncated v2 weight payload");
    const uint8_t* src = p + kV2HeaderSize;
    uint64_t accum = 0;
    int accum_bits = 0;
    size_t i = 0;
    for (int index = 0; index < kNWeights; ++index) {
        while (i != n_weight_bytes && accum_bits <= 24) {
            accum |= uint64_t(src[i]) << accum_bits;
            accum_bits += 8;
            ++i;
        }
        unsigned code = unsigned(accum & 0x1f);
        int n_bits = kWeightBits[code];
        uint32_t w;
        if (n_bits == 8)
            w = 8 + uint32_t((accum >> 4) & 0xf);
        else if (n_bits == 14)
            w = 24 + uint32_t((accum >> 4) & 0x3ff);
        else
            w = uint32_t(kWeightValues[code]);
        h.weights[index] = uint16_t(w);
        accum >>= n_bits;
        accum_bits -= n_bits;
    }
    if (accum_bits < 0) fail("weight payload underflow");
    if (accum_bits >= 8 || i != n_weight_bytes) fail("weight payload overflow");
    check_weight_totals(h.weights);
    h.header_size = header_size;
    return h;
}

// Shared match copy: `distance` bytes back, overlapping copies repeat.
inline void copy_match(uint8_t* dst, size_t distance, size_t length) {
    const uint8_t* src = dst - distance;
    if (distance == 1) {
        std::memset(dst, *src, length);
        return;
    }
    while (length > 0) {
        size_t chunk = std::min(distance, length);
        std::memcpy(dst, src, chunk);
        dst += chunk;
        src += chunk;
        length -= chunk;
    }
}

struct FseTables {
    std::array<ValueEntry, kLStates> l;
    std::array<ValueEntry, kMStates> m;
    std::array<ValueEntry, kDStates> d;
    std::array<LiteralEntry, kUStates> u;
};

// Decodes one compressed block whose header starts at `p`; returns bytes consumed.
size_t decode_fse_block(const uint8_t* p, size_t available, bool v2, Bytes& out,
                        size_t stream_start, size_t max_output,
                        FseTables& tables, std::vector<uint8_t>& literals) {
    FseHeader h = v2 ? parse_v2(p, available) : parse_v1(p, available);
    const size_t lit_start = h.header_size;
    if (lit_start < 8) fail("bad header size");
    const size_t lmd_start = lit_start + h.literal.n_payload_bytes;
    const size_t block_end = lmd_start + h.lmd.n_payload_bytes;
    if (block_end > available) fail("truncated block payload");

    build_value_table(h.weights.data() + kLOffset, kLSymbols, kLExtraBits.data(),
                      kLBaseValue.data(), tables.l);
    build_value_table(h.weights.data() + kMOffset, kMSymbols, kMExtraBits.data(),
                      kMBaseValue.data(), tables.m);
    build_value_table(h.weights.data() + kDOffset, kDSymbols, kDExtraBits.data(),
                      kDBaseValue.data(), tables.d);
    build_literal_table(h.weights.data() + kUOffset, tables.u);

    // Literals: the bit view starts 8 bytes before the payload (guard region).
    const size_t need_literals = size_t(h.literal.num) + 4;
    if (literals.size() < need_literals) literals.resize(need_literals);
    {
        BitReader bits(p + lit_start - 8, size_t(h.literal.n_payload_bytes) + 8, h.literal.bits);
        uint32_t s0 = h.literal.state[0], s1 = h.literal.state[1], s2 = h.literal.state[2],
                 s3 = h.literal.state[3];
        for (uint32_t i = 0; i < h.literal.num; i += 4) {
            literals[i + 0] = decode_literal(tables.u, s0, bits);
            literals[i + 1] = decode_literal(tables.u, s1, bits);
            literals[i + 2] = decode_literal(tables.u, s2, bits);
            literals[i + 3] = decode_literal(tables.u, s3, bits);
        }
        if (s0 != 0 || s1 != 0 || s2 != 0 || s3 != 0) fail("bad literal payload");
    }

    const size_t block_start = out.size();
    if (h.n_raw_bytes > max_output || block_start - stream_start > max_output - h.n_raw_bytes)
        fail("decoded output exceeds the expected size");
    out.resize(block_start + h.n_raw_bytes);
    uint8_t* const base = out.data();
    size_t pos = block_start;
    const size_t end = block_start + h.n_raw_bytes;

    BitReader bits(p + lmd_start, h.lmd.n_payload_bytes, h.lmd.bits);
    uint32_t l_state = h.lmd.state[0], m_state = h.lmd.state[1], d_state = h.lmd.state[2];
    uint32_t literal_index = 0;
    uint32_t distance = 0;
    for (uint32_t n = 0; n < h.lmd.num; ++n) {
        uint32_t literal_len = decode_value(tables.l, l_state, bits);
        uint32_t match_len = decode_value(tables.m, m_state, bits);
        uint32_t new_distance = decode_value(tables.d, d_state, bits);
        if (new_distance != 0) distance = new_distance;
        if (literal_len > h.literal.num - literal_index) fail("bad LMD payload");
        if (literal_len > end - pos) fail("bad LMD payload");
        std::memcpy(base + pos, literals.data() + literal_index, literal_len);
        literal_index += literal_len;
        pos += literal_len;
        if (match_len != 0) {
            if (distance == 0 || distance > pos - stream_start) fail("bad match distance");
            if (match_len > end - pos) fail("bad LMD payload");
            copy_match(base + pos, distance, match_len);
            pos += match_len;
        }
    }
    if (l_state != 0 || m_state != 0 || d_state != 0 || pos != end) fail("bad LMD payload");
    return block_end;
}

// LZVN opcode classes.
enum class Op : uint8_t { SmlD, MedD, LrgD, PreD, SmlM, LrgM, SmlL, LrgL, Nop, Eos, Udef };

constexpr std::array<Op, 256> make_op_table() {
    std::array<Op, 256> table{};
    for (int i = 0; i < 256; ++i) {
        Op op;
        if (i >= 0xf0)
            op = i == 0xf0 ? Op::LrgM : Op::SmlM;
        else if (i >= 0xe0)
            op = i == 0xe0 ? Op::LrgL : Op::SmlL;
        else if (i >= 0xd0)
            op = Op::Udef;
        else if (i >= 0xa0 && i < 0xc0)
            op = Op::MedD;
        else if (i >= 0x70 && i < 0x80)
            op = Op::Udef;
        else if ((i & 7) == 7)
            op = Op::LrgD;
        else if ((i & 7) == 6) {
            if (i == 0x06)
                op = Op::Eos;
            else if (i == 0x0e || i == 0x16)
                op = Op::Nop;
            else if (i < 0x40)
                op = Op::Udef;
            else
                op = Op::PreD;
        } else
            op = Op::SmlD;
        table[i] = op;
    }
    return table;
}
constexpr std::array<Op, 256> kOpTable = make_op_table();

enum class VnMode {
    Lzfse,    // lzfse_rust VnCore: 8-byte lookahead, 8-byte zero-padded eos
    Decmpfs,  // lzvn-core: stop at eos opcode, ignore trailing bytes
};

// Decodes LZVN from src[0..src_len) into out[pos..end); match distances may
// reach back to `floor`. Returns bytes of input consumed (including the eos
// opcode, 8 bytes in Lzfse mode). `pos` is updated.
size_t lzvn_run(const uint8_t* src, size_t src_len, uint8_t* out, size_t floor, size_t& pos,
                size_t end, VnMode mode) {
    const size_t lookahead = mode == VnMode::Lzfse ? 8 : 0;
    size_t ip = 0;
    size_t distance = 0;
    auto truncated = [&]() -> void { fail("lzvn input truncated at offset " + std::to_string(ip)); };
    auto need = [&](size_t count) {
        if (src_len - ip < count + lookahead) truncated();
    };
    auto byte_at = [&](size_t offset) -> size_t {
        if (ip + offset >= src_len) truncated();
        return src[ip + offset];
    };
    auto literal = [&](size_t opcode_len, size_t length) {
        need(opcode_len + length);
        if (length > end - pos) fail("lzvn output buffer too small");
        std::memcpy(out + pos, src + ip + opcode_len, length);
        pos += length;
        ip += opcode_len + length;
    };
    auto match = [&](size_t length, size_t match_distance) {
        if (match_distance == 0 || match_distance > pos - floor)
            fail("lzvn invalid match distance " + std::to_string(match_distance));
        if (length > end - pos) fail("lzvn output buffer too small");
        copy_match(out + pos, match_distance, length);
        pos += length;
        distance = match_distance;
    };
    for (;;) {
        if (ip >= src_len) truncated();
        const uint8_t opcode = src[ip];
        switch (kOpTable[opcode]) {
            case Op::Eos:
                if (mode == VnMode::Lzfse) {
                    if (src_len - ip < 8) truncated();
                    for (int i = 1; i < 8; ++i)
                        if (src[ip + i] != 0) fail("lzvn bad end-of-stream payload");
                    return ip + 8;
                }
                return ip + 1;
            case Op::Nop:
                need(1);
                ip += 1;
                break;
            case Op::LrgL: {
                size_t length = byte_at(1) + 16;
                literal(2, length);
                break;
            }
            case Op::SmlL:
                literal(1, opcode & 0x0f);
                break;
            case Op::LrgM: {
                size_t length = byte_at(1) + 16;
                need(2);
                ip += 2;
                match(length, distance);
                break;
            }
            case Op::SmlM:
                need(1);
                ip += 1;
                match(opcode & 0x0f, distance);
                break;
            case Op::MedD: {
                size_t b1 = byte_at(1), b2 = byte_at(2);
                size_t lit = (opcode >> 3) & 0x03;
                size_t length = ((size_t(opcode & 0x07) << 2) | (b1 & 0x03)) + 3;
                size_t d = (b1 >> 2) | (b2 << 6);
                literal(3, lit);
                match(length, d);
                break;
            }
            case Op::PreD: {
                size_t lit = opcode >> 6;
                size_t length = ((opcode >> 3) & 0x07) + 3;
                literal(1, lit);
                match(length, distance);
                break;
            }
            case Op::LrgD: {
                size_t lit = opcode >> 6;
                size_t length = ((opcode >> 3) & 0x07) + 3;
                size_t d = byte_at(1) | (byte_at(2) << 8);
                literal(3, lit);
                match(length, d);
                break;
            }
            case Op::SmlD: {
                size_t lit = opcode >> 6;
                size_t length = ((opcode >> 3) & 0x07) + 3;
                size_t d = (size_t(opcode & 0x07) << 8) | byte_at(1);
                literal(2, lit);
                match(length, d);
                break;
            }
            case Op::Udef:
                fail("lzvn invalid opcode " + std::to_string(opcode) + " at offset " +
                     std::to_string(ip));
        }
    }
}

}  // namespace

void lzfse_decode(BytesView input, Bytes& out, size_t max_output) {
    const uint8_t* p = input.data();
    size_t remaining = input.size();
    const size_t stream_start = out.size();
    std::unique_ptr<FseTables> tables;
    std::vector<uint8_t> literals;
    auto produced = [&] { return out.size() - stream_start; };
    auto reserve = [&](uint64_t count) {
        if (count > max_output || produced() > max_output - count)
            fail("decoded output exceeds the expected size");
    };
    for (;;) {
        if (remaining < 4) fail("payload underflow");
        uint32_t magic = le32(p);
        size_t consumed = 0;
        switch (magic) {
            case kMagicEos:
                if (remaining != 4) fail("payload overflow");
                return;
            case kMagicRaw: {
                if (remaining < kRawHeaderSize) fail("payload underflow");
                uint32_t n_raw = le32(p + 4);
                if (remaining - kRawHeaderSize < n_raw) fail("payload underflow");
                reserve(n_raw);
                out.insert(out.end(), p + kRawHeaderSize, p + kRawHeaderSize + n_raw);
                consumed = kRawHeaderSize + n_raw;
                break;
            }
            case kMagicV1:
            case kMagicV2:
                if (!tables) tables = std::make_unique<FseTables>();
                consumed = decode_fse_block(p, remaining, magic == kMagicV2, out, stream_start,
                                            max_output, *tables, literals);
                break;
            case kMagicVn: {
                if (remaining < kVnHeaderSize) fail("payload underflow");
                uint32_t n_raw = le32(p + 4);
                uint32_t n_payload = le32(p + 8);
                if (remaining - kVnHeaderSize < n_payload) fail("payload underflow");
                reserve(n_raw);
                size_t block_start = out.size();
                out.resize(block_start + n_raw);
                size_t pos = block_start;
                size_t used = lzvn_run(p + kVnHeaderSize, n_payload, out.data(), stream_start, pos,
                                       block_start + n_raw, VnMode::Lzfse);
                if (used != n_payload) fail("payload overflow");
                if (pos != block_start + n_raw) fail("lzvn bad payload");
                consumed = kVnHeaderSize + n_payload;
                break;
            }
            default:
                fail("bad block magic");
        }
        p += consumed;
        remaining -= consumed;
    }
}

Bytes lzfse_decode(BytesView input, size_t max_output) {
    Bytes out;
    lzfse_decode(input, out, max_output);
    return out;
}

size_t lzvn_decode_into(BytesView src, MutableBytesView dst) {
    size_t pos = 0;
    lzvn_run(src.data(), src.size(), dst.data(), 0, pos, dst.size(), VnMode::Decmpfs);
    return pos;
}

}  // namespace ipa::assets::detail
