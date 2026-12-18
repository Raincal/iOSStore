// Port of ipatool-rs adi/elf.rs.
#include "adi/elf.h"

#include <algorithm>
#include "core/fmt.h"

#include "adi/shims.h"
#include "core/error.h"
#include "emu/unicorn_engine.h"

namespace ipa::adi {
namespace {

constexpr uint8_t ELFCLASS64 = 2;
constexpr uint8_t ELFDATA2LSB = 1;
constexpr uint16_t ET_DYN = 3;
constexpr uint16_t EM_X86_64 = 62;

constexpr size_t EHDR_SIZE = 64;
constexpr size_t PHDR_MIN_SIZE = 56;
constexpr size_t SHDR_MIN_SIZE = 64;
constexpr size_t SYM_SIZE = 24;
constexpr size_t RELA_SIZE = 24;

constexpr uint32_t PT_LOAD = 1;
constexpr uint32_t PT_DYNAMIC = 2;

constexpr uint32_t SHT_DYNSYM = 11;

constexpr uint64_t DT_NULL = 0;
constexpr uint64_t DT_PLTRELSZ = 2;
constexpr uint64_t DT_HASH = 4;
constexpr uint64_t DT_STRTAB = 5;
constexpr uint64_t DT_SYMTAB = 6;
constexpr uint64_t DT_RELA = 7;
constexpr uint64_t DT_RELASZ = 8;
constexpr uint64_t DT_RELAENT = 9;
constexpr uint64_t DT_STRSZ = 10;
constexpr uint64_t DT_SYMENT = 11;
constexpr uint64_t DT_PLTREL = 20;
constexpr uint64_t DT_JMPREL = 23;

constexpr uint32_t R_X86_64_NONE = 0;
constexpr uint32_t R_X86_64_64 = 1;
constexpr uint32_t R_X86_64_GLOB_DAT = 6;
constexpr uint32_t R_X86_64_JUMP_SLOT = 7;
constexpr uint32_t R_X86_64_RELATIVE = 8;

constexpr uint16_t SHN_UNDEF = 0;

constexpr uint64_t PAGE_SIZE = 0x1000;
constexpr uint64_t MAX_IMAGE_SPAN = 128ull << 20;

[[noreturn]] void overflow() { bail("ELF offset or address overflow"); }

uint64_t checked_add(uint64_t a, uint64_t b) {
    uint64_t out;
    if (__builtin_add_overflow(a, b, &out)) overflow();
    return out;
}

uint64_t checked_mul(uint64_t a, uint64_t b) {
    uint64_t out;
    if (__builtin_mul_overflow(a, b, &out)) overflow();
    return out;
}

// buf.get(off..off + n): None when out of range.
bool has_range(BytesView buf, size_t off, size_t n) { return off <= buf.size() && n <= buf.size() - off; }

uint16_t read_u16(BytesView buf, size_t off) {
    if (!has_range(buf, off, 2)) bail("truncated ELF field");
    return le16(buf.data() + off);
}
uint32_t read_u32(BytesView buf, size_t off) {
    if (!has_range(buf, off, 4)) bail("truncated ELF field");
    return le32(buf.data() + off);
}
uint64_t read_u64(BytesView buf, size_t off) {
    if (!has_range(buf, off, 8)) bail("truncated ELF field");
    return le64(buf.data() + off);
}

}  // namespace

ElfImage ElfImage::open(std::string name, BytesView input) {
    ElfImage image;
    image.name_ = std::move(name);
    image.data_ = input;
    with_context_lazy([&] { return ipa::fmt("parse x86-64 ELF {}", image.name_); },
                      [&] { image.parse(); });
    return image;
}

void ElfImage::parse() {
    if (data_.size() < EHDR_SIZE) bail("truncated ELF header");
    BytesView ehdr = data_.subspan(0, EHDR_SIZE);
    if (!(ehdr[0] == 0x7f && ehdr[1] == 'E' && ehdr[2] == 'L' && ehdr[3] == 'F')) bail("not an ELF binary");
    if (ehdr[4] != ELFCLASS64 || ehdr[5] != ELFDATA2LSB) bail("not a 64-bit little-endian ELF");
    if (read_u16(ehdr, 16) != ET_DYN) bail("not an ET_DYN shared object");
    if (read_u16(ehdr, 18) != EM_X86_64) bail("not an x86-64 ELF");

    const size_t phoff = size_t(read_u64(ehdr, 32));
    const size_t shoff = size_t(read_u64(ehdr, 40));
    const size_t phentsize = read_u16(ehdr, 54);
    const size_t phnum = read_u16(ehdr, 56);
    const size_t shentsize = read_u16(ehdr, 58);
    const size_t shnum = read_u16(ehdr, 60);

    if (phentsize < PHDR_MIN_SIZE) bail("invalid ELF program header size");

    bool have_dynamic = false;
    size_t dyn_off = 0, dyn_sz = 0;
    for (size_t idx = 0; idx < phnum; ++idx) {
        const size_t start = checked_add(phoff, checked_mul(idx, phentsize));
        if (!has_range(data_, start, phentsize)) bail("program header table exceeds file");
        BytesView phdr = data_.subspan(start, phentsize);
        const uint32_t p_type = read_u32(phdr, 0);
        const uint64_t p_offset = read_u64(phdr, 8);
        const uint64_t p_vaddr = read_u64(phdr, 16);
        const uint64_t p_filesz = read_u64(phdr, 32);
        const uint64_t p_memsz = read_u64(phdr, 40);

        if (p_type == PT_LOAD) {
            if (p_filesz > p_memsz) bail("PT_LOAD filesz exceeds memsz");
            const uint64_t file_end = checked_add(p_offset, p_filesz);
            if (file_end > data_.size()) bail("PT_LOAD segment exceeds file");
            (void)checked_add(p_vaddr, p_memsz);
            if (p_memsz != 0) segments_.push_back({p_vaddr, p_memsz, p_offset, p_filesz});
        } else if (p_type == PT_DYNAMIC) {
            const uint64_t end = checked_add(p_offset, p_filesz);
            if (end > data_.size()) bail("PT_DYNAMIC exceeds file");
            have_dynamic = true;
            dyn_off = size_t(p_offset);
            dyn_sz = size_t(p_filesz);
        }
    }

    if (segments_.empty()) bail("image has no PT_LOAD segments");

    uint64_t min_vaddr = UINT64_MAX, max_vaddr = 0;
    for (const auto& seg : segments_) {
        min_vaddr = std::min(min_vaddr, seg.vaddr);
        max_vaddr = std::max(max_vaddr, seg.vaddr + seg.memsz);
    }
    base_page_ = min_vaddr & ~(PAGE_SIZE - 1);
    const uint64_t end_page = checked_add(max_vaddr, PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    span_ = end_page - base_page_;
    if (span_ == 0 || span_ > MAX_IMAGE_SPAN) bailf("image span {} bytes is out of bounds", span_);

    if (!have_dynamic) bail("image has no PT_DYNAMIC segment");
    std::unordered_map<uint64_t, uint64_t> tags;
    for (size_t pos = dyn_off; pos < dyn_off + dyn_sz; pos += 16) {
        if (!has_range(data_, pos, 16)) bail("truncated PT_DYNAMIC entry");
        const uint64_t tag = le64(data_.data() + pos);
        const uint64_t val = le64(data_.data() + pos + 8);
        if (tag == DT_NULL) break;
        tags[tag] = val;
    }
    auto get = [&](uint64_t tag) -> const uint64_t* {
        auto it = tags.find(tag);
        return it == tags.end() ? nullptr : &it->second;
    };

    const uint64_t* strtab = get(DT_STRTAB);
    if (!strtab) bail("missing DT_STRTAB");
    const uint64_t* strsz = get(DT_STRSZ);
    if (!strsz) bail("missing DT_STRSZ");
    const uint64_t* symtab = get(DT_SYMTAB);
    if (!symtab) bail("missing DT_SYMTAB");
    if (const uint64_t* syment = get(DT_SYMENT); syment && size_t(*syment) != SYM_SIZE)
        bailf("unexpected DT_SYMENT {}", *syment);

    const size_t sym_count = find_dynsym_count(tags, shoff, shentsize, shnum);
    parse_dynsyms(*symtab, sym_count, *strtab, size_t(*strsz));

    if (const uint64_t* rela = get(DT_RELA)) {
        const uint64_t* relasz = get(DT_RELASZ);
        if (!relasz) bail("missing DT_RELASZ");
        if (const uint64_t* relaent = get(DT_RELAENT); relaent && size_t(*relaent) != RELA_SIZE)
            bailf("unexpected DT_RELAENT {}", *relaent);
        parse_relas(*rela, size_t(*relasz));
    }
    if (const uint64_t* jmprel = get(DT_JMPREL)) {
        const uint64_t* pltrelsz = get(DT_PLTRELSZ);
        if (!pltrelsz) bail("missing DT_PLTRELSZ");
        if (const uint64_t* pltrel = get(DT_PLTREL); pltrel && *pltrel != DT_RELA)
            bailf("unsupported DT_PLTREL {} (expected DT_RELA)", *pltrel);
        parse_relas(*jmprel, size_t(*pltrelsz));
    }
}

size_t ElfImage::find_dynsym_count(const std::unordered_map<uint64_t, uint64_t>& tags, size_t shoff,
                                   size_t shentsize, size_t shnum) const {
    if (auto it = tags.find(DT_HASH); it != tags.end()) {
        const size_t off = vaddr_to_file_offset(it->second, 8);
        return read_u32(data_, off + 4);
    }
    if (shoff != 0 && shentsize >= SHDR_MIN_SIZE) {
        for (size_t idx = 0; idx < shnum; ++idx) {
            const size_t start = checked_add(shoff, checked_mul(idx, shentsize));
            if (!has_range(data_, start, shentsize)) break;
            BytesView shdr = data_.subspan(start, shentsize);
            if (read_u32(shdr, 4) == SHT_DYNSYM) return size_t(read_u64(shdr, 32)) / SYM_SIZE;
        }
    }
    bail("cannot determine dynamic symbol count (missing DT_HASH and SHT_DYNSYM)");
}

void ElfImage::parse_dynsyms(uint64_t symtab_vaddr, size_t sym_count, uint64_t strtab_vaddr,
                             size_t strtab_size) {
    const size_t str_off = vaddr_to_file_offset(strtab_vaddr, strtab_size);
    BytesView strings = data_.subspan(str_off, strtab_size);
    const size_t total_sym_bytes = checked_mul(sym_count, SYM_SIZE);
    const size_t sym_off = vaddr_to_file_offset(symtab_vaddr, total_sym_bytes);

    dynsyms_.reserve(sym_count);
    for (size_t idx = 0; idx < sym_count; ++idx) {
        BytesView entry = data_.subspan(sym_off + idx * SYM_SIZE, SYM_SIZE);
        const size_t name_offset = read_u32(entry, 0);
        const uint16_t shndx = read_u16(entry, 6);
        const uint64_t value = read_u64(entry, 8);

        std::string name;
        if (name_offset < strings.size()) {
            BytesView tail = strings.subspan(name_offset);
            auto end = std::find(tail.begin(), tail.end(), uint8_t(0));
            name = detail::utf8_lossy(tail.subspan(0, size_t(end - tail.begin())));
        }
        const bool defined = shndx != SHN_UNDEF;
        if (defined && !name.empty() && value >= base_page_) exports_[name] = value;
        dynsyms_.push_back({std::move(name), defined, value});
    }
}

void ElfImage::parse_relas(uint64_t rela_vaddr, size_t rela_size) {
    if (rela_size == 0) return;
    if (rela_size % RELA_SIZE != 0) bail("misaligned relocation table size");
    const size_t off = vaddr_to_file_offset(rela_vaddr, rela_size);
    const size_t count = rela_size / RELA_SIZE;
    relas_.reserve(relas_.size() + count);
    for (size_t idx = 0; idx < count; ++idx) {
        const uint8_t* entry = data_.data() + off + idx * RELA_SIZE;
        const uint64_t r_offset = le64(entry);
        const uint64_t r_info = le64(entry + 8);
        const int64_t r_addend = int64_t(le64(entry + 16));
        const size_t sym_index = size_t(r_info >> 32);
        const uint32_t kind = uint32_t(r_info & 0xFFFF'FFFF);
        if (sym_index >= dynsyms_.size())
            bailf("relocation symbol index {} exceeds dynsym table ({})", sym_index, dynsyms_.size());
        relas_.push_back({r_offset, sym_index, kind, r_addend});
    }
}

size_t ElfImage::vaddr_to_file_offset(uint64_t vaddr, size_t len) const {
    for (const auto& seg : segments_) {
        uint64_t end;
        if (vaddr >= seg.vaddr && !__builtin_add_overflow(vaddr, uint64_t(len), &end) &&
            end <= seg.vaddr + seg.filesz) {
            return size_t(seg.file_offset + (vaddr - seg.vaddr));
        }
    }
    bailf("virtual address {:#x} (+{}) is not backed by file data", vaddr, len);
}

uint64_t ElfImage::export_address(std::string_view name, uint64_t load_base) const {
    auto it = exports_.find(std::string(name));
    if (it == exports_.end()) bailf("{} does not export {}", name_, name);
    return checked_add(load_base, it->second - base_page_);
}

std::unordered_map<std::string, uint64_t> ElfImage::all_exports(uint64_t load_base) const {
    std::unordered_map<std::string, uint64_t> out;
    out.reserve(exports_.size());
    for (const auto& [name, value] : exports_) out.emplace(name, checked_add(load_base, value - base_page_));
    return out;
}

Bytes ElfImage::relocated_image(uint64_t load_base, const Resolver& resolve) const {
    if (load_base % PAGE_SIZE != 0) bailf("load base {:#x} is not page-aligned", load_base);

    Bytes memory(size_t(span_), 0);
    for (const auto& seg : segments_) {
        const size_t dst_start = size_t(seg.vaddr - base_page_);
        std::copy_n(data_.data() + seg.file_offset, size_t(seg.filesz), memory.data() + dst_start);
    }

    const uint64_t slide = load_base - base_page_;
    for (const auto& rela : relas_) {
        if (rela.kind == R_X86_64_NONE) continue;
        uint64_t rela_end;
        if (__builtin_add_overflow(rela.offset, uint64_t(8), &rela_end)) rela_end = UINT64_MAX;
        if (rela.offset < base_page_ || rela_end > base_page_ + span_)
            bailf("{}: relocation offset {:#x} lies outside loaded span", name_, rela.offset);
        uint64_t value;
        switch (rela.kind) {
        case R_X86_64_RELATIVE:
            value = slide + uint64_t(rela.addend);
            break;
        case R_X86_64_64:
        case R_X86_64_GLOB_DAT:
        case R_X86_64_JUMP_SLOT: {
            const DynSym& sym = dynsyms_[rela.sym_index];
            uint64_t target;
            if (sym.defined) {
                target = slide + sym.value;
            } else if (sym.name.empty()) {
                target = 0;
            } else {
                target = resolve(sym.name);
            }
            value = target + uint64_t(rela.addend);
            break;
        }
        default:
            bailf("{}: unsupported x86-64 ELF relocation type {}", name_, rela.kind);
        }
        store_le64(memory.data() + (rela.offset - base_page_), value);
    }
    return memory;
}

void ElfImage::load(uint64_t load_base, emu::Engine& engine, const Resolver& resolve) const {
    Bytes memory = relocated_image(load_base, resolve);
    engine.mem_map(load_base, size_t(span_));
    engine.mem_write(load_base, memory);
}

}  // namespace ipa::adi
