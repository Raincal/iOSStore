// Port of ipatool-rs src/adi/assets.rs: Apple's x86-64 Android CoreADI
// libraries read from the official Apple Music APK with HTTP Range requests of
// just the two ZIP members, pinned by size + SHA-256 and cached.

#include "assets/adi_assets.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include "core/fmt.h"
#include <map>
#include <mutex>
#include <optional>

#include "assets/adi_remote.h"
#include "assets/asset_cache.h"
#include "assets/sap_remote.h"
#include "core/compress.h"
#include "core/config.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/http.h"
#include "core/operation.h"
#include "core/strings.h"
#include "core/zip.h"

namespace ipa::assets {

const std::array<AssetSpec, 2> kAdiAssetSpecs = {{
    {"libCoreADI.so", 1596128, "ece4ffa6bbe4239e8f0d4714da57e62ce5e3c581d19553a83d78ac897783b905"},
    {"libstoreservicescore.so", 2391768,
     "d8be230df34c0044758d43e33a8dabd3236b9a4258c4d48cb366911224d52f68"},
}};

namespace detail {
namespace {

constexpr const char* kAdiCacheDirectory = "apple-adi-android-4.9.6-x86_64-v1";
constexpr const char* kApkUrl =
    "https://apps.mzstatic.com/content/android-apple-music-apk/applemusic.apk";
constexpr auto kRequestTimeout = std::chrono::seconds(30);
constexpr auto kFullArchiveTimeout = std::chrono::seconds(180);
constexpr uint64_t kMaxEntrySize = 16 << 20;
constexpr uint64_t kMaxArchiveSize = 512 << 20;

constexpr uint32_t kLocalFileHeaderSignature = 0x04034b50;
constexpr uint32_t kCentralDirectoryHeaderSignature = 0x02014b50;
constexpr uint32_t kEndOfCentralDirectorySignature = 0x06054b50;
constexpr uint32_t kZip64EndOfCentralDirectorySignature = 0x06064b50;
constexpr uint32_t kZip64EndOfCentralDirectoryLocatorSignature = 0x07064b50;
constexpr size_t kEocdMinSize = 22;
constexpr uint64_t kZip64EocdLocatorSize = 20;
constexpr uint64_t kZip64EocdMinSize = 56;
constexpr uint64_t kMaxZipCommentSize = 0xffff;
constexpr uint64_t kZip32Max = 0xffffffffULL;
constexpr uint64_t kZip16Max = 0xffff;
constexpr uint16_t kZip64ExtraFieldId = 0x0001;

const char* const kMembers[2] = {"lib/x86_64/libCoreADI.so", "lib/x86_64/libstoreservicescore.so"};

uint16_t read_u16_le(BytesView buf, size_t offset) {
    if (offset > buf.size() || buf.size() - offset < 2) bail("truncated u16 in ZIP metadata");
    return le16(&buf[offset]);
}
uint32_t read_u32_le(BytesView buf, size_t offset) {
    if (offset > buf.size() || buf.size() - offset < 4) bail("truncated u32 in ZIP metadata");
    return le32(&buf[offset]);
}
uint64_t read_u64_le(BytesView buf, size_t offset) {
    if (offset > buf.size() || buf.size() - offset < 8) bail("truncated u64 in ZIP metadata");
    return le64(&buf[offset]);
}

struct EndOfCentralDirectory {
    uint64_t offset = 0;
    uint64_t entries = 0;
    uint64_t central_directory_size = 0;
    uint64_t central_directory_offset = 0;
};

struct CentralDirectory {
    uint64_t size = 0;
    uint64_t offset = 0;
};

struct CentralDirectoryEntry {
    uint16_t compression_method = 0;
    uint16_t flags = 0;
    uint64_t compressed_size = 0;
    uint64_t uncompressed_size = 0;
    uint64_t local_header_offset = 0;
};

EndOfCentralDirectory find_eocd_in_tail(BytesView tail, uint64_t tail_start) {
    if (tail.size() < kEocdMinSize) bail("archive tail too small for EOCD");
    for (size_t pos = tail.size() - kEocdMinSize + 1; pos-- > 0;) {
        if (read_u32_le(tail, pos) != kEndOfCentralDirectorySignature) continue;
        size_t comment_len = read_u16_le(tail, pos + 20);
        if (pos + kEocdMinSize + comment_len != tail.size()) continue;
        if (read_u16_le(tail, pos + 4) != 0 || read_u16_le(tail, pos + 6) != 0)
            bail("multi-disk ZIP archives are not supported");
        return EndOfCentralDirectory{tail_start + pos, read_u16_le(tail, pos + 10),
                                     read_u32_le(tail, pos + 12), read_u32_le(tail, pos + 16)};
    }
    bail("could not find ZIP end of central directory");
}

void apply_zip64_extra_field(BytesView extra_field, CentralDirectoryEntry& entry) {
    const bool needs_uncompressed = entry.uncompressed_size == kZip32Max;
    const bool needs_compressed = entry.compressed_size == kZip32Max;
    const bool needs_offset = entry.local_header_offset == kZip32Max;
    size_t pos = 0;
    while (pos + 4 <= extra_field.size()) {
        uint16_t header_id = read_u16_le(extra_field, pos);
        size_t data_size = read_u16_le(extra_field, pos + 2);
        pos += 4;
        if (data_size > extra_field.size() - pos) bail("truncated ZIP64 extra field");
        BytesView data = extra_field.subspan(pos, data_size);
        if (header_id == kZip64ExtraFieldId) {
            size_t offset = 0;
            if (needs_uncompressed) {
                entry.uncompressed_size = read_u64_le(data, offset);
                offset += 8;
            }
            if (needs_compressed) {
                entry.compressed_size = read_u64_le(data, offset);
                offset += 8;
            }
            if (needs_offset) entry.local_header_offset = read_u64_le(data, offset);
            break;
        }
        pos += data_size;
    }
    if (entry.uncompressed_size == kZip32Max || entry.compressed_size == kZip32Max ||
        entry.local_header_offset == kZip32Max)
        bail("missing ZIP64 extra field values");
}

std::tuple<std::string, CentralDirectoryEntry, size_t> parse_central_directory_entry(BytesView cd,
                                                                                     size_t pos) {
    if (read_u32_le(cd, pos) != kCentralDirectoryHeaderSignature)
        bail("invalid ZIP central directory signature");
    CentralDirectoryEntry entry;
    entry.flags = read_u16_le(cd, pos + 8);
    entry.compression_method = read_u16_le(cd, pos + 10);
    const size_t file_name_len = read_u16_le(cd, pos + 28);
    const size_t extra_field_len = read_u16_le(cd, pos + 30);
    const size_t comment_len = read_u16_le(cd, pos + 32);
    const size_t file_name_start = pos + 46;
    const size_t extra_field_start = file_name_start + file_name_len;
    const size_t comment_start = extra_field_start + extra_field_len;
    const size_t next = comment_start + comment_len;
    if (extra_field_start > cd.size()) bail("truncated ZIP file name");
    if (comment_start > cd.size()) bail("truncated ZIP extra field");
    if (next > cd.size()) bail("truncated ZIP comment");
    entry.compressed_size = read_u32_le(cd, pos + 20);
    entry.uncompressed_size = read_u32_le(cd, pos + 24);
    entry.local_header_offset = read_u32_le(cd, pos + 42);
    apply_zip64_extra_field(cd.subspan(extra_field_start, extra_field_len), entry);
    std::string name = str::utf8_lossy(
        std::string_view(reinterpret_cast<const char*>(&cd[file_name_start]), file_name_len));
    return {std::move(name), entry, next};
}

uint64_t local_file_data_offset(BytesView local_header, uint64_t local_header_offset) {
    if (read_u32_le(local_header, 0) != kLocalFileHeaderSignature)
        bail("invalid ZIP local file header");
    uint64_t file_name_len = read_u16_le(local_header, 26);
    uint64_t extra_field_len = read_u16_le(local_header, 28);
    if (local_header_offset > UINT64_MAX - 30 - file_name_len - extra_field_len)
        bail("ZIP local file data offset overflow");
    return local_header_offset + 30 + file_name_len + extra_field_len;
}

Bytes decompress_entry(const CentralDirectoryEntry& entry, BytesView compressed) {
    if ((entry.flags & 1) == 1) bail("encrypted ZIP entries are not supported");
    if (entry.uncompressed_size > SIZE_MAX) bail("ZIP entry too large");
    Bytes out;
    switch (entry.compression_method) {
        case 0:
            out.assign(compressed.begin(), compressed.end());
            break;
        case 8:
            out = with_context("inflate remote ZIP entry", [&] {
                return compress::inflate(compressed, compress::Format::Raw,
                                         size_t(entry.uncompressed_size) + 1);
            });
            break;
        default:
            bail(ipa::fmt("unsupported ZIP compression method {}", entry.compression_method));
    }
    if (out.size() != entry.uncompressed_size)
        bail(ipa::fmt("ZIP entry size mismatch: expected {}, got {}", entry.uncompressed_size,
                         out.size()));
    return out;
}

// Minimal HTTP Range partial-ZIP reader for the two x86-64 ADI libraries.
class RemoteZip {
public:
    static RemoteZip open(const std::string& url) {
        op::check();
        http::Request request = make_request(url, "bytes=0-0");
        http::Response response = with_context("probe Apple ADI archive range support",
                                               [&] { return http::send(request, 1 << 16); });
        if (response.status != 206)
            bail(ipa::fmt("expected partial content response, got HTTP {}",
                             status_display(response.status)));
        std::optional<uint64_t> size;
        if (auto range = response.header("Content-Range")) {
            size_t slash = range->rfind('/');
            size = str::parse_u64(slash == std::string::npos ? *range : range->substr(slash + 1));
        }
        if (!size) bail("missing Content-Range total size");
        return RemoteZip(url, *size);
    }

    Bytes read_range(uint64_t start, uint64_t length) const {
        op::check();
        if (length == 0) return {};
        if (start >= size_) bail("ZIP range starts past end of file");
        if (start > UINT64_MAX - (length - 1)) bail("ZIP range end overflow");
        const uint64_t end = std::min(start + length - 1, size_ - 1);
        const uint64_t expected = end - start + 1;
        if (expected > SIZE_MAX) bail("range length overflow");
        http::Request request = make_request(url_, ipa::fmt("bytes={}-{}", start, end));
        auto response = with_context("fetch Apple ADI archive range",
                                     [&] { return http::open(request); });
        if (response->status != 206)
            bail(ipa::fmt("expected partial content response, got HTTP {}",
                             status_display(response->status)));
        Bytes bytes(size_t(expected) + 1);
        size_t total = with_context("read range response body", [&] {
            size_t total = 0;
            while (total < bytes.size()) {
                size_t count = response->read(bytes.data() + total, bytes.size() - total);
                if (count == 0) break;
                total += count;
            }
            return total;
        });
        bytes.resize(total);
        if (bytes.size() != expected)
            bail(ipa::fmt("short range response: expected {} bytes, got {}", expected,
                             bytes.size()));
        record_fetched(bytes.size());
        return bytes;
    }

    Bytes read_central_directory() const {
        const uint64_t tail_len = std::min<uint64_t>(size_, kMaxZipCommentSize + kEocdMinSize);
        const uint64_t tail_start = size_ - tail_len;
        Bytes tail = read_range(tail_start, tail_len);
        EndOfCentralDirectory eocd = find_eocd_in_tail(tail, tail_start);
        CentralDirectory directory;
        if (eocd.entries == kZip16Max || eocd.central_directory_size == kZip32Max ||
            eocd.central_directory_offset == kZip32Max)
            directory = read_zip64_central_directory(eocd);
        else
            directory = CentralDirectory{eocd.central_directory_size, eocd.central_directory_offset};
        return read_range(directory.offset, directory.size);
    }

private:
    RemoteZip(std::string url, uint64_t size) : url_(std::move(url)), size_(size) {}

    static http::Request make_request(const std::string& url, const std::string& range) {
        http::Request request = http::Request::get(url);
        request.headers.set("Accept-Encoding", "identity");
        request.headers.set("Range", range);
        request.decompress = false;
        request.timeout = kRequestTimeout;
        request.connect_timeout = std::chrono::seconds(15);
        return request;
    }

    CentralDirectory read_zip64_central_directory(const EndOfCentralDirectory& eocd) const {
        if (eocd.offset < kZip64EocdLocatorSize)
            bail("missing ZIP64 end of central directory locator");
        Bytes locator = read_range(eocd.offset - kZip64EocdLocatorSize, kZip64EocdLocatorSize);
        if (read_u32_le(locator, 0) != kZip64EndOfCentralDirectoryLocatorSignature)
            bail("invalid ZIP64 end of central directory locator");
        uint32_t disk_number = read_u32_le(locator, 4);
        uint64_t eocd64_offset = read_u64_le(locator, 8);
        uint32_t disk_count = read_u32_le(locator, 16);
        if (disk_number != 0 || disk_count > 1) bail("multi-disk ZIP archives are not supported");
        Bytes record = read_range(eocd64_offset, kZip64EocdMinSize);
        if (read_u32_le(record, 0) != kZip64EndOfCentralDirectorySignature)
            bail("invalid ZIP64 end of central directory");
        if (read_u64_le(record, 4) < 44) bail("invalid ZIP64 end of central directory size");
        if (read_u32_le(record, 16) != 0 || read_u32_le(record, 20) != 0)
            bail("multi-disk ZIP archives are not supported");
        return CentralDirectory{read_u64_le(record, 40), read_u64_le(record, 48)};
    }

    std::string url_;
    uint64_t size_;
};

}  // namespace

std::map<std::string, Bytes> read_remote_zip_entries(const std::string& url,
                                                     uint64_t max_entry_size) {
    RemoteZip remote = RemoteZip::open(url);
    Bytes central_directory = remote.read_central_directory();
    std::map<std::string, CentralDirectoryEntry> matched;
    size_t pos = 0;
    while (pos < central_directory.size() && matched.size() < std::size(kMembers)) {
        auto [name, entry, next] = parse_central_directory_entry(central_directory, pos);
        for (const char* member : kMembers)
            if (name == member) matched.emplace(name, entry);
        pos = next;
    }
    for (const char* member : kMembers)
        if (!matched.count(member)) bail(ipa::fmt("remote ZIP archive is missing {}", member));
    std::map<std::string, Bytes> out;
    for (const auto& [name, entry] : matched) {
        if (entry.uncompressed_size > max_entry_size || entry.compressed_size > max_entry_size)
            bail(ipa::fmt("{} exceeds size limit ({} bytes)", name,
                             std::max(entry.uncompressed_size, entry.compressed_size)));
        Bytes local_header = remote.read_range(entry.local_header_offset, 30);
        uint64_t data_offset = local_file_data_offset(local_header, entry.local_header_offset);
        Bytes compressed = remote.read_range(data_offset, entry.compressed_size);
        out.emplace(name, decompress_entry(entry, compressed));
    }
    return out;
}

// Fallback when a proxy strips Range headers. Streams the APK to a private
// temporary file (instead of holding up to 512 MiB in memory on a phone).
std::map<std::string, Bytes> download_full_archive(const std::string& url) {
    op::check();
    http::Request request = http::Request::get(url);
    request.timeout = kFullArchiveTimeout;
    request.connect_timeout = std::chrono::seconds(15);
    request.decompress = false;
    auto response = with_context("download Apple ADI archive", [&] { return http::open(request); });
    if (response->status < 200 || response->status >= 300)
        bail(ipa::fmt("Apple ADI archive download returned HTTP {}",
                         status_display(response->status)));
    const std::string temp_dir = config().temp_dir();
    fs::create_dir_all(temp_dir);
    fs::TempFile archive_file = fs::TempFile::create_in(temp_dir, ".adi-apk");
    uint64_t total = with_context("read Apple ADI archive bytes", [&] {
        Bytes buffer(1 << 16);
        uint64_t total = 0;
        for (;;) {
            op::check();
            size_t count = response->read(buffer.data(), buffer.size());
            if (count == 0) break;
            total += count;
            if (total > kMaxArchiveSize)
                bail(ipa::fmt("Apple ADI archive exceeds limit ({} bytes)", total));
            archive_file.file().write_all(buffer.data(), count);
            record_fetched(count);
        }
        return total;
    });
    (void)total;
    auto source = std::make_shared<fs::FileRandomAccess>(archive_file.path());
    zip::Archive zip = with_context("open Apple ADI ZIP archive", [&] { return zip::Archive(source); });
    std::map<std::string, Bytes> out;
    for (const char* member : kMembers) {
        op::check();
        std::optional<size_t> index = zip.find(member);
        if (!index) {
            Error error("specified file not found in archive");
            error.context(ipa::fmt("Apple ADI archive missing {}", member));
            throw error;
        }
        const zip::Entry& entry = zip.entry(*index);
        if (entry.size > kMaxEntrySize)
            bail(ipa::fmt("{} exceeds size limit ({} bytes)", member, entry.size));
        Bytes bytes = with_context_lazy([&] { return ipa::fmt("extract {}", member); },
                                        [&] { return zip.read(*index, kMaxEntrySize + 1); });
        if (bytes.size() > kMaxEntrySize) bail(ipa::fmt("{} exceeded size limit", member));
        out.emplace(member, std::move(bytes));
    }
    return out;
}

namespace {

void validate_adi(const AdiAssetBundle& bundle) {
    const Bytes* contents[2] = {&bundle.core_adi, &bundle.store_services_core};
    for (size_t i = 0; i < kAdiAssetSpecs.size(); ++i) {
        const AssetSpec& spec = kAdiAssetSpecs[i];
        if (contents[i]->size() != spec.size)
            bail(ipa::fmt("apple ADI asset {} has size {}, expected {}", spec.name,
                             contents[i]->size(), spec.size));
        if (crypto::sha256_hex(*contents[i]) != spec.sha256)
            bail(ipa::fmt("apple ADI asset {} failed integrity verification", spec.name));
    }
}

// `trusted`: validated earlier in this process (see BundleMemo); sizes only.
AdiAssetBundle read_cache(const std::string& directory, bool trusted = false) {
    AdiAssetBundle bundle;
    Bytes* targets[2] = {&bundle.core_adi, &bundle.store_services_core};
    for (size_t i = 0; i < kAdiAssetSpecs.size(); ++i) {
        const AssetSpec& spec = kAdiAssetSpecs[i];
        std::string path = fs::join(directory, spec.name);
        std::optional<fs::Metadata> metadata =
            with_context_lazy([&] { return ipa::fmt("inspect cached ADI asset {}", path); },
                              [&] {
                                  auto meta = fs::metadata(path);
                                  if (!meta) throw Error::io(ipa::fmt("stat {}", path), ENOENT);
                                  return meta;
                              });
        if (metadata->size != spec.size)
            bail(ipa::fmt("cached ADI asset {} has size {}, expected {}", spec.name,
                             metadata->size, spec.size));
        *targets[i] = with_context_lazy([&] { return ipa::fmt("read cached ADI asset {}", path); },
                                        [&] { return fs::read_file(path, kMaxEntrySize); });
        if (trusted && targets[i]->size() != spec.size)
            bail(ipa::fmt("apple ADI asset {} has size {}, expected {}", spec.name,
                             targets[i]->size(), spec.size));
    }
    if (!trusted) validate_adi(bundle);
    return bundle;
}

void write_cache(const std::string& directory, const AdiAssetBundle& bundle) {
    static std::atomic<uint64_t> counter{0};
    with_context_lazy([&] { return ipa::fmt("create ADI asset cache {}", directory); },
                      [&] { fs::create_dir_all(directory); });
    const std::pair<const char*, const Bytes*> files[2] = {
        {"libCoreADI.so", &bundle.core_adi},
        {"libstoreservicescore.so", &bundle.store_services_core}};
    for (const auto& [name, data] : files) {
        std::string path = fs::join(directory, name);
        std::string temporary = ipa::fmt("{}.{}.{}.partial", path, ::getpid(), counter++);
        try {
            fs::write_file(temporary, *data);
        } catch (Error& error) {
            try {
                fs::remove_file(temporary);
            } catch (const Error&) {
            }
            error.context(ipa::fmt("write {}", path));
            throw;
        }
        try {
            fs::rename(temporary, path);
        } catch (Error& error) {
            try {
                fs::remove_file(temporary);
            } catch (const Error&) {
            }
            try {
                if (fs::read_file(path) == *data) continue;
            } catch (const Error&) {
            }
            error.context(ipa::fmt("install {}", path));
            throw;
        }
    }
}

std::mutex g_cache_download;
BundleMemo<AdiAssetBundle> g_memo;

std::shared_ptr<const AdiAssetBundle> load_memoized(const std::string& directory) {
    auto before = stamp_files(directory, kAdiAssetSpecs);
    if (!before) return nullptr;
    bool trusted = false;
    if (auto live = g_memo.lookup(directory, before, trusted)) return live;
    try {
        AdiAssetBundle bundle = read_cache(directory, trusted);
        auto after = stamp_files(directory, kAdiAssetSpecs);
        return g_memo.remember(directory, after == before ? after : std::nullopt,
                               std::move(bundle));
    } catch (const Error& error) {
        if (op::is_cancellation(error)) throw;
        return nullptr;
    }
}

AdiAssetBundle download_pinned() {
    op::check();
    std::map<std::string, Bytes> entries;
    try {
        entries = read_remote_zip_entries(kApkUrl, kMaxEntrySize);
    } catch (const Error& error) {
        if (op::is_cancellation(error)) throw;
        entries = download_full_archive(kApkUrl);
    }
    AdiAssetBundle bundle;
    Bytes* targets[2] = {&bundle.core_adi, &bundle.store_services_core};
    for (size_t i = 0; i < 2; ++i) {
        auto found = entries.find(kMembers[i]);
        if (found == entries.end()) bail(ipa::fmt("Apple ADI archive has no {}", kMembers[i]));
        *targets[i] = std::move(found->second);
    }
    validate_adi(bundle);
    return bundle;
}

}  // namespace
}  // namespace detail

std::string adi_cache_directory() {
    return fs::join(fs::join(fs::join(config().cache_dir, "ipatool"), "adi"),
                    detail::kAdiCacheDirectory);
}

bool adi_cached_present() {
    try {
        std::string directory = adi_cache_directory();
        for (const AssetSpec& spec : kAdiAssetSpecs) {
            auto meta = fs::metadata(fs::join(directory, spec.name));
            if (!meta || meta->size != spec.size) return false;
        }
        return true;
    } catch (const Error&) {
        return false;
    }
}

void AdiAssetBundle::validate() const { detail::validate_adi(*this); }

AdiAssetBundle AdiAssetBundle::load_cached() {
    using namespace detail;
    const std::string directory = adi_cache_directory();
    auto stamps = stamp_files(directory, kAdiAssetSpecs);
    bool trusted = false;
    if (auto live = g_memo.lookup(directory, stamps, trusted)) return *live;
    return read_cache(directory, trusted);
}

std::shared_ptr<const AdiAssetBundle> AdiAssetBundle::load_or_download() {
    using namespace detail;
    op::check();
    const std::string directory = adi_cache_directory();
    if (auto cached = load_memoized(directory)) return cached;
    // Deviation: the Rust code blocked on the mutex; waiting here stays cancellable.
    std::unique_lock download(g_cache_download, std::defer_lock);
    for (;;) {
        op::check();
        if (download.try_lock()) break;
        op::sleep(std::chrono::milliseconds(100));
    }
    if (auto cached = load_memoized(directory)) return cached;
    AdiAssetBundle bundle = download_pinned();
    std::optional<std::vector<FileStamp>> stamps;
    try {
        write_cache(directory, bundle);
        stamps = stamp_files(directory, kAdiAssetSpecs);
    } catch (const Error& error) {
        if (op::is_cancellation(error)) throw;
    }
    return g_memo.remember(directory, std::move(stamps), std::move(bundle));
}

}  // namespace ipa::assets
