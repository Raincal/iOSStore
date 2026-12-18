// Port of ipatool-rs src/dyld_export.rs.

#include "assets/dyld_export.h"

#include <algorithm>
#include <cstring>
#include "core/fmt.h"
#include <set>
#include <unordered_map>

#include "core/error.h"
#include "core/operation.h"

namespace ipa::assets::detail {
namespace {

constexpr uint32_t kLcSymtab = 2;
constexpr uint32_t kLcDysymtab = 0xb;
constexpr uint32_t kLcDyldExportsTrie = 0x80000033;
constexpr uint32_t kLcFunctionStarts = 0x26;
constexpr uint32_t kLcDataInCode = 0x29;
constexpr uint32_t kLcFunctionVariants = 0x37;
constexpr size_t kMaxSymbols = 4 << 20;
constexpr uint64_t kPageSize = 16384;
constexpr uint64_t kMaxExportedImage = 128 << 20;

struct OutputSegment {
    MachSegment original;
    uint64_t offset = 0;
    uint64_t file_size = 0;
    uint64_t memory_size = 0;
};

uint32_t u32_at(BytesView bytes, size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 4) bail("truncated Mach-O command");
    return le32(&bytes[offset]);
}

uint64_t u64_at(BytesView bytes, size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 8) bail("truncated Mach-O command");
    return le64(&bytes[offset]);
}

void set_u64(Bytes& bytes, size_t offset, uint64_t value) {
    if (offset > bytes.size() || bytes.size() - offset < 8) bail("truncated Mach-O command");
    store_le64(&bytes[offset], value);
}

void set_u32(Bytes& bytes, size_t offset, uint64_t value) {
    if (value > UINT32_MAX) bail("Mach-O offset exceeds u32");
    if (offset > bytes.size() || bytes.size() - offset < 4) bail("truncated Mach-O command");
    store_le32(&bytes[offset], uint32_t(value));
}

uint64_t page_align(uint64_t value) {
    if (value > UINT64_MAX - (kPageSize - 1)) bail("page alignment overflow");
    return (value + kPageSize - 1) & ~(kPageSize - 1);
}

void align_eight(Bytes& bytes) { bytes.resize((bytes.size() + 7) / 8 * 8, 0); }

std::optional<LoadCommand> first(const ImageLayout& layout, uint32_t kind) {
    for (const auto& command : layout.load_commands)
        if (command.kind == kind) return command;
    return std::nullopt;
}

uint64_t first_section_offset(const ImageLayout& layout) {
    for (const auto& command : layout.load_commands) {
        if (command.kind != 0x19) continue;
        BytesView raw = layout.command_bytes(command);
        if (raw.size() < 14 || std::memcmp(raw.data() + 8, "__TEXT", 6) != 0) continue;
        uint64_t base = u64_at(raw, 24);
        size_t count = u32_at(raw, 64);
        for (size_t index = 0; index < count; ++index) {
            size_t section = 72 + index * 80;
            if (u32_at(raw, section + 48) != 0) {
                uint64_t address = u64_at(raw, section + 32);
                if (address < base) bail("TEXT section precedes segment");
                return address - base;
            }
        }
    }
    return 0;
}

std::optional<size_t> output_offset(const std::vector<OutputSegment>& segments, uint64_t address) {
    for (const auto& segment : segments) {
        if (address < segment.original.address) continue;
        uint64_t relative = address - segment.original.address;
        if (relative < segment.file_size) return size_t(segment.offset + relative);
    }
    return std::nullopt;
}

void apply_slide(SystemOsCache& cache, const std::vector<OutputSegment>& segments, Bytes& output) {
    for (const auto& segment : segments) {
        auto [suffix, mapping] = cache.mapping_for_address(segment.original.address);
        if (mapping.slide_info_size == 0) continue;
        if (mapping.slide_info_size < 24) bail("truncated dyld slide info");
        uint8_t header[24];
        cache.read_member_at(suffix, mapping.slide_info_offset, MutableBytesView(header, 24));
        if (le32(header) != 5) bail("unsupported dyld slide version");
        const uint64_t page_size = le32(header + 4);
        const size_t page_count = le32(header + 8);
        const uint64_t value_add = le64(header + 16);
        if (page_size == 0 || page_count > 1000000 ||
            24 + uint64_t(page_count) * 2 > mapping.slide_info_size)
            bail("invalid dyld slide table");
        Bytes starts(page_count * 2);
        cache.read_member_at(suffix, mapping.slide_info_offset + 24, starts);
        const uint64_t first_page = (segment.original.address - mapping.address) / page_size;
        const uint64_t end_page =
            (segment.original.address + segment.memory_size - mapping.address + page_size) /
            page_size;
        Bytes page_data(static_cast<size_t>(page_size));
        for (uint64_t page = first_page; page < std::min<uint64_t>(end_page, page_count); ++page) {
            op::check();
            const uint16_t start = le16(&starts[size_t(page) * 2]);
            if (start == 0xffff) continue;
            const uint64_t page_address = mapping.address + page * page_size;
            const uint64_t page_offset = mapping.file_offset + page * page_size;
            cache.read_member_at(suffix, page_offset, page_data);
            size_t offset = start;
            for (int step = 0; step < (1 << 16); ++step) {
                if (offset + 8 > page_data.size()) bail("dyld slide chain escapes page");
                const uint64_t pointer = le64(&page_data[offset]);
                uint64_t target = 0;
                if (pointer != 0) {
                    target = pointer & ((uint64_t(1) << 34) - 1);
                    if ((pointer >> 63) == 0) target |= ((pointer >> 34) & 0xff) << 56;
                    target = value_add + target;  // wrapping
                }
                const uint64_t address = page_address + offset;
                if (auto file_offset = output_offset(segments, address);
                    file_offset && *file_offset + 8 <= output.size())
                    store_le64(&output[*file_offset], target);
                const size_t next = size_t((pointer >> 52) & 0x7ff);
                if (next == 0) break;
                offset += next * 8;
            }
        }
    }
}

Bytes read_symbol_name(SystemOsCache& cache, const std::string& suffix, uint64_t strings_offset,
                       uint64_t strings_size, uint64_t name_offset) {
    if (name_offset >= strings_size) return {};
    const size_t window = size_t(std::min<uint64_t>(strings_size - name_offset, 4096));
    // Most names are short: probe a small prefix before the full 4 KiB window
    // the Rust reader always copied (same result for any terminated name).
    const size_t probe = std::min<size_t>(window, 256);
    Bytes data(probe);
    cache.read_member_at(suffix, strings_offset + name_offset, data);
    auto end = std::find(data.begin(), data.end(), 0);
    if (end == data.end() && probe < window) {
        data.resize(window);
        cache.read_member_at(suffix, strings_offset + name_offset, data);
        end = std::find(data.begin(), data.end(), 0);
    }
    if (end == data.end()) bail("unterminated dyld symbol");
    data.resize(size_t(end - data.begin()));
    return data;
}

uint64_t read_uleb(BytesView input, size_t& cursor) {
    uint64_t result = 0;
    for (unsigned shift = 0; shift <= 63; shift += 7) {
        if (cursor >= input.size()) bail("truncated dyld ULEB128");
        uint8_t byte = input[cursor++];
        result |= uint64_t(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) return result;
    }
    bail("dyld ULEB128 is too long");
}

BytesView read_cstring(BytesView input, size_t& cursor) {
    if (cursor > input.size()) bail("invalid dyld string offset");
    BytesView tail = input.subspan(cursor);
    auto end = std::find(tail.begin(), tail.end(), 0);
    if (end == tail.end()) bail("unterminated dyld string");
    size_t length = size_t(end - tail.begin());
    cursor += length + 1;
    return tail.subspan(0, length);
}

void walk_export_node(BytesView input, size_t at, const Bytes& name, uint64_t base,
                      std::set<size_t>& visited, std::vector<ExportSymbol>& output, size_t depth) {
    if (depth > 4096 || output.size() > 100000 || !visited.insert(at).second)
        bail("invalid dyld export trie graph");
    size_t cursor = at;
    const uint64_t terminal_size = read_uleb(input, cursor);
    if (terminal_size > input.size() || cursor + terminal_size >= input.size())
        bail("invalid dyld export terminal");
    const size_t terminal_end = cursor + size_t(terminal_size);
    if (terminal_size != 0) {
        const uint64_t flags = read_uleb(input, cursor);
        Bytes reexport_name;
        if (flags == 8) {
            read_uleb(input, cursor);  // ordinal
            BytesView imported = read_cstring(input, cursor);
            reexport_name.assign(imported.begin(), imported.end());
        } else if (flags == 0x10) {
            read_uleb(input, cursor);  // resolver
        }
        uint64_t value = read_uleb(input, cursor);
        if ((flags & 0x3) <= 1 && flags != 8) {
            if (value > UINT64_MAX - base) bail("export address overflow");
            value += base;
        }
        if ((flags & 0x3) != 0 || flags == 8) {
            ExportSymbol symbol;
            symbol.name = name;
            symbol.name.push_back(0);
            append(symbol.name, reexport_name);
            symbol.kind = 0x0b;
            symbol.value = value;
            output.push_back(std::move(symbol));
        }
    }
    cursor = terminal_end;
    if (cursor >= input.size()) bail("missing dyld export child count");
    const size_t children = input[cursor++];
    for (size_t i = 0; i < children; ++i) {
        BytesView edge = read_cstring(input, cursor);
        const uint64_t child = read_uleb(input, cursor);
        Bytes child_name = name;
        append(child_name, edge);
        walk_export_node(input, size_t(child), child_name, base, visited, output, depth + 1);
    }
    visited.erase(at);
}

}  // namespace

std::vector<ExportSymbol> read_reexports(BytesView input, uint64_t base) {
    std::vector<ExportSymbol> output;
    if (input.empty()) return output;
    std::set<size_t> visited;
    walk_export_node(input, 0, {}, base, visited, output, 0);
    return output;
}

LinkeditResult rebuild_linkedit(SystemOsCache& cache, ImageLayout& layout,
                                const std::string& linkedit_suffix, uint64_t linkedit_offset,
                                uint64_t base_address) {
    Bytes data;
    std::vector<ExportSymbol> exports;
    for (uint32_t kind :
         {kLcDyldExportsTrie, kLcDataInCode, kLcFunctionStarts, kLcFunctionVariants}) {
        std::optional<LoadCommand> command = first(layout, kind);
        if (!command) continue;
        BytesView raw = layout.command_bytes(*command);
        const uint64_t old_offset = u32_at(raw, 8);
        const size_t length = u32_at(raw, 12);
        if (length > (16u << 20)) bail("dyld linkedit payload exceeds limit");
        Bytes bytes(length);
        if (length != 0)
            with_context_lazy([&] { return ipa::fmt("read linkedit payload {:#x}", kind); },
                              [&] { cache.read_member_at(linkedit_suffix, old_offset, bytes); });
        if (kind == kLcDyldExportsTrie) exports = read_reexports(bytes, base_address);
        const uint64_t new_offset = linkedit_offset + data.size();
        set_u32(layout.commands, command->offset + 8, new_offset);
        append(data, bytes);
        align_eight(data);
    }

    std::optional<LoadCommand> symtab = first(layout, kLcSymtab);
    if (!symtab) bail("dyld image lacks LC_SYMTAB");
    std::optional<LoadCommand> dysymtab = first(layout, kLcDysymtab);
    if (!dysymtab) bail("dyld image lacks LC_DYSYMTAB");
    BytesView symtab_raw = layout.command_bytes(*symtab);
    const uint64_t symbol_offset = u32_at(symtab_raw, 8);
    const size_t symbol_count = u32_at(symtab_raw, 12);
    const uint64_t strings_offset = u32_at(symtab_raw, 16);
    const uint64_t strings_size = u32_at(symtab_raw, 20);
    if (symbol_count > kMaxSymbols) bail("dyld image has too many symbols");
    Bytes raw_symbols(symbol_count * 16);
    cache.read_member_at(linkedit_suffix, symbol_offset, raw_symbols);

    std::vector<uint64_t> name_offsets;
    name_offsets.reserve(symbol_count);
    for (size_t i = 0; i < symbol_count; ++i) {
        uint64_t offset = le32(&raw_symbols[i * 16]);
        if (offset < strings_size) name_offsets.push_back(offset);
    }
    std::sort(name_offsets.begin(), name_offsets.end());
    name_offsets.erase(std::unique(name_offsets.begin(), name_offsets.end()), name_offsets.end());
    std::unordered_map<uint64_t, Bytes> names_by_offset;
    names_by_offset.reserve(name_offsets.size());
    for (uint64_t offset : name_offsets) {
        op::check();
        names_by_offset.emplace(offset, read_symbol_name(cache, linkedit_suffix, strings_offset,
                                                         strings_size, offset));
    }

    static const Bytes kRedacted = to_bytes("<redacted>");
    std::vector<ExportSymbol> symbols;
    symbols.reserve(symbol_count + exports.size());
    for (size_t i = 0; i < symbol_count; ++i) {
        const uint8_t* entry = &raw_symbols[i * 16];
        auto found = names_by_offset.find(le32(entry));
        Bytes name = found != names_by_offset.end() ? found->second : Bytes();
        if (name == kRedacted) continue;
        if (!name.empty() && name[0] == '_' && std::find(name.begin(), name.end(), '.') != name.end())
            name.erase(name.begin());
        symbols.push_back(ExportSymbol{std::move(name), entry[4], entry[5], le16(entry + 6),
                                       le64(entry + 8)});
    }
    LinkeditResult result;
    result.original_symbols = symbols.size();
    result.reexports = exports.size();
    for (auto& symbol : exports) symbols.push_back(std::move(symbol));

    std::vector<const ExportSymbol*> locals, extdefs, undefs;
    for (const auto& symbol : symbols) {
        if ((symbol.kind & 1) == 0)
            locals.push_back(&symbol);
        else if ((symbol.kind & 0x0e) == 0)
            undefs.push_back(&symbol);
        else
            extdefs.push_back(&symbol);
    }
    const size_t local_count = locals.size();
    const size_t extdef_count = extdefs.size();
    const size_t undef_count = undefs.size();
    const uint64_t new_sym_offset = linkedit_offset + data.size();
    Bytes names{0};
    for (const auto* group : {&locals, &extdefs, &undefs}) {
        for (const ExportSymbol* symbol : *group) {
            if (names.size() > UINT32_MAX) bail("symbol string pool exceeds u32");
            put_le32(data, uint32_t(names.size()));
            data.push_back(symbol->kind);
            data.push_back(symbol->section);
            put_le16(data, symbol->description);
            put_le64(data, symbol->value);
            append(names, symbol->name);
            names.push_back(0);
        }
    }
    align_eight(data);
    const uint64_t new_indirect_offset = linkedit_offset + data.size();
    BytesView indirect_raw = layout.command_bytes(*dysymtab);
    const uint64_t indirect_offset = u32_at(indirect_raw, 56);
    const size_t indirect_count = u32_at(indirect_raw, 60);
    if (indirect_count > kMaxSymbols) bail("dyld image has too many indirect symbols");
    Bytes indirect(indirect_count * 4);
    cache.read_member_at(linkedit_suffix, indirect_offset, indirect);
    append(data, indirect);
    align_eight(data);
    const uint64_t new_strings_offset = linkedit_offset + data.size();
    align_eight(names);
    append(data, names);

    set_u32(layout.commands, symtab->offset + 8, new_sym_offset);
    set_u32(layout.commands, symtab->offset + 12, local_count + extdef_count + undef_count);
    set_u32(layout.commands, symtab->offset + 16, new_strings_offset);
    set_u32(layout.commands, symtab->offset + 20, names.size());
    const std::pair<size_t, uint64_t> fields[] = {
        {8, 0},
        {12, local_count},
        {16, local_count},
        {20, extdef_count},
        {24, local_count + extdef_count},
        {28, undef_count},
        {56, new_indirect_offset},
        {60, indirect_count},
        {64, 0},
        {68, 0},
        {72, 0},
        {76, 0},
    };
    for (const auto& [offset, value] : fields) set_u32(layout.commands, dysymtab->offset + offset, value);
    if (auto command = first(layout, kLcDataInCode);
        command && u32_at(layout.command_bytes(*command), 12) == 0)
        set_u32(layout.commands, command->offset + 8, new_sym_offset);
    result.bytes = std::move(data);
    result.exported_symbols = local_count + extdef_count + undef_count;
    return result;
}

Bytes export_image(SystemOsCache& cache, const std::string& path) {
    auto [image_address, layout] = cache.image_layout(path);
    const uint64_t text_first_section = first_section_offset(layout);
    std::vector<OutputSegment> segments;
    uint64_t next_offset = 0;
    size_t segment_index = 0;
    const std::vector<LoadCommand> commands = layout.load_commands;
    for (const LoadCommand& command : commands) {
        if (command.kind != 0x19) continue;
        if (segment_index >= layout.segments.size()) bail("segment command count changed");
        MachSegment original = layout.segments[segment_index++];
        const uint64_t aligned_size = page_align(original.file_size);
        uint64_t new_memory_size = aligned_size;
        if (original.memory_size > original.file_size) {
            uint64_t extra = original.memory_size - original.file_size;
            if (aligned_size > UINT64_MAX - extra) bail("segment memory size overflow");
            new_memory_size = aligned_size + extra;
        }
        set_u64(layout.commands, command.offset + 32, new_memory_size);
        set_u64(layout.commands, command.offset + 40, next_offset);
        set_u64(layout.commands, command.offset + 48, aligned_size);
        const size_t section_count = u32_at(layout.commands, command.offset + 64);
        for (size_t index = 0; index < section_count; ++index) {
            const size_t section = command.offset + 72 + index * 80;
            if (u32_at(layout.commands, section + 48) != 0) {
                const uint64_t address = u64_at(layout.commands, section + 32);
                if (address < original.address) bail("section precedes segment");
                set_u32(layout.commands, section + 48, next_offset + (address - original.address));
            }
        }
        segments.push_back(OutputSegment{original, next_offset, aligned_size, new_memory_size});
        if (next_offset > UINT64_MAX - aligned_size) bail("export image size overflow");
        next_offset += aligned_size;
    }
    auto link = std::find_if(segments.begin(), segments.end(), [](const OutputSegment& segment) {
        return segment.original.name == "__LINKEDIT";
    });
    if (link == segments.end()) bail("cached image has no __LINKEDIT");
    const size_t link_index = size_t(link - segments.begin());
    if (link_index + 1 != segments.size()) bail("__LINKEDIT is not the final segment");
    const uint64_t linkedit_address = segments[link_index].original.address;
    const std::string linkedit_suffix = cache.member_suffix_for_address(linkedit_address);
    const uint64_t linkedit_start = segments[link_index].offset;
    LinkeditResult linkedit =
        rebuild_linkedit(cache, layout, linkedit_suffix, linkedit_start, image_address);
    const uint64_t linkedit_size = linkedit.bytes.size();
    std::optional<LoadCommand> linkedit_command;
    size_t seen = 0;
    for (const auto& command : layout.load_commands) {
        if (command.kind != 0x19) continue;
        if (seen++ == link_index) {
            linkedit_command = command;
            break;
        }
    }
    if (!linkedit_command) bail("missing __LINKEDIT command");
    set_u64(layout.commands, linkedit_command->offset + 32, page_align(linkedit_size));
    set_u64(layout.commands, linkedit_command->offset + 48, linkedit_size);
    segments[link_index].file_size = linkedit_size;
    segments[link_index].memory_size = page_align(linkedit_size);

    if (linkedit_start > UINT64_MAX - linkedit_size) bail("export size overflow");
    const uint64_t total = linkedit_start + linkedit_size;
    if (total > kMaxExportedImage) bail("exported image exceeds size limit");
    Bytes output(size_t(total), 0);
    const size_t load_end = 32 + layout.commands.size();
    if (load_end > output.size()) bail("Mach-O commands exceed exported image");
    std::array<uint8_t, 32> header = layout.header;
    const uint32_t flags = le32(&header[24]) & 0x7fffffff;
    store_le32(&header[24], flags);
    std::memcpy(output.data(), header.data(), 32);
    std::memcpy(output.data() + 32, layout.commands.data(), layout.commands.size());
    for (const auto& segment : segments) {
        if (segment.original.name == "__LINKEDIT") {
            std::memcpy(output.data() + segment.offset, linkedit.bytes.data(), linkedit_size);
            continue;
        }
        if (segment.original.file_size == 0) continue;
        const uint64_t skip =
            segment.original.name == "__TEXT" ? std::max<uint64_t>(text_first_section, load_end) : 0;
        if (skip > segment.original.file_size) bail("Mach-O load commands exceed __TEXT data");
        // Read straight into place (the Rust code copied via a temporary buffer
        // and dropped the first `skip` bytes; the result is identical).
        MutableBytesView destination(output.data() + segment.offset + skip,
                                     size_t(segment.original.file_size - skip));
        with_context_lazy(
            [&] { return ipa::fmt("read {} from split dyld cache", segment.original.name); },
            [&] { cache.read_vm_region(segment.original.address + skip, destination); });
    }
    apply_slide(cache, segments, output);
    return output;
}

}  // namespace ipa::assets::detail
