#include "sap/machimage.h"

#include <algorithm>
#include "core/fmt.h"
#include <unordered_map>

#include "core/error.h"
#include "emu/unicorn_engine.h"
#include "sap/arm64_compat.h"

namespace ipa::sap {
namespace {

constexpr uint64_t kPageSize = 4096;
constexpr uint64_t kMaxImageSpan = uint64_t(1) << 30;
constexpr uint32_t kArm64Cpu = 0x0100'000c;
constexpr uint32_t kArm64eSubtype = 2;
constexpr uint32_t kMach64Magic = 0xfeed'facf;
constexpr uint32_t kSegment64Command = 0x19;
constexpr uint32_t kChainedFixupsCommand = 0x8000'0034;
constexpr uint32_t kPureInstructions = 0x8000'0000;
constexpr uint32_t kSomeInstructions = 0x400;
// Segment bytes are streamed into guest memory through a bounded buffer.
constexpr size_t kLoadChunk = size_t(4) << 20;

uint32_t read_le_u32(BytesView data, uint64_t offset) {
    if (offset > data.size() || data.size() - offset < 4) bail("truncated Mach-O");
    return le32(data.data() + offset);
}

uint64_t read_le_u64(BytesView data, uint64_t offset) {
    if (offset > data.size() || data.size() - offset < 8) bail("truncated Mach-O");
    return le64(data.data() + offset);
}

uint32_t read_be_u32(BytesView data, uint64_t offset) {
    if (offset > data.size() || data.size() - offset < 4) bail("truncated Mach-O");
    return be32(data.data() + offset);
}

uint32_t read_fat_u32(BytesView data, uint64_t offset, bool little) {
    return little ? read_le_u32(data, offset) : read_be_u32(data, offset);
}

uint64_t read_fat_u64(BytesView data, uint64_t offset, bool little) {
    if (offset > data.size() || data.size() - offset < 8) bail("truncated fat Mach-O");
    return little ? le64(data.data() + offset) : be64(data.data() + offset);
}

std::string read_name(BytesView data, uint64_t offset) {
    if (offset > data.size() || data.size() - offset < 16) bail("truncated Mach-O name");
    const char* bytes = reinterpret_cast<const char*>(data.data() + offset);
    size_t end = 0;
    while (end < 16 && bytes[end] != 0) ++end;
    return std::string(bytes, end);
}

BytesView arm64_slice(BytesView input) {
    uint32_t magic = read_be_u32(input, 0);
    size_t arch_size;
    bool is_64;
    bool little;
    switch (magic) {
        case 0xcafe'babe: arch_size = 20, is_64 = false, little = false; break;
        case 0xcafe'babf: arch_size = 32, is_64 = true, little = false; break;
        case 0xbeba'feca: arch_size = 20, is_64 = false, little = true; break;
        case 0xbfba'feca: arch_size = 32, is_64 = true, little = true; break;
        default: return input;
    }
    size_t count = read_fat_u32(input, 4, little);
    size_t table_bytes;
    if (__builtin_mul_overflow(count, arch_size, &table_bytes)) bail("fat Mach-O table overflows");
    size_t table_end;
    if (__builtin_add_overflow(size_t(8), table_bytes, &table_end)) bail("fat Mach-O table overflows");
    if (table_end > input.size()) bail("fat Mach-O table exceeds input");
    for (size_t index = 0; index < count; ++index) {
        size_t offset = 8 + index * arch_size;
        uint32_t cpu = read_fat_u32(input, offset, little);
        uint32_t subtype = read_fat_u32(input, offset + 4, little);
        if (cpu != kArm64Cpu || (subtype & 0x00ff'ffff) != kArm64eSubtype) continue;
        uint64_t start;
        uint64_t size;
        if (is_64) {
            start = read_fat_u64(input, offset + 8, little);
            size = read_fat_u64(input, offset + 16, little);
        } else {
            start = read_fat_u32(input, offset + 8, little);
            size = read_fat_u32(input, offset + 12, little);
        }
        uint64_t end;
        if (__builtin_add_overflow(start, size, &end)) bail("arm64e slice range overflows");
        if (end > input.size()) bail("arm64e slice exceeds input size");
        return input.subspan(size_t(start), size_t(size));
    }
    bail("universal binary has no arm64e slice");
}

void validate_instruction_section(size_t data_size, uint64_t offset, uint64_t size) {
    uint64_t end;
    if (__builtin_add_overflow(offset, size, &end)) bail("instruction section range overflows");
    if (offset > data_size || end > data_size) bail("instruction section exceeds image");
}

bool checked_add_signed(uint64_t value, int64_t addend, uint64_t& out) {
    if (addend >= 0) return !__builtin_add_overflow(value, uint64_t(addend), &out);
    uint64_t magnitude = uint64_t(0) - uint64_t(addend);
    if (magnitude > value) return false;
    out = value - magnitude;
    return true;
}

}  // namespace

// --- EngineMemory -------------------------------------------------------------------

void EngineMemory::map(uint64_t address, uint64_t size) {
    if (size > SIZE_MAX) bail("out of range integral type conversion attempted");
    engine_.mem_map(address, size_t(size));
}

void EngineMemory::write(uint64_t address, BytesView bytes) { engine_.mem_write(address, bytes); }

// --- Image ----------------------------------------------------------------------------

Image Image::open(std::string name, BytesView input) {
    Image image;
    image.name_ = std::move(name);
    const std::string& label = image.name_;
    BytesView data = arm64_slice(input);
    if (read_le_u32(data, 0) != kMach64Magic) bailf("open {}: expected 64-bit Mach-O", label);
    if (read_le_u32(data, 4) != kArm64Cpu) bailf("open {}: expected arm64 Mach-O", label);
    size_t command_count = read_le_u32(data, 16);
    size_t commands_size = read_le_u32(data, 20);
    size_t commands_end = 32 + commands_size;
    if (commands_end > data.size()) bailf("open {}: load commands exceed image", label);
    bool has_chained = false;
    uint32_t chained_offset = 0;
    uint32_t chained_size = 0;
    size_t command_offset = 32;
    for (size_t index = 0; index < command_count; ++index) {
        uint32_t command = read_le_u32(data, command_offset);
        size_t size = read_le_u32(data, command_offset + 4);
        size_t command_end = command_offset + size;
        if (size < 8 || command_end > commands_end) bailf("open {}: invalid Mach-O load command", label);
        if (command == kSegment64Command) {
            if (size < 72) bailf("open {}: truncated segment command", label);
            Segment segment;
            segment.name = read_name(data, command_offset + 8);
            segment.address = read_le_u64(data, command_offset + 24);
            segment.size = read_le_u64(data, command_offset + 32);
            segment.file_offset = read_le_u64(data, command_offset + 40);
            segment.file_size = read_le_u64(data, command_offset + 48);
            size_t section_count = read_le_u32(data, command_offset + 64);
            size_t required;
            if (__builtin_mul_overflow(section_count, size_t(80), &required) ||
                __builtin_add_overflow(required, size_t(72), &required)) {
                bail("Mach-O section table overflows");
            }
            if (required > size) bailf("open {}: segment section table exceeds command", label);
            for (size_t section = 0; section < section_count; ++section) {
                size_t start = command_offset + 72 + section * 80;
                uint64_t section_address = read_le_u64(data, start + 32);
                uint64_t section_size = read_le_u64(data, start + 40);
                uint64_t offset = read_le_u32(data, start + 48);
                uint32_t flags = read_le_u32(data, start + 64);
                if ((flags & (kPureInstructions | kSomeInstructions)) != 0) {
                    with_context_lazy([&] { return ipa::fmt("prepare {} instruction section", label); },
                                      [&] { validate_instruction_section(data.size(), offset, section_size); });
                    uint64_t end;
                    if (__builtin_add_overflow(section_address, section_size, &end))
                        bail("instruction address overflows");
                    image.code_ranges_.emplace_back(section_address, end);
                    image.code_sections_.push_back({section_address, offset, section_size});
                }
            }
            image.segments_.push_back(std::move(segment));
        } else if (command == kChainedFixupsCommand) {
            if (size < 16) bailf("open {}: truncated chained-fixups command", label);
            has_chained = true;
            chained_offset = read_le_u32(data, command_offset + 8);
            chained_size = read_le_u32(data, command_offset + 12);
        }
        command_offset = command_end;
    }
    for (const auto& segment : image.segments_) {
        if (segment.name == "__TEXT") {
            image.base_ = segment.address;
            break;
        }
    }
    detail::validate_segments(label, data.size(), image.segments_);
    image.source_ = data;
    if (has_chained) {
        // Chained fixups live in data segments, never in the instruction
        // sections rewritten above, so the original bytes are equivalent.
        image.fixups_ = with_context_lazy([&] { return ipa::fmt("parse {} chained fixups", label); },
                                          [&] { return machfixups::parse(data, chained_offset, chained_size); });
    }
    return image;
}

Image Image::open_preserving_instructions(std::string name, BytesView input,
                                          std::span<const uint64_t> addresses) {
    Image image = open(std::move(name), input);
    for (uint64_t address : addresses) {
        const CodeSection* found = nullptr;
        for (const auto& section : image.code_sections_) {
            uint64_t end;
            uint64_t limit;
            if (__builtin_add_overflow(section.address, section.size, &limit)) limit = UINT64_MAX;
            if (address >= section.address && !__builtin_add_overflow(address, uint64_t(4), &end) &&
                end <= limit && (address - section.address) % 4 == 0) {
                found = &section;
                break;
            }
        }
        if (!found) bailf("preserved instruction {:#x} is outside text", address);
        uint64_t offset;
        if (__builtin_add_overflow(found->offset, address - found->address, &offset))
            bail("preserved instruction offset overflow");
        uint64_t end;
        if (__builtin_add_overflow(offset, uint64_t(4), &end)) bail("preserved instruction overflow");
        if (end > image.source_.size()) bail("preserved instruction exceeds original image");
        auto position = std::lower_bound(image.preserved_offsets_.begin(), image.preserved_offsets_.end(), offset);
        if (position == image.preserved_offsets_.end() || *position != offset)
            image.preserved_offsets_.insert(position, offset);
    }
    return image;
}

void Image::apply_instruction_rewrite(uint64_t offset, MutableBytesView out) const {
    const uint64_t length = out.size();
    const uint64_t limit = offset + length;
    for (const auto& section : code_sections_) {
        const uint64_t words = section.size / 4;
        if (words == 0 || limit <= section.offset) continue;
        uint64_t first = offset > section.offset ? (offset - section.offset) / 4 : 0;
        uint64_t last = (limit - section.offset + 3) / 4;
        if (last > words) last = words;
        for (uint64_t k = first; k < last; ++k) {
            const uint64_t word_offset = section.offset + 4 * k;
            const uint32_t original = le32(source_.data() + word_offset);
            const uint32_t prepared = without_pointer_authentication(original);
            if (prepared == original) continue;
            if (!preserved_offsets_.empty() &&
                std::binary_search(preserved_offsets_.begin(), preserved_offsets_.end(), word_offset)) {
                continue;
            }
            if (word_offset >= offset && word_offset + 4 <= limit) {
                store_le32(out.data() + (word_offset - offset), prepared);
                continue;
            }
            uint8_t bytes[4];
            store_le32(bytes, prepared);
            for (uint64_t b = 0; b < 4; ++b) {
                uint64_t position = word_offset + b;
                if (position >= offset && position < limit) out[position - offset] = bytes[b];
            }
        }
    }
}

void Image::apply_patches(uint64_t offset, MutableBytesView out) const {
    if (patches_.empty()) return;
    const uint64_t limit = offset + out.size();
    const uint64_t from = offset >= 7 ? offset - 7 : 0;
    auto it = std::lower_bound(patches_.begin(), patches_.end(), from,
                               [](const auto& patch, uint64_t value) { return patch.first < value; });
    for (; it != patches_.end() && it->first < limit; ++it) {
        const uint64_t patch_offset = it->first;
        if (patch_offset + 8 <= offset) continue;
        if (patch_offset >= offset && patch_offset + 8 <= limit) {
            store_le64(out.data() + (patch_offset - offset), it->second);
            continue;
        }
        uint8_t bytes[8];
        store_le64(bytes, it->second);
        for (uint64_t b = 0; b < 8; ++b) {
            uint64_t position = patch_offset + b;
            if (position >= offset && position < limit) out[position - offset] = bytes[b];
        }
    }
}

void Image::read_prepared(uint64_t offset, MutableBytesView out) const {
    if (offset > source_.size() || source_.size() - offset < out.size()) bail("prepared image range exceeds image");
    if (!out.empty()) std::memcpy(out.data(), source_.data() + offset, out.size());
    apply_instruction_rewrite(offset, out);
    apply_patches(offset, out);
}

std::vector<std::pair<uint64_t, uint32_t>> Image::compatibility_sites() const {
    std::vector<std::pair<uint64_t, uint32_t>> sites;
    Bytes buffer;
    for (const auto& section : code_sections_) {
        const uint64_t words = section.size / 4;
        if (section.offset > source_.size() || section.size > source_.size() - section.offset)
            bail("code section exceeds image");
        for (uint64_t word = 0; word < words;) {
            uint64_t count = std::min<uint64_t>(words - word, kLoadChunk / 4);
            buffer.resize(size_t(count * 4));
            read_prepared(section.offset + word * 4, buffer);
            for (uint64_t index = 0; index < count; ++index) {
                uint32_t opcode = le32(buffer.data() + index * 4);
                if (needs_compat_hook(opcode)) {
                    uint64_t location;
                    if (__builtin_add_overflow(section.address, (word + index) * 4, &location))
                        bail("compatibility instruction address overflow");
                    sites.emplace_back(location, opcode);
                }
            }
            word += count;
        }
    }
    return sites;
}

namespace {

struct SymbolTable {
    BytesView symbols;
    BytesView strings;
};

SymbolTable symbol_table(const std::string& name, BytesView data) {
    size_t commands_size = read_le_u32(data, 20);
    size_t count = read_le_u32(data, 16);
    size_t commands_end = 32 + commands_size;
    size_t cursor = 32;
    bool found = false;
    size_t symbol_offset = 0, symbol_count = 0, string_offset = 0, string_size = 0;
    for (size_t index = 0; index < count; ++index) {
        uint32_t kind = read_le_u32(data, cursor);
        size_t size = read_le_u32(data, cursor + 4);
        if (size < 8 || cursor + size > commands_end) bailf("{} has invalid Mach-O load commands", name);
        if (kind == 2) {
            if (size < 24) bailf("{} has truncated symbol table command", name);
            symbol_offset = read_le_u32(data, cursor + 8);
            symbol_count = read_le_u32(data, cursor + 12);
            string_offset = read_le_u32(data, cursor + 16);
            string_size = read_le_u32(data, cursor + 20);
            found = true;
        }
        cursor += size;
    }
    if (!found) bailf("{} has no Mach-O symbol table", name);
    if (symbol_count > (size_t(4) << 20)) bailf("{} has too many symbols", name);
    size_t symbols_end = symbol_offset + symbol_count * 16;
    size_t strings_end = string_offset + string_size;
    if (symbols_end > data.size()) bail("symbol table exceeds image");
    if (strings_end > data.size()) bail("symbol strings exceed image");
    return {data.subspan(symbol_offset, symbol_count * 16), data.subspan(string_offset, string_size)};
}

bool equal_ignore_ascii_case(const uint8_t* a, size_t size, std::string_view b) {
    if (size != b.size()) return false;
    for (size_t i = 0; i < size; ++i) {
        uint8_t x = a[i];
        uint8_t y = uint8_t(b[i]);
        if (x >= 'A' && x <= 'Z') x = uint8_t(x + 32);
        if (y >= 'A' && y <= 'Z') y = uint8_t(y + 32);
        if (x != y) return false;
    }
    return true;
}

}  // namespace

uint64_t Image::export_address(std::string_view symbol, uint64_t load_base) const {
    // The symbol table is in __LINKEDIT, which preparation never rewrites.
    SymbolTable table = symbol_table(name_, source_);
    const size_t count = table.symbols.size() / 16;
    for (size_t index = 0; index < count; ++index) {
        const uint8_t* entry = table.symbols.data() + index * 16;
        size_t name_offset = le32(entry);
        if (name_offset > table.strings.size()) continue;
        const uint8_t* tail = table.strings.data() + name_offset;
        const void* nul = std::memchr(tail, 0, table.strings.size() - name_offset);
        if (!nul) continue;
        size_t end = size_t(static_cast<const uint8_t*>(nul) - tail);
        if (!equal_ignore_ascii_case(tail, end, symbol)) continue;
        uint64_t address = le64(entry + 8);
        if (address < base_) bailf("symbol {} precedes {} base", symbol, name_);
        uint64_t result;
        if (__builtin_add_overflow(load_base, address - base_, &result)) bail("export address overflow");
        return result;
    }
    bailf("symbol {} was not found in {}", symbol, name_);
}

void Image::relocate(uint64_t load_base, const SymbolResolver& resolve) {
    if (prepared_) bailf("{} is already prepared", name_);
    std::vector<std::pair<uint64_t, uint64_t>> patches;
    patches.reserve(fixups_.fixups.size());
    for (const auto& fixup : fixups_.fixups) {
        uint64_t end;
        bool in_segment = false;
        if (!__builtin_add_overflow(fixup.file_offset, uint64_t(8), &end) && end <= source_.size()) {
            for (const auto& segment : segments_) {
                uint64_t limit;
                if (fixup.file_offset >= segment.file_offset &&
                    !__builtin_add_overflow(segment.file_offset, segment.file_size, &limit) && end <= limit) {
                    in_segment = true;
                    break;
                }
            }
        }
        if (!in_segment)
            bailf("chained fixup at {:#x} exceeds a file-backed segment of {}", fixup.file_offset, name_);
        uint64_t value;
        if (!fixup.bind) {
            if (__builtin_add_overflow(load_base, fixup.target, &value))
                bail("chained rebase address overflows");
        } else {
            const std::string& symbol = fixups_.name(fixup);
            uint64_t address = with_context_lazy(
                [&] { return ipa::fmt("resolve {} for {}", symbol, name_); }, [&] { return resolve(symbol); });
            if (!checked_add_signed(address, fixup.addend, value))
                bailf("chained addend overflows for {}", symbol);
        }
        patches.emplace_back(fixup.file_offset, value);
    }
    std::stable_sort(patches.begin(), patches.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    patches_ = std::move(patches);
    prepared_ = true;
    loaded_base_ = load_base;
}

void Image::prepare_prelinked(std::span<const std::pair<uint64_t, std::string>> external,
                              const SymbolResolver& resolve) {
    if (prepared_) bailf("{} is already prepared", name_);
    std::unordered_map<uint64_t, uint64_t> replacements;
    for (const auto& [address, symbol] : external) replacements.insert_or_assign(address, resolve(symbol));
    std::vector<std::pair<uint64_t, uint64_t>> patches;
    Bytes buffer;
    for (const auto& segment : segments_) {
        if (segment.name == "__TEXT" || segment.name == "__LINKEDIT" || segment.file_size < 8) continue;
        uint64_t offset = segment.file_offset;
        if (segment.address % 8 != 0) offset += 8 - segment.address % 8;
        const uint64_t end = segment.file_offset + segment.file_size;
        // Scan 8-byte words in bounded windows of prepared bytes.
        while (offset + 8 <= end) {
            uint64_t words = std::min<uint64_t>((end - offset) / 8, kLoadChunk / 8);
            buffer.resize(size_t(words * 8));
            read_prepared(offset, buffer);
            for (uint64_t index = 0; index < words; ++index) {
                uint64_t current = le64(buffer.data() + index * 8);
                auto found = replacements.find(current);
                if (found != replacements.end()) patches.emplace_back(offset + index * 8, found->second);
            }
            offset += words * 8;
        }
    }
    std::stable_sort(patches.begin(), patches.end(),
                     [](const auto& a, const auto& b) { return a.first < b.first; });
    patches_ = std::move(patches);
    prepared_ = true;
    loaded_base_ = base_;
}

std::vector<MemoryRegion> Image::mapped_regions() const {
    const uint64_t loaded_base = prepared_ ? loaded_base_ : base_;
    std::vector<std::pair<uint64_t, uint64_t>> ranges;
    for (const auto& segment : segments_) {
        if (segment.name == "__PAGEZERO" || segment.size == 0) continue;
        if (segment.address < base_) bailf("segment {} precedes image base", segment.name);
        uint64_t address;
        if (__builtin_add_overflow(loaded_base, segment.address - base_, &address))
            bail("segment relocated address overflows");
        uint64_t end;
        if (__builtin_add_overflow(address, segment.size, &end)) bail("segment address range overflows");
        uint64_t aligned_end;
        if (__builtin_add_overflow(end, kPageSize - 1, &aligned_end)) bail("segment mapped range overflows");
        aligned_end &= ~(kPageSize - 1);
        ranges.emplace_back(address & ~(kPageSize - 1), aligned_end);
    }
    if (ranges.empty()) bailf("{} has no loadable segments", name_);
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<uint64_t, uint64_t>> merged;
    for (const auto& [start, end] : ranges) {
        if (!merged.empty() && start <= merged.back().second) {
            merged.back().second = std::max(merged.back().second, end);
            continue;
        }
        merged.emplace_back(start, end);
    }
    uint64_t mapped = 0;
    std::vector<MemoryRegion> regions;
    regions.reserve(merged.size());
    for (const auto& [start, end] : merged) {
        uint64_t size = end - start;
        if (__builtin_add_overflow(mapped, size, &mapped)) bail("mapped image size overflows");
        if (mapped > kMaxImageSpan) bailf("mapped segments make {} too large", name_);
        regions.push_back({start, size});
    }
    return regions;
}

void Image::load(Memory& memory) const {
    if (!prepared_) bailf("{} must be prepared before loading", name_);
    const uint64_t loaded_base = loaded_base_;
    for (const auto& region : mapped_regions()) {
        with_context_lazy([&] { return ipa::fmt("map {}", name_); },
                          [&] { memory.map(region.address, region.size); });
    }
    Bytes buffer;
    for (const auto& segment : segments_) {
        if (segment.name == "__PAGEZERO" || segment.file_size == 0) continue;
        uint64_t address;
        if (__builtin_add_overflow(loaded_base, segment.address - base_, &address))
            bail("segment relocated address overflows");
        with_context_lazy([&] { return ipa::fmt("write segment {} from {}", segment.name, name_); }, [&] {
            buffer.resize(size_t(std::min<uint64_t>(segment.file_size, kLoadChunk)));
            for (uint64_t done = 0; done < segment.file_size;) {
                uint64_t count = std::min<uint64_t>(segment.file_size - done, kLoadChunk);
                MutableBytesView chunk(buffer.data(), size_t(count));
                read_prepared(segment.file_offset + done, chunk);
                memory.write(address + done, chunk);
                done += count;
            }
        });
    }
}

// --- Free functions ------------------------------------------------------------------

uint32_t without_pointer_authentication(uint32_t instruction) {
    constexpr uint32_t kNop = 0xd503'201f;
    switch (instruction & 0xffff'fc00) {
        case 0xd71f'0800:
        case 0xd71f'0c00:
        case 0xd61f'0800:
        case 0xd61f'0c00:
            return 0xd61f'0000 | (instruction & 0x3e0);
        case 0xd73f'0800:
        case 0xd73f'0c00:
        case 0xd63f'0800:
        case 0xd63f'0c00:
            return 0xd63f'0000 | (instruction & 0x3e0);
        case 0xdac1'0000:
        case 0xdac1'0400:
        case 0xdac1'0800:
        case 0xdac1'0c00:
        case 0xdac1'1000:
        case 0xdac1'1400:
        case 0xdac1'1800:
        case 0xdac1'1c00:
            return kNop;
        default:
            break;
    }
    switch (instruction) {
        case 0xd65f'0bff:
        case 0xd65f'0fff:
            return 0xd65f'03c0;
        case 0xd503'211f:
        case 0xd503'215f:
        case 0xd503'219f:
        case 0xd503'21df:
        case 0xd503'233f:
        case 0xd503'237f:
        case 0xd503'23bf:
        case 0xd503'23ff:
        case 0xd503'20ff:
            return kNop;
        default:
            break;
    }
    switch (instruction & 0xffff'ffe0) {
        case 0xdac1'23e0:
        case 0xdac1'27e0:
        case 0xdac1'2be0:
        case 0xdac1'2fe0:
        case 0xdac1'33e0:
        case 0xdac1'37e0:
        case 0xdac1'3be0:
        case 0xdac1'3fe0:
        case 0xdac1'43e0:
        case 0xdac1'47e0:
            return kNop;
        default:
            return instruction;
    }
}

void rewrite_instruction_section(MutableBytesView data, uint64_t offset, uint64_t size) {
    validate_instruction_section(data.size(), offset, size);
    uint8_t* section = data.data() + offset;
    for (uint64_t index = 0; index + 4 <= size; index += 4) {
        store_le32(section + index, without_pointer_authentication(le32(section + index)));
    }
}

namespace detail {

void validate_segments(const std::string& name, size_t data_len, const std::vector<Segment>& segments) {
    for (const auto& segment : segments) {
        if (segment.file_size > segment.size)
            bailf("segment {} file data exceeds its memory size in {}", segment.name, name);
        uint64_t end;
        if (__builtin_add_overflow(segment.address, segment.size, &end))
            bailf("segment {} address range overflows in {}", segment.name, name);
        if (__builtin_add_overflow(segment.file_offset, segment.file_size, &end))
            bailf("segment {} file range overflows in {}", segment.name, name);
        if (end > data_len) bailf("segment {} data exceeds {}", segment.name, name);
    }
}

Image make_image_for_test(std::string name, BytesView data, uint64_t base, std::vector<Segment> segments,
                          std::vector<machfixups::Fixup> fixups, std::vector<machfixups::Import> imports) {
    Image image;
    image.name_ = std::move(name);
    image.source_ = data;
    image.base_ = base;
    image.segments_ = std::move(segments);
    image.fixups_.fixups = std::move(fixups);
    image.fixups_.imports = std::move(imports);
    return image;
}

}  // namespace detail

}  // namespace ipa::sap
