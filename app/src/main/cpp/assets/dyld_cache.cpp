// Port of ipatool-rs src/dyld_cache.rs.

#include "assets/dyld_cache.h"

#include <algorithm>
#include <cstring>
#include "core/fmt.h"

#include "core/error.h"
#include "core/strings.h"

namespace ipa::assets::detail {
namespace {

constexpr size_t kHeaderSize = 568;
constexpr size_t kSubcacheEntrySize = 56;
constexpr size_t kImageInfoSize = 32;
constexpr size_t kMaxSubcaches = 128;
constexpr size_t kMaxImages = 100000;
constexpr uint64_t kMaxPrimarySize = 16 * 1024 * 1024;

BytesView range(BytesView bytes, size_t offset, size_t length) {
    if (offset > SIZE_MAX - length) bail("dyld range overflow");
    if (offset + length > bytes.size()) bail("dyld range is outside the cache");
    return bytes.subspan(offset, length);
}

uint32_t u32_at(BytesView bytes, size_t offset) { return le32(range(bytes, offset, 4).data()); }
uint64_t u64_at(BytesView bytes, size_t offset) { return le64(range(bytes, offset, 8).data()); }

std::string c_string(BytesView bytes) {
    auto end = std::find(bytes.begin(), bytes.end(), 0);
    if (end == bytes.end()) bail("unterminated dyld string");
    std::string text(bytes.begin(), end);
    if (!str::is_valid_utf8(text)) bail("invalid utf-8 sequence in dyld string");
    return text;
}

// header[..16].split(|b| b == 0).next() == "dyld_v1  arm64e"
bool is_arm64e_magic(BytesView header) {
    BytesView magic = header.subspan(0, 16);
    auto end = std::find(magic.begin(), magic.end(), 0);
    static constexpr char kExpected[] = "dyld_v1  arm64e";
    size_t length = size_t(end - magic.begin());
    return length == sizeof(kExpected) - 1 && std::memcmp(magic.data(), kExpected, length) == 0;
}

}  // namespace

std::optional<BytesView> ImageLayout::first_command(uint32_t kind) const {
    for (const auto& command : load_commands)
        if (command.kind == kind) return command_bytes(command);
    return std::nullopt;
}

ImageLayout read_image_layout(RandomAccess& reader, uint64_t offset) {
    const uint64_t size = reader.size();
    if (offset > UINT64_MAX - 32 || offset + 32 > size)
        bail("dyld image header is outside its cache member");
    ImageLayout layout;
    reader.read_exact_at(offset, layout.header.data(), 32);
    BytesView header(layout.header);
    if (u32_at(header, 0) != 0xfeedfacf) bail("dyld image is not a 64-bit Mach-O");
    const size_t command_count = u32_at(header, 16);
    const size_t command_size = u32_at(header, 20);
    if (command_size > (16u << 20) || offset + 32 + command_size > size)
        bail("dyld image has invalid load commands");
    layout.commands = reader.read_bytes_at(offset + 32, command_size);
    BytesView commands(layout.commands);
    size_t cursor = 0;
    layout.command_types.reserve(command_count);
    layout.load_commands.reserve(command_count);
    for (size_t i = 0; i < command_count; ++i) {
        uint32_t command = u32_at(commands, cursor);
        layout.command_types.push_back(command);
        size_t length = u32_at(commands, cursor + 4);
        if (length < 8 || cursor > SIZE_MAX - length || cursor + length > command_size)
            bail("dyld image has invalid load command size");
        layout.load_commands.push_back(LoadCommand{command, cursor, length});
        if (command == 0x19) {
            BytesView segment = range(commands, cursor, 72);
            BytesView name = segment.subspan(8, 16);
            size_t end = size_t(std::find(name.begin(), name.end(), 0) - name.begin());
            std::string segment_name(name.begin(), name.begin() + end);
            if (!str::is_valid_utf8(segment_name)) bail("invalid utf-8 sequence in segment name");
            layout.segments.push_back(MachSegment{std::move(segment_name), u64_at(segment, 24),
                                                  u64_at(segment, 32), u64_at(segment, 40),
                                                  u64_at(segment, 48)});
        }
        cursor += length;
    }
    if (layout.segments.empty()) bail("dyld image has no segments");
    return layout;
}

MemberHeader MemberHeader::read(RandomAccess& reader) {
    const uint64_t size = reader.size();
    if (size < kHeaderSize) bail("dyld cache member is too small");
    Bytes header = reader.read_bytes_at(0, kHeaderSize);
    if (!is_arm64e_magic(header)) bail("unsupported dyld cache member format");
    const uint64_t offset = u32_at(header, 312);
    const size_t count = u32_at(header, 316);
    if (count == 0 || count > 64 || offset + count * 56 > size)
        bail("dyld cache member has invalid mappings");
    Bytes table = reader.read_bytes_at(offset, count * 56);
    MemberHeader member;
    member.size = size;
    for (size_t i = 0; i < count; ++i) {
        BytesView record = BytesView(table).subspan(i * 56, 56);
        DyldMapping mapping{u64_at(record, 0), u64_at(record, 8), u64_at(record, 16),
                            u64_at(record, 24), u64_at(record, 32)};
        bool invalid = mapping.size == 0 || mapping.address > UINT64_MAX - mapping.size ||
                       mapping.file_offset > UINT64_MAX - mapping.size ||
                       mapping.file_offset + mapping.size > size ||
                       (mapping.slide_info_size != 0 &&
                        (mapping.slide_info_offset > UINT64_MAX - mapping.slide_info_size ||
                         mapping.slide_info_offset + mapping.slide_info_size > size));
        if (invalid) bail("dyld cache member contains an invalid mapping");
        member.mappings.push_back(mapping);
    }
    std::copy(header.begin() + 88, header.begin() + 104, member.uuid.begin());
    return member;
}

const DyldMapping* MemberHeader::mapping_for_address(uint64_t address) const {
    for (const auto& mapping : mappings)
        if (mapping.address <= address && address < mapping.address + mapping.size) return &mapping;
    return nullptr;
}

PrimaryIndex PrimaryIndex::read(RandomAccess& reader) {
    const uint64_t size = reader.size();
    if (size < kHeaderSize || size > kMaxPrimarySize)
        bail(ipa::fmt("dyld primary cache has invalid size {}", size));
    PrimaryIndex index;
    index.bytes_ = reader.read_bytes_at(0, size_t(size));
    BytesView bytes(index.bytes_);
    if (!is_arm64e_magic(bytes)) bail("unsupported dyld shared-cache format");
    const size_t subcache_offset = u32_at(bytes, 392);
    const size_t subcache_count = u32_at(bytes, 396);
    if (subcache_count > kMaxSubcaches) bail("dyld subcache count exceeds limit");
    BytesView table = range(bytes, subcache_offset, subcache_count * kSubcacheEntrySize);
    for (size_t i = 0; i < subcache_count; ++i) {
        BytesView entry = table.subspan(i * kSubcacheEntrySize, kSubcacheEntrySize);
        std::string suffix = c_string(entry.subspan(24, 32));
        if (suffix.empty() || suffix.find_first_of("/\\") != std::string::npos)
            bail("invalid dyld subcache suffix");
        SubcacheEntry subcache;
        std::copy(entry.begin(), entry.begin() + 16, subcache.uuid.begin());
        subcache.vm_offset = u64_at(entry, 16);
        subcache.suffix = std::move(suffix);
        index.subcaches.push_back(std::move(subcache));
    }
    index.images_offset_ = u32_at(bytes, 448);
    index.images_count_ = u32_at(bytes, 452);
    if (index.images_count_ == 0 || index.images_count_ > kMaxImages)
        bail("dyld image count is invalid");
    range(bytes, index.images_offset_, index.images_count_ * kImageInfoSize);
    std::copy(bytes.begin() + 88, bytes.begin() + 104, index.uuid.begin());
    return index;
}

std::optional<uint64_t> PrimaryIndex::image_address(const std::string& path) const {
    BytesView bytes(bytes_);
    BytesView table = range(bytes, images_offset_, images_count_ * kImageInfoSize);
    for (size_t i = 0; i < images_count_; ++i) {
        BytesView image = table.subspan(i * kImageInfoSize, kImageInfoSize);
        size_t path_offset = u32_at(image, 24);
        size_t length = std::min<size_t>(4096, bytes.size() - std::min(path_offset, bytes.size()));
        BytesView slice = range(bytes, path_offset, length);
        const void* nul = std::memchr(slice.data(), 0, slice.size());
        size_t str_len = nul ? size_t(static_cast<const uint8_t*>(nul) - slice.data()) : slice.size();
        std::string_view name(reinterpret_cast<const char*>(slice.data()), str_len);
        if (name == path) return u64_at(image, 0);
    }
    return std::nullopt;
}

const SubcacheEntry* PrimaryIndex::candidate_for_address(uint64_t base, uint64_t address) const {
    if (address < base) return nullptr;
    const uint64_t relative = address - base;
    const SubcacheEntry* best = nullptr;
    for (const auto& entry : subcaches) {
        // max_by_key keeps the last maximum.
        if (entry.vm_offset <= relative && (!best || entry.vm_offset >= best->vm_offset))
            best = &entry;
    }
    return best;
}

}  // namespace ipa::assets::detail
