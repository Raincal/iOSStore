#include "sap/machfixups.h"

#include "core/fmt.h"

#include "core/error.h"
#include "sap/sap_util.h"

namespace ipa::sap::machfixups {
namespace {

constexpr uint16_t kArm64eUserland24 = 12;
constexpr uint32_t kImportFormat = 1;
constexpr uint32_t kImportAddendFormat = 2;
constexpr uint16_t kStartNone = 0xffff;
constexpr uint16_t kStartMulti = 0x8000;
constexpr size_t kMaxImports = size_t(1) << 20;
constexpr size_t kMaxSegments = 1024;

BytesView range(BytesView bytes, size_t offset, size_t length) {
    size_t end = offset + length;
    if (end < offset) bail("chained range overflow");
    if (end > bytes.size()) bail("chained range exceeds data");
    return bytes.subspan(offset, length);
}

uint16_t u16_at(BytesView bytes, size_t offset) { return le16(range(bytes, offset, 2).data()); }
uint32_t u32_at(BytesView bytes, size_t offset) { return le32(range(bytes, offset, 4).data()); }
uint64_t u64_at(BytesView bytes, size_t offset) { return le64(range(bytes, offset, 8).data()); }

bool checked_mul(size_t a, size_t b, size_t& out) { return !__builtin_mul_overflow(a, b, &out); }
bool checked_add(size_t a, size_t b, size_t& out) { return !__builtin_add_overflow(a, b, &out); }

std::vector<Import> parse_imports(BytesView payload, size_t imports_offset, size_t symbols_offset,
                                  size_t count, uint32_t format) {
    size_t stride = format == kImportAddendFormat ? 8 : 4;
    size_t table_size;
    if (!checked_mul(count, stride, table_size)) bail("import table overflow");
    BytesView bytes = range(payload, imports_offset, table_size);
    if (symbols_offset > payload.size()) bail("chained symbol pool exceeds payload");
    BytesView strings = payload.subspan(symbols_offset);
    std::vector<Import> imports;
    imports.reserve(count);
    for (size_t index = 0; index < count; ++index) {
        const uint8_t* entry = bytes.data() + index * stride;
        uint32_t encoded = le32(entry);
        size_t name_offset = encoded >> 9;
        if (name_offset > strings.size()) bail("chained import name exceeds pool");
        const uint8_t* tail = strings.data() + name_offset;
        size_t tail_size = strings.size() - name_offset;
        const void* nul = std::memchr(tail, 0, tail_size);
        if (!nul) bail("unterminated chained import name");
        size_t end = size_t(static_cast<const uint8_t*>(nul) - tail);
        if (!detail::valid_utf8(tail, end)) bail("invalid chained import name");
        Import import;
        import.name.assign(reinterpret_cast<const char*>(tail), end);
        import.addend = stride == 8 ? int64_t(int32_t(le32(entry + 4))) : 0;
        imports.push_back(std::move(import));
    }
    return imports;
}

void walk_chain(BytesView data, uint64_t segment_offset, size_t page_index, size_t page_size,
                size_t start, const std::vector<Import>& imports, std::vector<Fixup>& fixups) {
    if (start >= page_size) bail("chained pointer starts outside its page");
    uint64_t page_offset;
    if (__builtin_mul_overflow(uint64_t(page_index), uint64_t(page_size), &page_offset))
        bail("chained page overflow");
    uint64_t page_base;
    if (__builtin_add_overflow(segment_offset, page_offset, &page_base)) bail("chained page overflow");
    size_t offset = start;
    for (size_t step = 0; step <= page_size / 8; ++step) {
        size_t end;
        if (!checked_add(offset, 8, end) || end > page_size) bail("chained pointer leaves its page");
        uint64_t file_offset;
        if (__builtin_add_overflow(page_base, uint64_t(offset), &file_offset))
            bail("chained pointer offset overflow");
        if (file_offset > SIZE_MAX) bail("chained file offset overflow");
        uint64_t raw = u64_at(data, size_t(file_offset));
        bool bound = (raw >> 62 & 1) != 0;
        bool authenticated = (raw >> 63) != 0;
        Fixup fixup;
        fixup.file_offset = file_offset;
        if (bound) {
            size_t ordinal = size_t(raw & 0x00ff'ffff);
            if (ordinal >= imports.size()) bailf("chained import ordinal {} is invalid", ordinal);
            int64_t pointer_addend = 0;
            if (!authenticated) {
                int64_t encoded = int64_t((raw >> 32) & 0x7ffff);
                pointer_addend = (encoded & 0x40000) != 0 ? (encoded | ~int64_t(0x7ffff)) : encoded;
            }
            int64_t addend;
            if (__builtin_add_overflow(imports[ordinal].addend, pointer_addend, &addend))
                bail("chained import addend overflows");
            fixup.bind = true;
            fixup.import = uint32_t(ordinal);
            fixup.addend = addend;
        } else {
            fixup.target = authenticated ? (raw & 0xffff'ffffULL) : (raw & ((uint64_t(1) << 43) - 1));
        }
        fixups.push_back(fixup);
        size_t next = size_t((raw >> 51) & 0x7ff);
        if (next == 0) return;
        if (!checked_add(offset, next * 8, offset)) bail("chained pointer step overflow");
    }
    bail("chained pointer loop exceeds page");
}

}  // namespace

ChainedFixups parse(BytesView data, uint32_t payload_offset, uint32_t payload_size) {
    BytesView payload = range(data, payload_offset, payload_size);
    if (payload.size() < 28) bail("chained-fixups header is truncated");
    uint32_t version = u32_at(payload, 0);
    size_t starts_offset = u32_at(payload, 4);
    size_t imports_offset = u32_at(payload, 8);
    size_t symbols_offset = u32_at(payload, 12);
    size_t imports_count = u32_at(payload, 16);
    uint32_t imports_format = u32_at(payload, 20);
    uint32_t symbols_format = u32_at(payload, 24);
    if (version != 0 || (imports_format != kImportFormat && imports_format != kImportAddendFormat) ||
        symbols_format != 0) {
        bail("unsupported chained-fixups metadata format");
    }
    if (imports_count > kMaxImports) bail("too many chained imports");
    ChainedFixups result;
    result.imports = parse_imports(payload, imports_offset, symbols_offset, imports_count, imports_format);
    size_t segment_count = u32_at(payload, starts_offset);
    if (segment_count > kMaxSegments) bail("too many chained-fixups segments");
    size_t table_size;
    if (!checked_mul(segment_count, 4, table_size)) bail("segment table overflow");
    BytesView offsets = range(payload, starts_offset + 4, table_size);
    for (size_t segment_index = 0; segment_index < segment_count; ++segment_index) {
        size_t relative = le32(offsets.data() + segment_index * 4);
        if (relative == 0) continue;
        size_t start;
        if (!checked_add(starts_offset, relative, start)) bail("segment start overflow");
        size_t segment_size = u32_at(payload, start);
        BytesView segment = range(payload, start, segment_size);
        if (segment.size() < 22) bailf("chained-fixups segment {} is truncated", segment_index);
        size_t page_size = u16_at(segment, 4);
        uint16_t pointer_format = u16_at(segment, 6);
        uint64_t segment_offset = u64_at(segment, 8);
        size_t page_count = u16_at(segment, 20);
        if (pointer_format != kArm64eUserland24 || page_size == 0) {
            bailf("unsupported chained pointer format {} in segment {}", pointer_format, segment_index);
        }
        BytesView starts = range(segment, 22, page_count * 2);
        for (size_t page_index = 0; page_index < page_count; ++page_index) {
            uint16_t page_start = le16(starts.data() + page_index * 2);
            if (page_start == kStartNone) continue;
            if ((page_start & kStartMulti) != 0) {
                size_t extra_index = size_t(page_start & ~kStartMulti);
                while (true) {
                    size_t entry_offset;
                    if (!checked_mul(extra_index, 2, entry_offset)) bail("chain start overflow");
                    uint16_t entry = u16_at(segment, 22 + entry_offset);
                    walk_chain(data, segment_offset, page_index, page_size, size_t(entry & ~kStartMulti),
                               result.imports, result.fixups);
                    extra_index += 1;
                    if ((entry & kStartMulti) != 0) break;
                    if (extra_index > segment_size / 2) bail("unterminated chained page starts");
                }
            } else {
                walk_chain(data, segment_offset, page_index, page_size, page_start, result.imports,
                           result.fixups);
            }
        }
    }
    return result;
}

}  // namespace ipa::sap::machfixups
