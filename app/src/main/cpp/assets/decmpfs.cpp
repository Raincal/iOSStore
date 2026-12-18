// Ports of the cmpfs crate (decompress) and ipatool-rs src/decmpfs.rs.

#include "assets/decmpfs.h"

#include <algorithm>
#include "core/fmt.h"
#include <string>

#include "assets/lzbitmap.h"
#include "assets/lzfse.h"
#include "core/compress.h"
#include "core/error.h"

namespace ipa::assets::detail {
namespace {

constexpr uint32_t kMagic = 0x636d7066;  // "cmpf"
constexpr size_t kHeaderSize = 16;
constexpr size_t kBlockSize = 0x10000;

[[noreturn]] void corrupted(const std::string& what) { bail("corrupted data: " + what); }
[[noreturn]] void decompression(const std::string& what) {
    bail("decompression failed: " + what);
}
[[noreturn]] void truncated(size_t need, size_t have) {
    bail(ipa::fmt("decmpfs attribute truncated: need {} bytes, have {}", need, have));
}
[[noreturn]] void truncated_fork(size_t need, size_t have) {
    bail(ipa::fmt("resource fork truncated: need {} bytes, have {}", need, have));
}
[[noreturn]] void unsupported(uint32_t type) {
    bail(ipa::fmt("unsupported compression type: {}", type));
}

uint32_t le_u32(BytesView buf, size_t offset) {
    if (offset > SIZE_MAX - 4) corrupted(ipa::fmt("offset {} overflows", offset));
    if (offset + 4 > buf.size()) truncated(offset + 4, buf.size());
    return le32(buf.data() + offset);
}

uint64_t le_u64(BytesView buf, size_t offset) {
    if (offset + 8 > buf.size()) truncated(offset + 8, buf.size());
    return le64(buf.data() + offset);
}

uint32_t be_u32(BytesView buf, size_t offset) {
    if (offset + 4 > buf.size()) truncated(offset + 4, buf.size());
    return be32(buf.data() + offset);
}

size_t block_count(size_t size) { return (size + kBlockSize - 1) / kBlockSize; }
size_t block_len(size_t size, size_t k) { return std::min(size - k * kBlockSize, kBlockSize); }

BytesView slice_block(BytesView rsrc, size_t start, size_t length) {
    if (length > kBlockSize + 1)
        corrupted(ipa::fmt("block length {} exceeds {}", length, kBlockSize + 1));
    if (start > SIZE_MAX - length) corrupted("block extends past address space");
    size_t end = start + length;
    if (end > rsrc.size()) truncated_fork(end, rsrc.size());
    return rsrc.subspan(start, length);
}

Bytes decode_zlib(BytesView data, size_t expected) {
    if (data.empty()) truncated(1, 0);
    if ((data[0] & 0x0f) == 0x0f) return Bytes(data.begin() + 1, data.end());
    try {
        return compress::inflate(data, compress::Format::Zlib, expected);
    } catch (const Error& error) {
        decompression("zlib: " + error.full());
    }
}

Bytes decode_lzvn(BytesView data, size_t expected) {
    if (data.empty()) truncated(1, 0);
    if (data[0] == 0x06) return Bytes(data.begin() + 1, data.end());
    Bytes out(expected);
    try {
        size_t n = lzvn_decode_into(data, out);
        out.resize(n);
    } catch (const Error& error) {
        decompression("lzvn: " + error.full());
    }
    return out;
}

Bytes decode_lzfse(BytesView data, size_t expected) {
    try {
        Bytes out;
        out.reserve(expected);
        lzfse_decode(data, out, expected);
        return out;
    } catch (const Error& error) {
        decompression("lzfse: " + error.full());
    }
}

Bytes strip_marker(BytesView data, uint8_t marker) {
    if (data.empty()) truncated(1, 0);
    if (data[0] != marker)
        corrupted(ipa::fmt("expected stored-data marker {:#04x}, found {:#04x}", marker,
                              data[0]));
    return Bytes(data.begin() + 1, data.end());
}

Bytes decompress_inline(uint32_t type, BytesView payload, size_t size) {
    switch (type) {
        case 1: return Bytes(payload.begin(), payload.end());
        case 3: return decode_zlib(payload, size);
        case 7: return decode_lzvn(payload, size);
        case 9: return strip_marker(payload, 0xcc);
        case 11: return decode_lzfse(payload, size);
        default: unsupported(type);
    }
}

Bytes zlib_resource_fork(BytesView rsrc, size_t size) {
    size_t data_offset = be_u32(rsrc, 0);
    size_t table = data_offset + 4;
    size_t count = le_u32(rsrc, table);
    size_t expected_count = block_count(size);
    if (count != expected_count)
        corrupted(ipa::fmt("resource fork declares {} blocks, {} bytes needs {}", count, size,
                              expected_count));
    Bytes out;
    out.reserve(size);
    for (size_t k = 0; k < count; ++k) {
        size_t entry = table + 4 + k * 8;
        size_t offset = le_u32(rsrc, entry);
        size_t length = le_u32(rsrc, entry + 4);
        BytesView block = slice_block(rsrc, table + offset, length);
        size_t expected = block_len(size, k);
        Bytes decoded = decode_zlib(block, expected);
        if (decoded.size() != expected)
            corrupted(ipa::fmt("block {} decoded {} bytes, expected {}", k, decoded.size(),
                                  expected));
        append(out, decoded);
    }
    return out;
}

Bytes offset_table_resource_fork(uint32_t type, BytesView rsrc, size_t size) {
    size_t count = block_count(size);
    Bytes out;
    out.reserve(size);
    for (size_t k = 0; k < count; ++k) {
        size_t start = le_u32(rsrc, k * 4);
        size_t end = le_u32(rsrc, (k + 1) * 4);
        if (end < start)
            corrupted(ipa::fmt("block {} offsets run backwards: {} > {}", k, start, end));
        BytesView block = slice_block(rsrc, start, end - start);
        size_t expected = block_len(size, k);
        Bytes decoded;
        if (type == 8)
            decoded = decode_lzvn(block, expected);
        else if (type == 10)
            decoded = block.empty() ? Bytes() : Bytes(block.begin() + 1, block.end());
        else
            decoded = decode_lzfse(block, expected);
        if (decoded.size() != expected)
            corrupted(ipa::fmt("block {} decoded {} bytes, expected {}", k, decoded.size(),
                                  expected));
        append(out, decoded);
    }
    return out;
}

Bytes decompress_resource_fork(uint32_t type, BytesView rsrc, size_t size) {
    switch (type) {
        case 4: return zlib_resource_fork(rsrc, size);
        case 8:
        case 10:
        case 12: return offset_table_resource_fork(type, rsrc, size);
        default: unsupported(type);
    }
}

}  // namespace

CompressionHeader CompressionHeader::parse(BytesView xattr) {
    uint32_t magic = le_u32(xattr, 0);
    if (magic != kMagic)
        bail(ipa::fmt("not a decmpfs attribute: magic {:#010x} (expected 0x636d7066)", magic));
    return CompressionHeader{le_u32(xattr, 4), le_u64(xattr, 8)};
}

CompressionStorage CompressionHeader::storage() const {
    switch (compression_type) {
        case 1: case 3: case 7: case 9: case 11: case 13: return CompressionStorage::Xattr;
        case 4: case 8: case 10: case 12: case 14: return CompressionStorage::ResourceFork;
        case 0x80000001u: case 0x80000002u: return CompressionStorage::Dataless;
        default: return CompressionStorage::Unknown;
    }
}

Bytes decmpfs_decompress(BytesView xattr, const Bytes* resource_fork) {
    CompressionHeader header = CompressionHeader::parse(xattr);
    if (header.uncompressed_size > SIZE_MAX)
        corrupted(ipa::fmt("uncompressed size {} exceeds this platform's address space",
                              header.uncompressed_size));
    size_t size = size_t(header.uncompressed_size);
    Bytes data;
    switch (header.storage()) {
        case CompressionStorage::Xattr:
            if (xattr.size() < kHeaderSize) truncated(kHeaderSize, xattr.size());
            data = decompress_inline(header.compression_type, xattr.subspan(kHeaderSize), size);
            break;
        case CompressionStorage::ResourceFork:
            if (!resource_fork)
                bail(ipa::fmt("compression type {} stores its payload in the resource fork, "
                                 "which was not supplied",
                                 header.compression_type));
            data = decompress_resource_fork(header.compression_type, *resource_fork, size);
            break;
        case CompressionStorage::Dataless:
            bail(ipa::fmt("file is dataless (compression type {:#010x}); its contents are not "
                             "on this volume",
                             header.compression_type));
        case CompressionStorage::Unknown:
            unsupported(header.compression_type);
    }
    if (data.size() != size)
        corrupted(ipa::fmt("decompressed {} bytes, header declared {}", data.size(), size));
    return data;
}

// --- LzBitmapForkReader (ipatool-rs decmpfs.rs) ------------------------------

LzBitmapForkReader::LzBitmapForkReader(std::shared_ptr<RandomAccess> source, uint64_t output_size)
    : source_(std::move(source)), size_(output_size) {
    const uint64_t source_size = source_->size();
    if (source_size < 8 || output_size == 0) bail("invalid LZBITMAP resource fork size");
    uint8_t first[4];
    source_->read_exact_at(0, first, 4);
    const uint64_t table_size = le32(first);
    const uint64_t block_count = (output_size + kBlockSize - 1) / kBlockSize;
    if (block_count + 1 > UINT64_MAX / 4) bail("LZBITMAP index size overflow");
    const uint64_t expected_table_size = (block_count + 1) * 4;
    if (table_size != expected_table_size || table_size > source_size)
        bail(ipa::fmt("LZBITMAP index has size {}, expected {}", table_size,
                         expected_table_size));
    Bytes table = source_->read_bytes_at(0, size_t(table_size));
    offsets_.resize(size_t(table_size / 4));
    for (size_t i = 0; i < offsets_.size(); ++i) offsets_[i] = le32(&table[i * 4]);
    for (size_t index = 0; index + 1 < offsets_.size(); ++index) {
        uint64_t start = offsets_[index];
        uint64_t end = offsets_[index + 1];
        if (start < table_size || end <= start || end > source_size ||
            end - start > kBlockSize + 1)
            bail(ipa::fmt("LZBITMAP block {} has invalid range {}..{}", index, start, end));
    }
    if (uint64_t(offsets_.back()) != source_size)
        bail("LZBITMAP index does not cover the resource fork");
}

const Bytes& LzBitmapForkReader::block(size_t index) {
    if (auto found = cache_.find(index); found != cache_.end()) {
        cache_order_.remove(index);
        cache_order_.push_back(index);
        return found->second;
    }
    const uint64_t start = offsets_[index];
    const uint64_t end = offsets_[index + 1];
    Bytes compressed = source_->read_bytes_at(start, size_t(end - start));
    const size_t expected = size_t(std::min<uint64_t>(size_ - index * kBlockSize, kBlockSize));
    Bytes plain;
    if (!compressed.empty() && compressed[0] == 0xff) {
        plain.assign(compressed.begin() + 1, compressed.end());
    } else {
        plain = with_context_lazy([&] { return ipa::fmt("decode LZBITMAP block {}", index); },
                                  [&] { return lzbitmap_decompress(compressed, expected); });
    }
    if (plain.size() != expected)
        bail(ipa::fmt("LZBITMAP block {} has size {}, expected {}", index, plain.size(),
                         expected));
    if (cache_order_.size() == kMaxCachedBlocks) {
        cache_.erase(cache_order_.front());
        cache_order_.pop_front();
    }
    cache_order_.push_back(index);
    return cache_.emplace(index, std::move(plain)).first->second;
}

size_t LzBitmapForkReader::read_at(uint64_t offset, uint8_t* buffer, size_t size) {
    if (offset >= size_) return 0;
    const size_t wanted = size_t(std::min<uint64_t>(size, size_ - offset));
    size_t written = 0;
    while (written < wanted) {
        const uint64_t position = offset + written;
        const size_t index = size_t(position / kBlockSize);
        const size_t inside = size_t(position % kBlockSize);
        const Bytes& plain = block(index);
        const size_t count = std::min(wanted - written, plain.size() - inside);
        std::memcpy(buffer + written, plain.data() + inside, count);
        written += count;
    }
    return written;
}

}  // namespace ipa::assets::detail
