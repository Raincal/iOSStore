// Authenticated access to the pinned split dyld cache in SystemOS (port of
// ipatool-rs src/sap_system_os.rs).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>

#include "assets/apfs.h"
#include "assets/decmpfs.h"
#include "assets/dyld_cache.h"
#include "assets/sap_aea.h"
#include "assets/sap_archive.h"

namespace ipa::assets::detail {

inline constexpr uint64_t kSystemOsImageSize = 2879389696ULL;
inline constexpr const char* kArm64eCachePath = "/System/Library/dyld/dyld_shared_cache_arm64e";

struct CacheMember {
    std::shared_ptr<LzBitmapForkReader> reader;
    MemberHeader header;
};

class SystemOsCache {
public:
    static SystemOsCache open(const PinnedRestore& restore);
    // Over an already-decrypted SystemOS image (tests / reuse).
    static SystemOsCache open_image(std::shared_ptr<RandomAccess> image);

    CacheMember open_member(const std::string& suffix);
    std::string member_suffix_for_address(uint64_t address) const;
    // Reads across mapped split-cache files by preferred VM address.
    void read_vm_region(uint64_t address, MutableBytesView output);
    // Reads bytes by offset within one named split-cache member.
    void read_member_at(const std::string& suffix, uint64_t offset, MutableBytesView output);
    std::pair<uint64_t, ImageLayout> image_layout(const std::string& path);
    std::pair<std::string, DyldMapping> mapping_for_address(uint64_t address);

    PrimaryIndex index;
    uint64_t base_address = 0;

private:
    SystemOsCache(std::shared_ptr<RandomAccess> shared, ApfsVolume volume)
        : shared_(std::move(shared)), volume_(std::move(volume)) {}
    static CacheMember open_raw_member(ApfsVolume& volume,
                                       const std::shared_ptr<RandomAccess>& shared,
                                       const std::string& suffix);
    CacheMember& cached_member(const std::string& suffix);

    std::shared_ptr<RandomAccess> shared_;
    ApfsVolume volume_;
    std::map<std::string, CacheMember> members_;
};

}  // namespace ipa::assets::detail
