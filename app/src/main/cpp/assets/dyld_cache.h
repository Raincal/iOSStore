// Bounds-checked index of a split arm64e dyld shared cache (port of
// ipatool-rs src/dyld_cache.rs).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/bytes.h"
#include "core/io.h"

namespace ipa::assets::detail {

struct SubcacheEntry {
    std::array<uint8_t, 16> uuid{};
    uint64_t vm_offset = 0;
    std::string suffix;
};

struct DyldMapping {
    uint64_t address = 0;
    uint64_t size = 0;
    uint64_t file_offset = 0;
    uint64_t slide_info_offset = 0;
    uint64_t slide_info_size = 0;
};

struct MemberHeader {
    std::array<uint8_t, 16> uuid{};
    uint64_t size = 0;
    std::vector<DyldMapping> mappings;

    static MemberHeader read(RandomAccess& reader);
    const DyldMapping* mapping_for_address(uint64_t address) const;
};

struct MachSegment {
    std::string name;
    uint64_t address = 0;
    uint64_t memory_size = 0;
    uint64_t file_offset = 0;
    uint64_t file_size = 0;
};

struct LoadCommand {
    uint32_t kind = 0;
    size_t offset = 0;
    size_t size = 0;
};

struct ImageLayout {
    std::array<uint8_t, 32> header{};
    Bytes commands;
    std::vector<MachSegment> segments;
    std::vector<uint32_t> command_types;
    std::vector<LoadCommand> load_commands;

    BytesView command_bytes(const LoadCommand& command) const {
        return BytesView(commands).subspan(command.offset, command.size);
    }
    std::optional<BytesView> first_command(uint32_t kind) const;
};

ImageLayout read_image_layout(RandomAccess& reader, uint64_t offset);

class PrimaryIndex {
public:
    static PrimaryIndex read(RandomAccess& reader);
    std::optional<uint64_t> image_address(const std::string& path) const;
    // Split-cache member whose VM offset precedes `address` (mapping still to be checked).
    const SubcacheEntry* candidate_for_address(uint64_t base, uint64_t address) const;

    std::array<uint8_t, 16> uuid{};
    std::vector<SubcacheEntry> subcaches;

private:
    Bytes bytes_;
    size_t images_offset_ = 0;
    size_t images_count_ = 0;
};

}  // namespace ipa::assets::detail
