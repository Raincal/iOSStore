// Cache-file helpers shared by the SAP and ADI asset bundles.
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "assets/sap_assets.h"
#include "core/bytes.h"
#include "core/fs.h"

namespace ipa::assets::detail {

// sap_assets::read_cache_file: size-checked read with cancellation checks.
Bytes read_cache_file(const std::string& path, uint64_t expected_size);

// Writes `data` with op::check() between chunks (operation::copy).
void write_with_checks(fs::File& file, BytesView data);

// Identity of an installed cache file. Files are only ever replaced by rename,
// so (dev, inode, size, mtime) changes whenever the content can have changed.
struct FileStamp {
    uint64_t dev = 0;
    uint64_t ino = 0;
    uint64_t size = 0;
    int64_t mtime = 0;
    bool operator==(const FileStamp&) const = default;
};

// Stamps of <directory>/<spec.name> for every spec; nullopt when a file is
// missing, not a regular file or has the wrong size.
std::optional<std::vector<FileStamp>> stamp_files(const std::string& directory,
                                                  std::span<const AssetSpec> specs);

// In-process memo of the last validated bundle. load_or_download() is called
// for every signer / provisioning session; this keeps SHA-256 validation to
// once per process per set of installed files, and hands out the live bundle
// while someone still holds it (weak reference: ~125 MB is not pinned).
template <typename Bundle>
class BundleMemo {
public:
    // The live bundle for `directory` when its files are unchanged since they
    // were validated. Sets `trusted` when the files were validated earlier in
    // this process (digests may be skipped on re-read).
    std::shared_ptr<const Bundle> lookup(const std::string& directory,
                                         const std::optional<std::vector<FileStamp>>& stamps,
                                         bool& trusted) {
        std::lock_guard lock(mutex_);
        trusted = stamps && validated_ && directory_ == directory && stamps_ == *stamps;
        return trusted ? bundle_.lock() : nullptr;
    }

    // Records a bundle that was validated against files with `stamps`
    // (nullopt: not backed by the cache, e.g. the cache write failed).
    std::shared_ptr<const Bundle> remember(const std::string& directory,
                                           std::optional<std::vector<FileStamp>> stamps,
                                           Bundle bundle) {
        auto shared = std::make_shared<const Bundle>(std::move(bundle));
        std::lock_guard lock(mutex_);
        directory_ = directory;
        validated_ = stamps.has_value();
        stamps_ = stamps ? std::move(*stamps) : std::vector<FileStamp>{};
        bundle_ = shared;
        return shared;
    }

private:
    std::mutex mutex_;
    std::string directory_;
    std::vector<FileStamp> stamps_;
    bool validated_ = false;
    std::weak_ptr<const Bundle> bundle_;
};

}  // namespace ipa::assets::detail
