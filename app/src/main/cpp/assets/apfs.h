// Read-only APFS reader: the subset of the vendored `apfs` 0.4.1 crate
// (ipatool-rs v0.3.6 vendor/apfs) that the SAP asset pipeline uses —
// container/checkpoint superblocks, object maps, sealed-volume catalog B-tree
// lookups by path, inodes, extended attributes, extents, `stat` and whole-file
// reads including decmpfs-compressed files.
//
// Errors carry the crate's Display strings ("file not found: ...",
// "invalid checksum", "invalid B-tree: ...", "decmpfs: ..."); failures of the
// underlying reader propagate unchanged (cancellation included).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "assets/decmpfs.h"
#include "core/bytes.h"
#include "core/io.h"

namespace ipa::assets::detail {

enum class ApfsEntryKind { File, Directory, Symlink };

struct ApfsFileExtent {
    uint64_t logical_addr = 0;      // from the record key
    uint64_t flags_and_length = 0;  // j_file_extent_val_t
    uint64_t phys_block_num = 0;
    uint64_t crypto_id = 0;
    uint64_t length() const { return flags_and_length & 0x00ffffffffffffffULL; }
};

struct ApfsFileStat {
    uint64_t oid = 0;
    ApfsEntryKind kind = ApfsEntryKind::File;
    uint64_t size = 0;  // decompressed size for compressed files
    int64_t create_time = 0;
    int64_t modify_time = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint16_t mode = 0;
    uint32_t nlink = 0;
    std::optional<CompressionHeader> compression;
};

struct ApfsDirEntry {
    std::string name;
    uint64_t oid = 0;
    ApfsEntryKind kind = ApfsEntryKind::File;
    uint64_t size = 0;
};

struct ApfsVolumeInfo {
    std::string name;
    uint32_t block_size = 0;
    uint64_t num_files = 0;
    uint64_t num_directories = 0;
    uint64_t num_symlinks = 0;
};

class ApfsVolume {
public:
    // Opens the container and mounts its first volume.
    static ApfsVolume open(std::shared_ptr<RandomAccess> reader);

    const ApfsVolumeInfo& volume_info() const { return info_; }
    ApfsFileStat stat(const std::string& path);
    bool exists(const std::string& path);
    std::vector<ApfsDirEntry> list_directory(const std::string& path);
    // Whole file (decompressed when transparently compressed).
    Bytes read_file(const std::string& path);
    // Extended attribute value (embedded or data stream), nullopt when absent.
    std::optional<Bytes> get_xattr(const std::string& path, const std::string& name);
    // Physical extent map + size of an xattr data stream (resource forks).
    std::pair<std::vector<ApfsFileExtent>, uint64_t> xattr_stream_info(const std::string& path,
                                                                       const std::string& name);

    const std::shared_ptr<RandomAccess>& reader() const { return reader_; }

private:
    struct Inode;
    ApfsVolume() = default;
    std::pair<uint64_t, Inode> resolve_path(const std::string& path);
    std::optional<Bytes> read_xattr(uint64_t oid, const std::string& name);
    std::vector<ApfsFileExtent> data_extents(uint64_t private_id);
    std::optional<CompressionHeader> compression(uint64_t oid);
    std::optional<Bytes> symlink_target(uint64_t oid);

    std::shared_ptr<RandomAccess> reader_;
    uint32_t block_size_ = 0;
    uint64_t vol_omap_root_block_ = 0;
    uint64_t catalog_root_block_ = 0;
    uint64_t sealed_tree_base_ = 0;
    uint64_t fext_tree_oid_ = 0;
    ApfsVolumeInfo info_;
};

// Presents a file's (or data stream's) extents as one positional stream;
// gaps between extents read as zeros (extents::ApfsForkReader).
class ApfsForkReader final : public RandomAccess {
public:
    ApfsForkReader(std::shared_ptr<RandomAccess> reader, uint32_t block_size,
                   const std::vector<ApfsFileExtent>& extents, uint64_t logical_size);
    uint64_t size() const override { return logical_size_; }
    size_t read_at(uint64_t offset, uint8_t* buffer, size_t size) override;

private:
    struct Span {
        uint64_t logical;
        uint64_t physical;
        uint64_t length;
    };
    std::shared_ptr<RandomAccess> reader_;
    uint64_t logical_size_;
    std::vector<Span> extent_map_;
};

// APFS Fletcher-64 over `data` (length a multiple of 4) and object verification.
uint64_t apfs_fletcher64(BytesView data);
bool apfs_verify_object(BytesView block);

}  // namespace ipa::assets::detail
