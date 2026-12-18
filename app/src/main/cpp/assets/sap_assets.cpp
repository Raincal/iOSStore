// Port of ipatool-rs src/sap_assets.rs: pinned macOS 27.0.1 (26A434) framework
// images for the SAP, KBSync and FairPlay guests.

#include "assets/sap_assets.h"

#include <cerrno>
#include <chrono>
#include "core/fmt.h"
#include <mutex>

#include "assets/apfs.h"
#include "assets/asset_cache.h"
#include "assets/dyld_export.h"
#include "assets/sap_aea.h"
#include "assets/sap_archive.h"
#include "assets/sap_remote.h"
#include "assets/sap_system_os.h"
#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/log.h"
#include "core/operation.h"

namespace ipa::assets {

const std::array<AssetSpec, 4> kSapAssetSpecs = {{
    {"AppleMediaServices", 14813888,
     "95f4558aa2c0ccd9f96ed479e336b630b46bf4b4e0baabc1c1ac8c7d55e21ab4"},
    {"commerce", 8092640, "76de40a4a32f691947cb926ce3b128d2fc446f7cac9755f831c406cf5a316ac9"},
    {"CoreFP", 94842464, "2c30fa2b5f695fd66c0360dce72f54757d03ddb7107549715c12cb359a003b46"},
    {"CoreFP.icxs", 7365344, "cb8f55330ec567da3e692dab5f5388bed0312dd9093340477c5759078cc2aa7b"},
}};

namespace {

using namespace detail;

constexpr const char* kCacheDirectory = "apple-assets-macos-27-26A434-arm64-v1";
constexpr uint64_t kFileSystemImageSize = 14189330432ULL;
constexpr const char* kAppleMediaServicesImage =
    "/System/Library/PrivateFrameworks/AppleMediaServices.framework/Versions/A/AppleMediaServices";
constexpr const char* kFrameworkPaths[3] = {
    "/System/Library/PrivateFrameworks/CommerceKit.framework/Versions/A/Resources/commerce",
    "/System/Library/PrivateFrameworks/CoreFP.framework/Versions/A/CoreFP",
    "/System/Library/PrivateFrameworks/CoreFP.framework/Versions/A/Resources/CoreFP.icxs",
};

std::mutex g_cache_download;
BundleMemo<SapAssetBundle> g_memo;

void validate_file(const AssetSpec& spec, BytesView bytes) {
    if (bytes.size() != spec.size)
        bail(ipa::fmt("apple SAP asset {} has size {}, expected {}", spec.name, bytes.size(),
                         spec.size));
    if (crypto::sha256_hex(bytes) != spec.sha256)
        bail(ipa::fmt("apple SAP asset {} failed integrity verification", spec.name));
}

std::array<const Bytes*, 4> files(const SapAssetBundle& bundle) {
    return {&bundle.apple_media_services, &bundle.commerce, &bundle.core_fp, &bundle.core_fp_icxs};
}

// `trusted`: these exact files were validated earlier in this process, so only
// their sizes are re-checked (the SHA-256 pass over ~125 MB is skipped).
SapAssetBundle load_from(const std::string& directory, bool trusted = false) {
    SapAssetBundle bundle;
    std::array<Bytes*, 4> targets = {&bundle.apple_media_services, &bundle.commerce,
                                     &bundle.core_fp, &bundle.core_fp_icxs};
    for (size_t i = 0; i < kSapAssetSpecs.size(); ++i) {
        const AssetSpec& spec = kSapAssetSpecs[i];
        op::check();
        std::string path = fs::join(directory, spec.name);
        *targets[i] = with_context_lazy(
            [&] { return ipa::fmt("read cached Apple SAP asset {}", spec.name); },
            [&] { return read_cache_file(path, spec.size); });
        if (!trusted) validate_file(spec, *targets[i]);
    }
    return bundle;
}

// Loads the cache through the in-process memo; nullptr when the cache is
// absent or invalid (Rust: any load error falls through to the download).
std::shared_ptr<const SapAssetBundle> load_memoized(const std::string& directory) {
    auto before = stamp_files(directory, kSapAssetSpecs);
    if (!before) return nullptr;
    bool trusted = false;
    if (auto live = g_memo.lookup(directory, before, trusted)) return live;
    try {
        SapAssetBundle bundle = load_from(directory, trusted);
        // A file replaced while it was being read is validated again next time.
        auto after = stamp_files(directory, kSapAssetSpecs);
        return g_memo.remember(directory, after == before ? after : std::nullopt,
                               std::move(bundle));
    } catch (const Error& error) {
        if (op::is_cancellation(error)) throw;
        return nullptr;
    }
}

void save_to(const SapAssetBundle& bundle, const std::string& directory) {
    bundle.validate();
    with_context_lazy([&] { return ipa::fmt("create SAP asset cache {}", directory); },
                      [&] { fs::create_dir_all(directory, 0700); });
    fs::set_permissions(directory, 0700);
    auto contents = files(bundle);
    for (size_t i = 0; i < kSapAssetSpecs.size(); ++i) {
        const AssetSpec& spec = kSapAssetSpecs[i];
        op::check();
        fs::TempFile temporary = with_context_lazy(
            [&] { return ipa::fmt("create temporary cache file for {}", spec.name); },
            [&] { return fs::TempFile::create_in(directory); });
        write_with_checks(temporary.file(), *contents[i]);
        temporary.file().sync();
        op::check();
        with_context_lazy([&] { return ipa::fmt("install cached SAP asset {}", spec.name); },
                          [&] { temporary.persist(fs::join(directory, spec.name)); });
    }
}

struct FrameworkAssets {
    Bytes commerce;
    Bytes core_fp;
    Bytes core_fp_icxs;
};

template <typename Report>
FrameworkAssets download_from_restore(const PinnedRestore& restore, Report on_extracted) {
    std::shared_ptr<AeaReader> image = with_context("open encrypted macOS filesystem", [&] {
        return AeaReader::open(restore.remote, restore.file_system);
    });
    if (image->size() != kFileSystemImageSize)
        bail(ipa::fmt("macOS filesystem has size {}, expected {}", image->size(),
                         kFileSystemImageSize));
    ApfsVolume volume =
        with_context("open macOS APFS volume", [&] { return ApfsVolume::open(image); });
    std::array<Bytes, 3> extracted;
    for (size_t index = 0; index < 3; ++index) {
        const AssetSpec& spec = kSapAssetSpecs[index + 1];
        const std::string path = kFrameworkPaths[index];
        op::check();
        ApfsFileStat stat = with_context_lazy(
            [&] { return ipa::fmt("inspect Apple SAP asset {}", spec.name); },
            [&] { return volume.stat(path); });
        if (stat.size != spec.size)
            bail(ipa::fmt("apple SAP asset {} has size {}, expected {}", spec.name, stat.size,
                             spec.size));
        extracted[index] = with_context_lazy(
            [&] { return ipa::fmt("extract Apple SAP asset {}", spec.name); },
            [&] { return volume.read_file(path); });
        validate_file(spec, extracted[index]);
        on_extracted(index + 1);
    }
    log::info("SAP assets: macOS filesystem segments decoded: {} (segment size {})",
              image->segments_decoded(), image->segment_size());
    return FrameworkAssets{std::move(extracted[0]), std::move(extracted[1]),
                           std::move(extracted[2])};
}

// Phase diagnostics for device logs (no secret material).
class PhaseLog {
public:
    void mark(std::string_view phase) {
        auto now = std::chrono::steady_clock::now();
        log::info("SAP assets: {} after {:.1f} s, {:.1f} MB in {} range requests", phase,
                  std::chrono::duration<double>(now - started_).count(),
                  double(fetched_bytes() - bytes_) / 1e6, range_requests() - requests_);
    }

private:
    std::chrono::steady_clock::time_point started_ = std::chrono::steady_clock::now();
    uint64_t bytes_ = fetched_bytes();
    uint64_t requests_ = range_requests();
};

SapAssetBundle download_pinned() {
    PhaseLog phases;
    auto report = [&](size_t completed) {
        op::progress(op::Stage::Preparing, completed, kSapAssetSpecs.size());
        if (completed > 0) phases.mark(ipa::fmt("{} of {} assets", completed, kSapAssetSpecs.size()));
    };
    report(0);
    PinnedRestore restore = with_context("open pinned macOS restore archive",
                                         [] { return PinnedRestore::open(); });
    phases.mark("restore archive opened");
    FrameworkAssets frameworks = download_from_restore(restore, report);
    SapAssetBundle bundle;
    {
        SystemOsCache system_os = SystemOsCache::open(restore);
        phases.mark("SystemOS shared cache indexed");
        bundle.apple_media_services =
            with_context("extract AppleMediaServices from SystemOS shared cache",
                         [&] { return export_image(system_os, kAppleMediaServicesImage); });
    }
    bundle.commerce = std::move(frameworks.commerce);
    bundle.core_fp = std::move(frameworks.core_fp);
    bundle.core_fp_icxs = std::move(frameworks.core_fp_icxs);
    bundle.validate();
    op::progress(op::Stage::Preparing, kSapAssetSpecs.size(), kSapAssetSpecs.size());
    phases.mark("AppleMediaServices exported");
    return bundle;
}

}  // namespace

std::string sap_cache_directory() {
    return fs::join(fs::join(fs::join(config().cache_dir, "ipatool"), "sap"), kCacheDirectory);
}

bool sap_cached_present() {
    try {
        std::string directory = sap_cache_directory();
        for (const AssetSpec& spec : kSapAssetSpecs) {
            auto meta = fs::metadata(fs::join(directory, spec.name));
            if (!meta || meta->size != spec.size) return false;
        }
        return true;
    } catch (const Error&) {
        return false;
    }
}

uint64_t restore_fetched_bytes() { return detail::fetched_bytes(); }

void SapAssetBundle::validate() const {
    auto contents = files(*this);
    for (size_t i = 0; i < kSapAssetSpecs.size(); ++i) {
        op::check();
        validate_file(kSapAssetSpecs[i], *contents[i]);
    }
}

SapAssetBundle SapAssetBundle::load_cached() {
    const std::string directory = sap_cache_directory();
    auto stamps = stamp_files(directory, kSapAssetSpecs);
    bool trusted = false;
    if (auto live = g_memo.lookup(directory, stamps, trusted)) return *live;
    return load_from(directory, trusted);
}

std::shared_ptr<const SapAssetBundle> SapAssetBundle::load_or_download() {
    op::check();
    const std::string directory = sap_cache_directory();
    if (auto cached = load_memoized(directory)) return cached;
    // Opening the login form and loading a saved account can overlap.
    // Only one in-process caller should populate the shared cache.
    // (Deviation: Rust blocked on the mutex; this wait stays cancellable.)
    std::unique_lock download(g_cache_download, std::defer_lock);
    for (;;) {
        op::check();
        if (download.try_lock()) break;
        op::sleep(std::chrono::milliseconds(100));
    }
    if (auto cached = load_memoized(directory)) return cached;
    SapAssetBundle bundle = download_pinned();
    save_to(bundle, directory);
    return g_memo.remember(directory, stamp_files(directory, kSapAssetSpecs), std::move(bundle));
}

}  // namespace ipa::assets
