#include "assets/asset_cache.h"

#include <cerrno>
#include "core/fmt.h"

#include "core/error.h"
#include "core/operation.h"

namespace ipa::assets::detail {
namespace {
constexpr size_t kChunk = 1 << 20;
}

Bytes read_cache_file(const std::string& path, uint64_t expected_size) {
    std::optional<fs::Metadata> metadata = with_context_lazy(
        [&] { return ipa::fmt("inspect cached asset {}", path); },
        [&] {
            auto meta = fs::metadata(path);
            if (!meta) throw Error::io(ipa::fmt("stat {}", path), ENOENT);
            return meta;
        });
    if (metadata->size != expected_size)
        bail(ipa::fmt("cached asset has size {}, expected {}", metadata->size, expected_size));
    Bytes bytes(size_t(expected_size) + 1);
    size_t total = with_context_lazy([&] { return ipa::fmt("read cached asset {}", path); },
                                     [&] {
                                         fs::File file = fs::File::open_read(path);
                                         size_t total = 0;
                                         while (total < bytes.size()) {
                                             op::check();
                                             size_t want = std::min(kChunk, bytes.size() - total);
                                             size_t count = file.read(bytes.data() + total, want);
                                             if (count == 0) break;
                                             total += count;
                                         }
                                         return total;
                                     });
    if (total != expected_size) bail("cached asset changed size while being read");
    bytes.resize(total);
    return bytes;
}

void write_with_checks(fs::File& file, BytesView data) {
    size_t written = 0;
    while (written < data.size()) {
        op::check();
        size_t count = std::min(kChunk, data.size() - written);
        file.write_all(data.data() + written, count);
        written += count;
    }
}

}  // namespace ipa::assets::detail

namespace ipa::assets::detail {

std::optional<std::vector<FileStamp>> stamp_files(const std::string& directory,
                                                  std::span<const AssetSpec> specs) {
    std::vector<FileStamp> stamps;
    stamps.reserve(specs.size());
    try {
        for (const AssetSpec& spec : specs) {
            auto meta = fs::metadata(fs::join(directory, spec.name));
            if (!meta || !meta->is_file() || meta->size != spec.size) return std::nullopt;
            stamps.push_back(FileStamp{meta->dev, meta->ino, meta->size, meta->mtime});
        }
    } catch (const Error&) {
        return std::nullopt;
    }
    return stamps;
}

}  // namespace ipa::assets::detail
