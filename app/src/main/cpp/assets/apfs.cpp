// Port of the vendored apfs 0.4.1 crate subset (see apfs.h): fletcher.rs,
// object.rs, superblock.rs, omap.rs, btree.rs, catalog.rs, extents.rs, lib.rs.

#include "assets/apfs.h"

#include <algorithm>
#include "core/fmt.h"
#include <functional>

#include "core/error.h"
#include "core/operation.h"

namespace ipa::assets::detail {
namespace {

// --- error helpers (ApfsError Display) --------------------------------------
[[noreturn]] void invalid_magic(uint32_t magic) {
    bail(ipa::fmt("invalid magic: 0x{:08X}", magic));
}
[[noreturn]] void invalid_checksum() { bail("invalid checksum"); }
[[noreturn]] void invalid_btree(const std::string& what) { bail("invalid B-tree: " + what); }
[[noreturn]] void file_not_found(const std::string& what) { bail("file not found: " + what); }
[[noreturn]] void not_a_directory(const std::string& what) { bail("not a directory: " + what); }
[[noreturn]] void corrupted(const std::string& what) { bail("corrupted data: " + what); }
[[noreturn]] void unsupported(const std::string& what) { bail("unsupported: " + what); }

template <typename F>
decltype(auto) compression_errors(F&& f) {
    // ApfsError::Compression wraps cmpfs errors as "decmpfs: {0}".
    try {
        return f();
    } catch (Error& error) {
        if (op::is_cancellation(error)) throw;
        error.context("decmpfs");
        throw;
    }
}

// --- object.rs ---------------------------------------------------------------
constexpr uint32_t kObjectTypeNxSuperblock = 0x01;
constexpr uint32_t kObjectTypeBtree = 0x02;
constexpr uint32_t kObjectTypeBtreeNode = 0x03;
constexpr uint32_t kObjectTypeFstree = 0x0e;
constexpr uint32_t kObjectNoHeader = 0x20000000;
constexpr uint32_t kObjectTypeMask = 0x0000ffff;
constexpr uint16_t kBtnodeRoot = 0x0001;
constexpr uint16_t kBtnodeLeaf = 0x0002;
constexpr uint16_t kBtnodeFixedKvSize = 0x0004;
constexpr uint16_t kBtnodeNoHeader = 0x0010;
constexpr size_t kObjectHeaderSize = 32;

struct ObjectHeader {
    uint64_t checksum = 0;
    uint64_t oid = 0;
    uint64_t xid = 0;
    uint32_t type_and_flags = 0;
    uint32_t subtype = 0;
    uint32_t object_type() const { return type_and_flags & kObjectTypeMask; }

    static ObjectHeader parse(BytesView data) {
        if (data.size() < kObjectHeaderSize)
            corrupted(ipa::fmt("object header too short: {} bytes", data.size()));
        return ObjectHeader{le64(&data[0]), le64(&data[8]), le64(&data[16]), le32(&data[24]),
                            le32(&data[28])};
    }
};

Bytes read_block(RandomAccess& reader, uint64_t block_number, uint32_t block_size) {
    if (block_size != 0 && block_number > UINT64_MAX / block_size)
        corrupted(ipa::fmt("block {} overflows the device address space", block_number));
    return reader.read_bytes_at(block_number * block_size, block_size);
}

// Reads a block, restores omitted sealed B-tree node headers, verifies Fletcher-64.
std::pair<ObjectHeader, Bytes> read_object(RandomAccess& reader, uint64_t block_number,
                                           uint32_t block_size) {
    Bytes block = read_block(reader, block_number, block_size);
    if (block.size() < kObjectHeaderSize) invalid_checksum();
    if (block_size == 4096 &&
        std::all_of(block.begin(), block.begin() + kObjectHeaderSize,
                    [](uint8_t byte) { return byte == 0; }) &&
        (le16(&block[32]) & kBtnodeNoHeader) != 0) {
        uint16_t flags = le16(&block[32]);
        uint32_t object_type = (flags & kBtnodeRoot) ? kObjectTypeBtree : kObjectTypeBtreeNode;
        store_le64(&block[8], block_number);
        store_le32(&block[24], kObjectNoHeader | object_type);
        store_le32(&block[28], kObjectTypeFstree);
        store_le64(&block[0], apfs_fletcher64(BytesView(block).subspan(8)));
    }
    if (!apfs_verify_object(block)) invalid_checksum();
    ObjectHeader header = ObjectHeader::parse(block);
    return {header, std::move(block)};
}

// --- superblock.rs -------------------------------------------------------------
constexpr uint32_t kNxMagic = 0x4253584e;    // "NXSB"
constexpr uint32_t kApsbMagic = 0x42535041;  // "APSB"
constexpr size_t kNxMaxFileSystems = 100;

uint32_t field32(BytesView block, size_t offset) { return read_le32(block, offset); }
uint64_t field64(BytesView block, size_t offset) { return read_le64(block, offset); }

struct NxSuperblock {
    ObjectHeader header;
    uint32_t magic = 0;
    uint32_t block_size = 0;
    uint32_t xp_desc_blocks = 0;
    uint64_t xp_desc_base = 0;
    uint64_t omap_oid = 0;
    std::vector<uint64_t> fs_oids;

    static NxSuperblock parse(BytesView block) {
        NxSuperblock sb;
        sb.header = ObjectHeader::parse(block);
        sb.magic = field32(block, 32);
        if (sb.magic != kNxMagic) invalid_magic(sb.magic);
        sb.block_size = field32(block, 36);
        sb.xp_desc_blocks = field32(block, 104);
        sb.xp_desc_base = field64(block, 112);
        sb.omap_oid = field64(block, 160);
        uint32_t max_file_systems = field32(block, 180);
        size_t count = std::min<size_t>(max_file_systems, kNxMaxFileSystems);
        for (size_t i = 0; i < count; ++i) sb.fs_oids.push_back(field64(block, 184 + 8 * i));
        return sb;
    }
};

struct ApfsSuperblock {
    uint64_t omap_oid = 0;
    uint64_t root_tree_oid = 0;
    uint64_t num_files = 0;
    uint64_t num_directories = 0;
    uint64_t num_symlinks = 0;
    std::string volume_name;
    uint64_t fext_tree_oid = 0;

    static ApfsSuperblock parse(BytesView block) {
        ObjectHeader::parse(block);
        uint32_t magic = field32(block, 32);
        if (magic != kApsbMagic) invalid_magic(magic);
        ApfsSuperblock sb;
        sb.omap_oid = field64(block, 128);
        sb.root_tree_oid = field64(block, 136);
        sb.num_files = field64(block, 184);
        sb.num_directories = field64(block, 192);
        sb.num_symlinks = field64(block, 200);
        BytesView name = slice(block, 704, 256);
        size_t nul = std::find(name.begin(), name.end(), 0) - name.begin();
        sb.volume_name = to_string(name.subspan(0, nul));
        sb.fext_tree_oid = field64(block, 704 + 256 + 72);
        return sb;
    }
};

NxSuperblock read_nxsb(RandomAccess& reader) {
    Bytes block = reader.read_bytes_at(0, 4096);
    if (!apfs_verify_object(block)) invalid_checksum();
    NxSuperblock nxsb = NxSuperblock::parse(block);
    if (nxsb.block_size != 4096) {
        Bytes resized = reader.read_bytes_at(0, nxsb.block_size);
        if (!apfs_verify_object(resized)) invalid_checksum();
        return NxSuperblock::parse(resized);
    }
    return nxsb;
}

// Scans the checkpoint descriptor area for the newest valid NX superblock.
NxSuperblock find_latest_nxsb(RandomAccess& reader, const NxSuperblock& nxsb) {
    if (nxsb.block_size == 0) corrupted("NX superblock has zero block size");
    if (reader.size() < nxsb.block_size) return nxsb;
    const uint64_t max_blocks = std::min<uint64_t>(nxsb.xp_desc_blocks, 65536);
    const uint64_t max_block_index = (reader.size() - nxsb.block_size) / nxsb.block_size;
    std::optional<NxSuperblock> best;
    uint64_t best_xid = 0;
    for (uint64_t i = 0; i < max_blocks; ++i) {
        op::check();
        if (i > UINT64_MAX - nxsb.xp_desc_base) break;
        uint64_t block_number = nxsb.xp_desc_base + i;
        // Deviation: the Rust reader skips blocks whose read fails for any
        // reason; only blocks beyond the image are skipped here so that network
        // failures and cancellation surface instead of silently picking an
        // older checkpoint.
        if (block_number > max_block_index) continue;
        Bytes block = read_block(reader, block_number, nxsb.block_size);
        if (!apfs_verify_object(block)) continue;
        if (block.size() < kObjectHeaderSize) continue;
        ObjectHeader header = ObjectHeader::parse(block);
        if (header.object_type() != kObjectTypeNxSuperblock) continue;
        std::optional<NxSuperblock> candidate;
        try {
            candidate = NxSuperblock::parse(block);
        } catch (const Error& error) {
            if (op::is_cancellation(error)) throw;
            continue;
        }
        if (candidate->magic != kNxMagic) continue;
        if (candidate->header.xid > best_xid) {
            best_xid = candidate->header.xid;
            best = std::move(candidate);
        }
    }
    if (best && best->header.xid > nxsb.header.xid) return *best;
    return nxsb;
}

// --- btree.rs ------------------------------------------------------------------
using Compare = std::function<int(BytesView key)>;  // <0 Less, 0 Equal, >0 Greater

struct BTreeNode {
    ObjectHeader header;
    uint16_t flags = 0;
    uint32_t nkeys = 0;
    struct Toc {
        uint16_t key_off, key_len, val_off, val_len;
    };
    std::vector<Toc> toc;
    Bytes block;
    size_t key_area_off = 0;
    size_t val_area_end = 0;
    bool has_info = false;
    uint32_t info_key_size = 0;
    uint32_t info_val_size = 0;

    bool is_leaf() const { return flags & kBtnodeLeaf; }
    bool is_root() const { return flags & kBtnodeRoot; }
    bool is_fixed_kv() const { return flags & kBtnodeFixedKvSize; }

    static BTreeNode parse(Bytes block) {
        BTreeNode node;
        node.header = ObjectHeader::parse(block);
        if (block.size() < kObjectHeaderSize + 24) invalid_btree("btree node header too short");
        const uint8_t* h = &block[kObjectHeaderSize];
        node.flags = le16(h);
        node.nkeys = le32(h + 4);
        uint16_t table_space_off = le16(h + 8);
        uint16_t table_space_len = le16(h + 10);
        size_t toc_start = kObjectHeaderSize + 24 + table_space_off;
        node.key_area_off = toc_start + table_space_len;
        if (node.is_root()) {
            if (block.size() < 40) invalid_btree("btree info too short");
            size_t info = block.size() - 40;
            node.has_info = true;
            node.info_key_size = le32(&block[info + 8]);
            node.info_val_size = le32(&block[info + 12]);
            node.val_area_end = block.size() - 40;
        } else {
            node.val_area_end = block.size();
        }
        const size_t entry_size = node.is_fixed_kv() ? 4 : 8;
        if (toc_start > block.size() || uint64_t(node.nkeys) * entry_size > block.size() - toc_start)
            invalid_btree("table of contents out of bounds");
        node.toc.reserve(node.nkeys);
        for (uint32_t i = 0; i < node.nkeys; ++i) {
            const uint8_t* e = &block[toc_start + i * entry_size];
            if (node.is_fixed_kv())
                node.toc.push_back({le16(e), 0, le16(e + 2), 0});
            else
                node.toc.push_back({le16(e), le16(e + 2), le16(e + 4), le16(e + 6)});
        }
        node.block = std::move(block);
        return node;
    }

    BytesView key(size_t index, uint32_t fixed_key_size) const {
        const Toc& entry = toc[index];
        size_t start = key_area_off + entry.key_off;
        size_t len = is_fixed_kv() ? fixed_key_size : entry.key_len;
        if (start + len > block.size())
            invalid_btree(ipa::fmt("key out of bounds: start={}, len={}, block_size={}", start,
                                      len, block.size()));
        return BytesView(block).subspan(start, len);
    }

    BytesView value(size_t index, uint32_t fixed_val_size) const {
        const Toc& entry = toc[index];
        size_t len = !is_leaf() ? 8 : is_fixed_kv() ? fixed_val_size : entry.val_len;
        if (entry.val_off > val_area_end)
            invalid_btree(ipa::fmt("value out of bounds: val_off={}, val_area_end={}, "
                                      "block_size={}",
                                      entry.val_off, val_area_end, block.size()));
        size_t start = val_area_end - entry.val_off;
        if (start + len > block.size() || start < key_area_off)
            invalid_btree(ipa::fmt("value out of bounds: start={}, len={}, val_area_end={}, "
                                      "block_size={}",
                                      start, len, val_area_end, block.size()));
        return BytesView(block).subspan(start, len);
    }

    uint64_t child_oid(size_t index) const { return le64(value(index, 8).data()); }
};

struct BTreeParams {
    RandomAccess& reader;
    uint32_t block_size;
    uint32_t fixed_key_size;
    uint32_t fixed_val_size;
    std::optional<uint64_t> omap_root;
    std::optional<uint64_t> sealed_tree_base;
};

uint64_t omap_lookup(RandomAccess& reader, uint64_t omap_tree_root, uint32_t block_size,
                     uint64_t target_oid);

uint64_t resolve_child_oid(const BTreeParams& params, uint64_t child_oid) {
    if (params.omap_root)
        return omap_lookup(params.reader, *params.omap_root, params.block_size, child_oid);
    return child_oid;
}

uint64_t catalog_child_oid(const BTreeNode& node, size_t index, const BTreeParams& params) {
    uint64_t child = node.child_oid(index);
    if (node.header.type_and_flags & kObjectNoHeader) {
        if (!params.sealed_tree_base) invalid_btree("sealed tree has no root OID");
        if (*params.sealed_tree_base > UINT64_MAX - child) invalid_btree("sealed child OID overflow");
        return *params.sealed_tree_base + child;
    }
    return child;
}

BTreeNode read_child(const BTreeNode& node, size_t index, const BTreeParams& params) {
    uint64_t child_oid = catalog_child_oid(node, index, params);
    uint64_t child_block = resolve_child_oid(params, child_oid);
    auto [header, data] = read_object(params.reader, child_block, params.block_size);
    return BTreeNode::parse(std::move(data));
}

std::pair<BTreeNode, BTreeParams> open_tree(RandomAccess& reader, uint64_t root_block,
                                            uint32_t block_size, uint32_t fixed_key_size,
                                            uint32_t fixed_val_size,
                                            std::optional<uint64_t> omap_root,
                                            std::optional<uint64_t> sealed_tree_base) {
    auto [header, data] = read_object(reader, root_block, block_size);
    BTreeNode node = BTreeNode::parse(std::move(data));
    uint32_t fks = fixed_key_size, fvs = fixed_val_size;
    if (node.has_info) {
        if (node.info_key_size > 0) fks = node.info_key_size;
        if (node.info_val_size > 0) fvs = node.info_val_size;
    }
    return {std::move(node), BTreeParams{reader, block_size, fks, fvs, omap_root, sealed_tree_base}};
}

std::optional<Bytes> btree_lookup_node(const BTreeNode& node, const BTreeParams& params,
                                       const Compare& compare) {
    op::check();
    if (node.is_leaf()) {
        for (size_t i = 0; i < node.nkeys; ++i) {
            int order = compare(node.key(i, params.fixed_key_size));
            if (order == 0) {
                BytesView value = node.value(i, params.fixed_val_size);
                return Bytes(value.begin(), value.end());
            }
            if (order > 0) return std::nullopt;
        }
        return std::nullopt;
    }
    std::optional<size_t> child_index;
    for (size_t i = 0; i < node.nkeys; ++i) {
        if (compare(node.key(i, params.fixed_key_size)) <= 0)
            child_index = i;
        else
            break;
    }
    if (!child_index) return std::nullopt;
    BTreeNode child = read_child(node, *child_index, params);
    return btree_lookup_node(child, params, compare);
}

std::optional<Bytes> btree_lookup(RandomAccess& reader, uint64_t root_block, uint32_t block_size,
                                  uint32_t fixed_key_size, uint32_t fixed_val_size,
                                  const Compare& compare, std::optional<uint64_t> omap_root,
                                  std::optional<uint64_t> sealed_tree_base) {
    auto [node, params] = open_tree(reader, root_block, block_size, fixed_key_size,
                                    fixed_val_size, omap_root, sealed_tree_base);
    return btree_lookup_node(node, params, compare);
}

using KeyValues = std::vector<std::pair<Bytes, Bytes>>;

bool btree_scan_node(const BTreeNode& node, const BTreeParams& params, const Compare& compare,
                     KeyValues& results) {
    op::check();
    if (node.is_leaf()) {
        for (size_t i = 0; i < node.nkeys; ++i) {
            BytesView key = node.key(i, params.fixed_key_size);
            int order = compare(key);
            if (order == 0) {
                BytesView value = node.value(i, params.fixed_val_size);
                results.emplace_back(Bytes(key.begin(), key.end()),
                                     Bytes(value.begin(), value.end()));
            } else if (order > 0) {
                return false;
            }
        }
        return true;
    }
    size_t first_child = 0;
    bool saw_lower_bound = false;
    for (size_t i = 0; i < node.nkeys; ++i) {
        int order = compare(node.key(i, params.fixed_key_size));
        if (order < 0) {
            first_child = i;
            saw_lower_bound = true;
        } else if (order == 0) {
            break;
        } else {
            if (!saw_lower_bound) return false;
            break;
        }
    }
    for (size_t i = first_child; i < node.nkeys; ++i) {
        if (i > first_child && compare(node.key(i, params.fixed_key_size)) > 0) return false;
        BTreeNode child = read_child(node, i, params);
        if (!btree_scan_node(child, params, compare, results)) return false;
    }
    return true;
}

KeyValues btree_scan(RandomAccess& reader, uint64_t root_block, uint32_t block_size,
                     uint32_t fixed_key_size, uint32_t fixed_val_size, const Compare& compare,
                     std::optional<uint64_t> omap_root, std::optional<uint64_t> sealed_tree_base) {
    auto [node, params] = open_tree(reader, root_block, block_size, fixed_key_size,
                                    fixed_val_size, omap_root, sealed_tree_base);
    KeyValues results;
    btree_scan_node(node, params, compare, results);
    return results;
}

// --- omap.rs -------------------------------------------------------------------
uint64_t read_omap_tree_root(RandomAccess& reader, uint64_t omap_block, uint32_t block_size) {
    auto [header, data] = read_object(reader, omap_block, block_size);
    return read_le64(data, kObjectHeaderSize + 16);
}

uint64_t parse_omap_val(BytesView value) {
    if (value.size() < 16) invalid_btree("omap value too short");
    return le64(&value[8]);
}

uint64_t omap_lookup(RandomAccess& reader, uint64_t omap_tree_root, uint32_t block_size,
                     uint64_t target_oid) {
    Compare compare = [target_oid](BytesView key) -> int {
        if (key.size() < 16) corrupted(ipa::fmt("omap key too short: {} bytes", key.size()));
        uint64_t key_oid = le64(key.data());
        return key_oid < target_oid ? -1 : key_oid > target_oid ? 1 : 0;
    };
    if (auto value = btree_lookup(reader, omap_tree_root, block_size, 16, 16, compare,
                                  std::nullopt, std::nullopt))
        return parse_omap_val(*value);
    KeyValues entries =
        btree_scan(reader, omap_tree_root, block_size, 16, 16, compare, std::nullopt, std::nullopt);
    if (entries.empty()) corrupted(ipa::fmt("OMAP lookup failed: OID {} not found", target_oid));
    uint64_t best_xid = 0, best_paddr = 0;
    for (const auto& [key, value] : entries) {
        if (key.size() >= 16) {
            uint64_t xid = le64(&key[8]);
            if (xid >= best_xid) {
                best_xid = xid;
                best_paddr = parse_omap_val(value);
            }
        }
    }
    if (best_paddr == 0)
        corrupted(ipa::fmt("OMAP lookup: OID {} resolved to paddr 0", target_oid));
    return best_paddr;
}

// --- catalog.rs ----------------------------------------------------------------
constexpr uint8_t kJTypeInode = 3;
constexpr uint8_t kJTypeXattr = 4;
constexpr uint8_t kJTypeFileExtent = 8;
constexpr uint8_t kJTypeDirRec = 9;
constexpr uint64_t kRootDirRecord = 2;
constexpr uint16_t kInodeDirType = 0040000;
constexpr uint16_t kInodeSymlinkType = 0120000;
constexpr const char* kSymlinkXattrName = "com.apple.fs.symlink";
constexpr size_t kXattrKeyNameOffset = 10;
constexpr uint16_t kXattrDataStream = 0x0001;
constexpr size_t kXattrDstreamSize = 8 + 40;
constexpr uint8_t kInoExtTypeDstream = 8;
constexpr uint16_t kDtDir = 4;
constexpr uint16_t kDtLnk = 10;

std::pair<uint64_t, uint8_t> decode_catalog_key(BytesView key) {
    if (key.size() < 8) invalid_btree("catalog key too short");
    uint64_t value = le64(key.data());
    return {value & 0x0fffffffffffffffULL, uint8_t((value >> 60) & 0xf)};
}

int compare_key_to(BytesView key, uint64_t oid, uint8_t j_type) {
    auto [key_oid, key_type] = decode_catalog_key(key);
    if (key_oid != oid) return key_oid < oid ? -1 : 1;
    if (key_type != j_type) return key_type < j_type ? -1 : 1;
    return 0;
}

Compare catalog_key(uint64_t oid, uint8_t j_type) {
    return [oid, j_type](BytesView key) { return compare_key_to(key, oid, j_type); };
}

int compare_bytes(BytesView a, BytesView b) {
    size_t n = std::min(a.size(), b.size());
    if (n != 0) {
        int c = std::memcmp(a.data(), b.data(), n);
        if (c != 0) return c < 0 ? -1 : 1;
    }
    if (a.size() == b.size()) return 0;
    return a.size() < b.size() ? -1 : 1;
}

std::string decode_drec_name(BytesView key) {
    if (key.size() < 12) invalid_btree("drec key too short for name");
    size_t name_len = le32(&key[8]) & 0x3ff;
    size_t name_end = 12 + name_len;
    if (name_end > key.size())
        invalid_btree(ipa::fmt("drec name extends beyond key: name_end={}, key_len={}",
                                  name_end, key.size()));
    BytesView name = key.subspan(12, name_len);
    size_t nul = std::find(name.begin(), name.end(), 0) - name.begin();
    return std::string(reinterpret_cast<const char*>(name.data()), nul);
}

struct DrecVal {
    uint64_t file_id = 0;
    uint16_t flags = 0;
    uint16_t file_type() const { return flags & 0x000f; }
    static DrecVal parse(BytesView data) {
        if (data.size() < 18) corrupted(ipa::fmt("drec value too short: {} bytes", data.size()));
        return DrecVal{le64(&data[0]), le16(&data[16])};
    }
};

struct FileExtentVal {
    static ApfsFileExtent parse(uint64_t logical_addr, BytesView data) {
        if (data.size() < 24)
            corrupted(ipa::fmt("file extent value too short: {} bytes", data.size()));
        return ApfsFileExtent{logical_addr, le64(&data[0]), le64(&data[8]), le64(&data[16])};
    }
};

std::optional<uint64_t> parse_dstream_size(BytesView xfields) {
    if (xfields.size() < 4) return std::nullopt;
    size_t count = le16(&xfields[0]);
    if (count == 0) return std::nullopt;
    size_t entries_end = 4 + count * 4;
    if (entries_end > xfields.size()) return std::nullopt;
    size_t data_offset = entries_end;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* entry = &xfields[4 + i * 4];
        uint8_t type = entry[0];
        size_t size = le16(entry + 2);
        if (type == kInoExtTypeDstream && size >= 8) {
            if (data_offset + 8 > xfields.size()) return std::nullopt;
            return le64(&xfields[data_offset]);
        }
        data_offset += (size + 7) & ~size_t(7);
    }
    return std::nullopt;
}

struct XattrValue {
    bool data_stream = false;
    Bytes embedded;
    uint64_t obj_id = 0;
    uint64_t size = 0;
};

XattrValue parse_xattr_value(BytesView value) {
    if (value.size() < 4) corrupted(ipa::fmt("xattr value too short: {} bytes", value.size()));
    uint16_t flags = le16(&value[0]);
    size_t data_len = le16(&value[2]);
    XattrValue result;
    if (flags & kXattrDataStream) {
        if (value.size() < 4 + kXattrDstreamSize)
            corrupted(ipa::fmt("xattr data-stream reference truncated: {} bytes after the header",
                                  value.size() - 4));
        result.data_stream = true;
        result.obj_id = le64(&value[4]);
        result.size = le64(&value[12]);
        return result;
    }
    if (data_len > value.size() - 4)
        corrupted(ipa::fmt("xattr embedded payload truncated: declared {} bytes, {} available", data_len,
                           value.size() - 4));
    result.embedded.assign(value.begin() + 4, value.begin() + 4 + data_len);
    return result;
}

}  // namespace

// --- fletcher.rs -----------------------------------------------------------------
uint64_t apfs_fletcher64(BytesView data) {
    constexpr uint64_t kMod = 0xffffffffULL;
    uint64_t sum1 = 0, sum2 = 0;
    size_t words = data.size() / 4;
    const uint8_t* p = data.data();
    // Deferred reduction: residues are identical to reducing after every word.
    while (words > 0) {
        size_t batch = std::min<size_t>(words, 1024);
        for (size_t i = 0; i < batch; ++i, p += 4) {
            sum1 += le32(p);
            sum2 += sum1;
        }
        sum1 %= kMod;
        sum2 %= kMod;
        words -= batch;
    }
    uint64_t check1 = kMod - ((sum1 + sum2) % kMod);
    uint64_t check2 = kMod - ((sum1 + check1) % kMod);
    return (check2 << 32) | check1;
}

bool apfs_verify_object(BytesView block) {
    if (block.size() < 8) return false;
    return le64(block.data()) == apfs_fletcher64(block.subspan(8));
}

// --- lib.rs ------------------------------------------------------------------------
struct ApfsVolume::Inode {
    uint64_t private_id = 0;
    int64_t create_time = 0;
    int64_t modify_time = 0;
    int32_t nchildren_or_nlink = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint16_t mode = 0;
    uint64_t uncompressed_size = 0;
    std::optional<uint64_t> dstream_size;

    uint16_t kind() const { return mode & 0170000; }
    uint64_t size() const { return dstream_size.value_or(uncompressed_size); }

    static Inode parse(BytesView data) {
        if (data.size() < 92) corrupted(ipa::fmt("inode value too short: {} bytes", data.size()));
        Inode inode;
        inode.private_id = le64(&data[8]);
        inode.create_time = int64_t(le64(&data[16]));
        inode.modify_time = int64_t(le64(&data[24]));
        inode.nchildren_or_nlink = int32_t(le32(&data[56]));
        inode.uid = le32(&data[72]);
        inode.gid = le32(&data[76]);
        inode.mode = le16(&data[80]);
        inode.uncompressed_size = le64(&data[84]);
        inode.dstream_size = parse_dstream_size(data.subspan(92));
        return inode;
    }
};

namespace {

// extents::read_file_data: places each extent at its logical address, zero-
// fills interior holes, and leaves a trailing gap unwritten (short output).
Bytes read_file_data(RandomAccess& reader, uint32_t block_size,
                     const std::vector<ApfsFileExtent>& extents, uint64_t logical_size) {
    Bytes out;
    if (logical_size == 0) return out;
    if (logical_size > SIZE_MAX) corrupted("file is larger than the address space");
    out.reserve(size_t(logical_size));
    std::vector<const ApfsFileExtent*> ordered;
    for (const auto& extent : extents) ordered.push_back(&extent);
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b) {
        return a->logical_addr < b->logical_addr;
    });
    uint64_t written = 0;
    for (const ApfsFileExtent* record : ordered) {
        if (written >= logical_size) break;
        uint64_t extent_length = record->length();
        if (extent_length == 0) continue;
        if (record->logical_addr > written) {
            uint64_t gap = std::min(record->logical_addr - written, logical_size - written);
            out.resize(out.size() + size_t(gap), 0);
            written += gap;
            if (written >= logical_size) break;
        }
        uint64_t skip = written > record->logical_addr ? written - record->logical_addr : 0;
        if (skip >= extent_length) continue;
        if (block_size != 0 && record->phys_block_num > UINT64_MAX / block_size)
            corrupted(ipa::fmt(
                "extent physical block {} overflows the device address space",
                record->phys_block_num));
        uint64_t phys_start = record->phys_block_num * block_size;
        uint64_t extent_offset = skip;
        while (extent_offset < extent_length && written < logical_size) {
            op::check();
            // Larger reads than the crate's per-block loop (identical bytes): one
            // call lets the AEA reader fetch the spanned segments in one request.
            uint64_t to_read = std::min({logical_size - written, extent_length - extent_offset,
                                         uint64_t(8) << 20});
            size_t at = out.size();
            out.resize(at + size_t(to_read));
            reader.read_exact_at(phys_start + extent_offset, out.data() + at, size_t(to_read));
            written += to_read;
            extent_offset += to_read;
        }
    }
    return out;
}

}  // namespace

ApfsVolume ApfsVolume::open(std::shared_ptr<RandomAccess> reader) {
    RandomAccess& r = *reader;
    NxSuperblock nxsb = read_nxsb(r);
    nxsb = find_latest_nxsb(r, nxsb);
    const uint32_t block_size = nxsb.block_size;
    uint64_t container_omap_root = read_omap_tree_root(r, nxsb.omap_oid, block_size);
    auto vol_oid = std::find_if(nxsb.fs_oids.begin(), nxsb.fs_oids.end(),
                                [](uint64_t oid) { return oid != 0; });
    if (vol_oid == nxsb.fs_oids.end()) bail("no volume found in container");
    uint64_t vol_block = omap_lookup(r, container_omap_root, block_size, *vol_oid);
    auto [vol_header, vol_data] = read_object(r, vol_block, block_size);
    ApfsSuperblock vol_sb = ApfsSuperblock::parse(vol_data);
    uint64_t vol_omap_root_block = read_omap_tree_root(r, vol_sb.omap_oid, block_size);
    uint64_t catalog_root_block = omap_lookup(r, vol_omap_root_block, block_size,
                                              vol_sb.root_tree_oid);
    ApfsVolume volume;
    volume.reader_ = std::move(reader);
    volume.block_size_ = block_size;
    volume.vol_omap_root_block_ = vol_omap_root_block;
    volume.catalog_root_block_ = catalog_root_block;
    volume.sealed_tree_base_ = vol_sb.root_tree_oid;
    volume.fext_tree_oid_ = vol_sb.fext_tree_oid;
    volume.info_ = ApfsVolumeInfo{vol_sb.volume_name, block_size, vol_sb.num_files,
                                  vol_sb.num_directories, vol_sb.num_symlinks};
    return volume;
}

std::pair<uint64_t, ApfsVolume::Inode> ApfsVolume::resolve_path(const std::string& raw_path) {
    RandomAccess& r = *reader_;
    auto lookup_inode = [&](uint64_t oid) {
        auto value = btree_lookup(r, catalog_root_block_, block_size_, 0, 0,
                                  catalog_key(oid, kJTypeInode), vol_omap_root_block_,
                                  sealed_tree_base_);
        if (!value) file_not_found(ipa::fmt("inode OID {}", oid));
        return Inode::parse(*value);
    };
    std::string_view path = raw_path;
    while (!path.empty() && path.front() == '/') path.remove_prefix(1);
    while (!path.empty() && path.back() == '/') path.remove_suffix(1);
    if (path.empty()) return {kRootDirRecord, lookup_inode(kRootDirRecord)};

    std::vector<std::string> components;
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        if (slash == std::string_view::npos) slash = path.size();
        if (slash > start) components.emplace_back(path.substr(start, slash - start));
        start = slash + 1;
    }
    uint64_t current_parent = kRootDirRecord;
    for (size_t i = 0; i < components.size(); ++i) {
        const std::string& component = components[i];
        KeyValues entries = btree_scan(r, catalog_root_block_, block_size_, 0, 0,
                                       catalog_key(current_parent, kJTypeDirRec),
                                       vol_omap_root_block_, sealed_tree_base_);
        std::optional<DrecVal> drec;
        for (const auto& [key, value] : entries) {
            std::string name;
            try {
                name = decode_drec_name(key);
            } catch (const Error&) {
                continue;
            }
            if (name == component) {
                drec = DrecVal::parse(value);
                break;
            }
        }
        if (!drec) file_not_found(component);
        if (i + 1 == components.size()) return {drec->file_id, lookup_inode(drec->file_id)};
        if (drec->file_type() != kDtDir) {
            std::string joined;
            for (size_t j = 0; j <= i; ++j) joined += (j ? "/" : "") + components[j];
            not_a_directory(joined);
        }
        current_parent = drec->file_id;
    }
    file_not_found(raw_path);  // unreachable
}

std::vector<ApfsFileExtent> ApfsVolume::data_extents(uint64_t private_id) {
    RandomAccess& r = *reader_;
    std::vector<ApfsFileExtent> extents;
    if (fext_tree_oid_ != 0) {
        Compare compare = [private_id](BytesView key) -> int {
            if (key.size() < 8)
                invalid_btree("physical extent key is shorter than its private ID");
            uint64_t id = le64(key.data());
            return id < private_id ? -1 : id > private_id ? 1 : 0;
        };
        KeyValues entries =
            btree_scan(r, fext_tree_oid_, block_size_, 16, 16, compare, std::nullopt, std::nullopt);
        for (const auto& [key, value] : entries) {
            if (key.size() < 16) invalid_btree("physical extent key is too short");
            if (value.size() < 16) invalid_btree("physical extent value is too short");
            extents.push_back(ApfsFileExtent{le64(&key[8]), le64(&value[0]), le64(&value[8]), 0});
        }
        std::stable_sort(extents.begin(), extents.end(), [](const auto& a, const auto& b) {
            return a.logical_addr < b.logical_addr;
        });
        return extents;
    }
    KeyValues entries = btree_scan(r, catalog_root_block_, block_size_, 0, 0,
                                   catalog_key(private_id, kJTypeFileExtent),
                                   vol_omap_root_block_, sealed_tree_base_);
    for (const auto& [key, value] : entries) {
        if (key.size() < 16)
            corrupted(ipa::fmt("file extent key too short for a logical address: {} bytes",
                                  key.size()));
        extents.push_back(FileExtentVal::parse(le64(&key[8]), value));
    }
    return extents;
}

std::optional<Bytes> ApfsVolume::read_xattr(uint64_t oid, const std::string& name) {
    Bytes search_name(name.begin(), name.end());
    search_name.push_back(0);
    Compare compare = [oid, &search_name](BytesView key) -> int {
        int order = compare_key_to(key, oid, kJTypeXattr);
        if (order != 0) return order;
        BytesView tail = key.size() > kXattrKeyNameOffset ? key.subspan(kXattrKeyNameOffset)
                                                          : BytesView();
        return compare_bytes(tail, search_name);
    };
    auto value = btree_lookup(*reader_, catalog_root_block_, block_size_, 0, 0, compare,
                              vol_omap_root_block_, sealed_tree_base_);
    if (!value) return std::nullopt;
    XattrValue parsed = parse_xattr_value(*value);
    if (!parsed.data_stream) return std::move(parsed.embedded);
    std::vector<ApfsFileExtent> extents = data_extents(parsed.obj_id);
    return read_file_data(*reader_, block_size_, extents, parsed.size);
}

std::optional<CompressionHeader> ApfsVolume::compression(uint64_t oid) {
    std::optional<Bytes> attr = read_xattr(oid, kDecmpfsXattr);
    if (!attr) return std::nullopt;
    return compression_errors([&] { return CompressionHeader::parse(*attr); });
}

std::optional<Bytes> ApfsVolume::symlink_target(uint64_t oid) {
    Bytes search_name(kSymlinkXattrName, kSymlinkXattrName + std::strlen(kSymlinkXattrName));
    search_name.push_back(0);
    Compare compare = [oid, &search_name](BytesView key) -> int {
        int order = compare_key_to(key, oid, kJTypeXattr);
        if (order != 0) return order;
        BytesView tail = key.size() > kXattrKeyNameOffset ? key.subspan(kXattrKeyNameOffset)
                                                          : BytesView();
        return compare_bytes(tail, search_name);
    };
    auto value = btree_lookup(*reader_, catalog_root_block_, block_size_, 0, 0, compare,
                              vol_omap_root_block_, sealed_tree_base_);
    if (!value) return std::nullopt;
    XattrValue parsed = parse_xattr_value(*value);
    if (parsed.data_stream)
        unsupported("xattr is stored as a data stream, not embedded in the record");
    Bytes& target = parsed.embedded;
    while (!target.empty() && target.back() == 0) target.pop_back();
    return std::move(target);
}

ApfsFileStat ApfsVolume::stat(const std::string& path) {
    auto [oid, inode] = resolve_path(path);
    ApfsFileStat stat;
    stat.oid = oid;
    if (inode.kind() == kInodeSymlinkType) {
        auto target = symlink_target(oid);
        stat.size = target ? target->size() : inode.size();
    } else {
        stat.compression = compression(oid);
        stat.size = stat.compression ? stat.compression->uncompressed_size : inode.size();
    }
    stat.kind = inode.kind() == kInodeDirType       ? ApfsEntryKind::Directory
                : inode.kind() == kInodeSymlinkType ? ApfsEntryKind::Symlink
                                                    : ApfsEntryKind::File;
    stat.create_time = inode.create_time;
    stat.modify_time = inode.modify_time;
    stat.uid = inode.uid;
    stat.gid = inode.gid;
    stat.mode = inode.mode;
    stat.nlink = uint32_t(inode.nchildren_or_nlink);
    return stat;
}

bool ApfsVolume::exists(const std::string& path) {
    try {
        resolve_path(path);
        return true;
    } catch (const Error& error) {
        if (error.chain_starts_with("file not found: ")) return false;
        throw;
    }
}

std::vector<ApfsDirEntry> ApfsVolume::list_directory(const std::string& path) {
    uint64_t parent = kRootDirRecord;
    if (!(path == "/" || path.empty())) {
        auto [oid, inode] = resolve_path(path);
        if (inode.kind() != kInodeDirType) not_a_directory(path);
        parent = oid;
    }
    KeyValues entries = btree_scan(*reader_, catalog_root_block_, block_size_, 0, 0,
                                   catalog_key(parent, kJTypeDirRec), vol_omap_root_block_,
                                   sealed_tree_base_);
    std::vector<ApfsDirEntry> result;
    for (const auto& [key, value] : entries) {
        std::string name;
        DrecVal drec;
        try {
            name = decode_drec_name(key);
            drec = DrecVal::parse(value);
        } catch (const Error&) {
            continue;
        }
        ApfsEntryKind kind = drec.file_type() == kDtDir   ? ApfsEntryKind::Directory
                             : drec.file_type() == kDtLnk ? ApfsEntryKind::Symlink
                                                          : ApfsEntryKind::File;
        result.push_back(ApfsDirEntry{std::move(name), drec.file_id, kind, 0});
    }
    return result;
}

Bytes ApfsVolume::read_file(const std::string& path) {
    auto [oid, inode] = resolve_path(path);
    if (inode.kind() != kInodeSymlinkType) {
        if (auto header = compression(oid)) {
            std::optional<Bytes> attr = read_xattr(oid, kDecmpfsXattr);
            if (!attr) corrupted(ipa::fmt("inode {} lost its decmpfs attribute", oid));
            std::optional<Bytes> resource_fork;
            if (header->storage() == CompressionStorage::ResourceFork) {
                resource_fork = read_xattr(oid, kResourceForkXattr);
                if (!resource_fork)
                    corrupted(ipa::fmt(
                        "inode {} is compressed into its resource fork, but has none", oid));
            }
            return compression_errors([&] {
                return decmpfs_decompress(*attr, resource_fork ? &*resource_fork : nullptr);
            });
        }
    }
    if (inode.kind() == kInodeSymlinkType) {
        if (auto target = symlink_target(oid)) return std::move(*target);
    }
    std::vector<ApfsFileExtent> extents = data_extents(inode.private_id);
    return read_file_data(*reader_, block_size_, extents, inode.size());
}

std::optional<Bytes> ApfsVolume::get_xattr(const std::string& path, const std::string& name) {
    auto [oid, inode] = resolve_path(path);
    return read_xattr(oid, name);
}

std::pair<std::vector<ApfsFileExtent>, uint64_t> ApfsVolume::xattr_stream_info(
    const std::string& path, const std::string& name) {
    auto [oid, inode] = resolve_path(path);
    Bytes search_name(name.begin(), name.end());
    search_name.push_back(0);
    Compare compare = [oid = oid, &search_name](BytesView key) -> int {
        int order = compare_key_to(key, oid, kJTypeXattr);
        if (order != 0) return order;
        BytesView tail = key.size() > kXattrKeyNameOffset ? key.subspan(kXattrKeyNameOffset)
                                                          : BytesView();
        return compare_bytes(tail, search_name);
    };
    auto value = btree_lookup(*reader_, catalog_root_block_, block_size_, 0, 0, compare,
                              vol_omap_root_block_, sealed_tree_base_);
    if (!value) file_not_found(path + ": " + name);
    XattrValue parsed = parse_xattr_value(*value);
    if (!parsed.data_stream) unsupported(name + " is embedded, not a data stream");
    return {data_extents(parsed.obj_id), parsed.size};
}

// --- extents::ApfsForkReader -------------------------------------------------------
ApfsForkReader::ApfsForkReader(std::shared_ptr<RandomAccess> reader, uint32_t block_size,
                               const std::vector<ApfsFileExtent>& extents, uint64_t logical_size)
    : reader_(std::move(reader)), logical_size_(logical_size) {
    if (block_size == 0 && !extents.empty()) corrupted("APFS fork has zero block size");
    for (const auto& record : extents) {
        uint64_t length = record.length();
        if (length == 0) continue;
        if (record.phys_block_num > UINT64_MAX / block_size)
            corrupted("APFS extent physical offset overflow");
        if (record.logical_addr > UINT64_MAX - length)
            corrupted("APFS extent logical range overflow");
        extent_map_.push_back(Span{record.logical_addr, record.phys_block_num * block_size, length});
    }
    std::stable_sort(extent_map_.begin(), extent_map_.end(),
                     [](const Span& a, const Span& b) { return a.logical < b.logical; });
}

size_t ApfsForkReader::read_at(uint64_t offset, uint8_t* buffer, size_t size) {
    if (offset >= logical_size_) return 0;
    const size_t to_read = size_t(std::min<uint64_t>(size, logical_size_ - offset));
    size_t total = 0;
    while (total < to_read) {
        const uint64_t position = offset + total;
        const uint64_t wanted = to_read - total;
        size_t chunk = 0;
        const Span* data = nullptr;
        for (const Span& span : extent_map_) {
            if (position >= span.logical && position < span.logical + span.length) {
                data = &span;
                break;
            }
        }
        if (data) {
            uint64_t available = data->logical + data->length - position;
            chunk = size_t(std::min(wanted, available));
            reader_->read_exact_at(data->physical + (position - data->logical), buffer + total,
                                   chunk);
        } else {
            uint64_t next_start = logical_size_;
            for (const Span& span : extent_map_)
                if (span.logical > position) next_start = std::min(next_start, span.logical);
            uint64_t available = next_start > position ? next_start - position : 0;
            chunk = size_t(std::min(wanted, available));
            std::memset(buffer + total, 0, chunk);
        }
        if (chunk == 0) break;
        total += chunk;
    }
    return total;
}

}  // namespace ipa::assets::detail
