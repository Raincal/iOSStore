// Apple decmpfs transparent compression (port of the cmpfs 0.1 crate used by
// the vendored apfs reader) and random access to APFS type-14 (LZBITMAP)
// resource forks (port of ipatool-rs src/decmpfs.rs).
#pragma once

#include <cstdint>
#include <list>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "core/bytes.h"
#include "core/io.h"

namespace ipa::assets::detail {

inline constexpr const char* kDecmpfsXattr = "com.apple.decmpfs";
inline constexpr const char* kResourceForkXattr = "com.apple.ResourceFork";

enum class CompressionStorage { Xattr, ResourceFork, Dataless, Unknown };

// The 16-byte `com.apple.decmpfs` header.
struct CompressionHeader {
    uint32_t compression_type = 0;
    uint64_t uncompressed_size = 0;

    // Throws "not a decmpfs attribute: ..." / "decmpfs attribute truncated: ...".
    static CompressionHeader parse(BytesView xattr);
    CompressionStorage storage() const;
};

// cmpfs::decompress: decodes types 1/3/4/7/8/9/10/11/12 (13/14 unsupported here,
// like the crate). `resource_fork` is required for resource-fork types.
// Error messages are the cmpfs Display strings.
Bytes decmpfs_decompress(BytesView xattr, const Bytes* resource_fork);

// LzBitmapForkReader: random access to a type-14 resource fork whose 64 KiB
// blocks are LZBITMAP-compressed (or stored behind a 0xff marker). Decoded
// blocks are kept in a bounded cache (128 blocks, like the Rust reader).
class LzBitmapForkReader final : public RandomAccess {
public:
    static constexpr uint64_t kBlockSize = 65536;
    static constexpr size_t kMaxCachedBlocks = 128;

    LzBitmapForkReader(std::shared_ptr<RandomAccess> source, uint64_t output_size);

    uint64_t size() const override { return size_; }
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override;

private:
    const Bytes& block(size_t index);

    std::shared_ptr<RandomAccess> source_;
    uint64_t size_;
    std::vector<uint32_t> offsets_;
    std::unordered_map<size_t, Bytes> cache_;
    std::list<size_t> cache_order_;  // least recently used first
};

}  // namespace ipa::assets::detail
