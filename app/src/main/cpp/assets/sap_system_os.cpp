// Port of ipatool-rs src/sap_system_os.rs.

#include "assets/sap_system_os.h"

#include "core/fmt.h"

#include "core/error.h"
#include "core/operation.h"

namespace ipa::assets::detail {

SystemOsCache SystemOsCache::open(const PinnedRestore& restore) {
    std::shared_ptr<AeaReader> image = with_context("open pinned SystemOS AEA image", [&] {
        return AeaReader::open(restore.remote, restore.system_os);
    });
    if (image->size() != kSystemOsImageSize)
        bail("SystemOS image size does not match the pinned restore");
    return open_image(std::move(image));
}

SystemOsCache SystemOsCache::open_image(std::shared_ptr<RandomAccess> shared) {
    ApfsVolume volume =
        with_context("mount SystemOS APFS volume", [&] { return ApfsVolume::open(shared); });
    CacheMember primary = open_raw_member(volume, shared, "");
    PrimaryIndex index =
        with_context("index dyld primary cache", [&] { return PrimaryIndex::read(*primary.reader); });
    if (primary.header.mappings.empty()) bail("dyld cache member has invalid mappings");
    SystemOsCache cache(std::move(shared), std::move(volume));
    cache.index = std::move(index);
    cache.base_address = primary.header.mappings[0].address;
    cache.members_.emplace("", std::move(primary));
    return cache;
}

CacheMember SystemOsCache::open_raw_member(ApfsVolume& volume,
                                           const std::shared_ptr<RandomAccess>& shared,
                                           const std::string& suffix) {
    if (suffix.find_first_of("/\\") != std::string::npos) bail("invalid dyld cache suffix");
    const std::string path = kArm64eCachePath + suffix;
    ApfsFileStat stat =
        with_context_lazy([&] { return "inspect " + path; }, [&] { return volume.stat(path); });
    if (!stat.compression || stat.compression->compression_type != 14)
        bail(path + " is not LZBITMAP compressed");
    auto [extents, source_size] = volume.xattr_stream_info(path, kResourceForkXattr);
    auto fork = std::make_shared<ApfsForkReader>(shared, volume.volume_info().block_size, extents,
                                                 source_size);
    auto reader = with_context_lazy(
        [&] { return "open compressed dyld member " + suffix; },
        [&] { return std::make_shared<LzBitmapForkReader>(fork, stat.size); });
    MemberHeader header = with_context_lazy([&] { return "parse dyld member " + suffix; },
                                            [&] { return MemberHeader::read(*reader); });
    return CacheMember{std::move(reader), std::move(header)};
}

CacheMember SystemOsCache::open_member(const std::string& suffix) {
    std::array<uint8_t, 16> expected = index.uuid;
    if (!suffix.empty()) {
        const SubcacheEntry* entry = nullptr;
        for (const auto& candidate : index.subcaches)
            if (candidate.suffix == suffix) {
                entry = &candidate;
                break;
            }
        if (!entry) bail("unknown dyld subcache " + suffix);
        expected = entry->uuid;
    }
    CacheMember member = open_raw_member(volume_, shared_, suffix);
    if (member.header.uuid != expected)
        bail(ipa::fmt("dyld subcache {} UUID differs from the primary index", suffix));
    return member;
}

std::string SystemOsCache::member_suffix_for_address(uint64_t address) const {
    if (auto primary = members_.find(""); primary != members_.end() &&
                                          primary->second.header.mapping_for_address(address))
        return "";
    const SubcacheEntry* entry = index.candidate_for_address(base_address, address);
    if (!entry) bail("dyld address is outside indexed subcaches");
    return entry->suffix;
}

CacheMember& SystemOsCache::cached_member(const std::string& suffix) {
    auto found = members_.find(suffix);
    if (found == members_.end()) found = members_.emplace(suffix, open_member(suffix)).first;
    return found->second;
}

void SystemOsCache::read_vm_region(uint64_t address, MutableBytesView output) {
    size_t written = 0;
    while (written < output.size()) {
        op::check();
        std::string suffix = member_suffix_for_address(address);
        CacheMember& member = cached_member(suffix);
        const DyldMapping* mapping = member.header.mapping_for_address(address);
        if (!mapping)
            bail(ipa::fmt("dyld member {} does not map address {:#x}", suffix, address));
        const size_t count = size_t(
            std::min<uint64_t>(output.size() - written, mapping->address + mapping->size - address));
        const uint64_t file_offset = mapping->file_offset + address - mapping->address;
        member.reader->read_exact_at(file_offset, output.data() + written, count);
        written += count;
        if (address > UINT64_MAX - count) bail("dyld VM address overflow");
        address += count;
    }
}

void SystemOsCache::read_member_at(const std::string& suffix, uint64_t offset,
                                   MutableBytesView output) {
    CacheMember& member = cached_member(suffix);
    if (offset > UINT64_MAX - output.size() || offset + output.size() > member.header.size)
        bail(ipa::fmt("dyld member {} read exceeds its file", suffix));
    member.reader->read_exact_at(offset, output.data(), output.size());
}

std::pair<uint64_t, ImageLayout> SystemOsCache::image_layout(const std::string& path) {
    std::optional<uint64_t> address = index.image_address(path);
    if (!address) bail(path + " is absent from the dyld cache");
    std::string suffix = member_suffix_for_address(*address);
    CacheMember& member = cached_member(suffix);
    const DyldMapping* mapping = member.header.mapping_for_address(*address);
    if (!mapping) bail("dyld image header address is not mapped");
    const uint64_t offset = mapping->file_offset + *address - mapping->address;
    return {*address, read_image_layout(*member.reader, offset)};
}

std::pair<std::string, DyldMapping> SystemOsCache::mapping_for_address(uint64_t address) {
    std::string suffix = member_suffix_for_address(address);
    CacheMember& member = cached_member(suffix);
    const DyldMapping* mapping = member.header.mapping_for_address(address);
    if (!mapping) bail(ipa::fmt("dyld address {:#x} is not mapped", address));
    return {suffix, *mapping};
}

}  // namespace ipa::assets::detail
