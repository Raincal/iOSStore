// Loading x86-64 ELF shared objects (ET_DYN) into Unicorn guest memory
// (port of ipatool-rs adi/elf.rs).
//
// Deliberately not a general dynamic linker: no dependent libraries are
// followed and no C++ static initializers run. Each image's PT_LOAD segments
// are assembled into a contiguous page-aligned span, DT_RELA and DT_JMPREL
// fixups are applied (preserving signed addends on imported symbols, which
// CoreADI's obfuscator relies on), and undefined symbols are resolved by the
// caller.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "core/bytes.h"

namespace ipa::emu {
class Engine;
}

namespace ipa::adi {

class ElfImage {
public:
    // Parses `input`. The bytes are referenced, not copied: they must outlive
    // every load()/relocated_image() call on this image.
    // Errors carry the context "parse x86-64 ELF <name>".
    static ElfImage open(std::string name, BytesView input);

    const std::string& name() const { return name_; }
    uint64_t span() const { return span_; }

    // Address of export `name` when loaded at `load_base`.
    uint64_t export_address(std::string_view name, uint64_t load_base) const;
    std::unordered_map<std::string, uint64_t> all_exports(uint64_t load_base) const;

    using Resolver = std::function<uint64_t(const std::string& name)>;

    // Builds the relocated span (PT_LOAD contents + DT_RELA/DT_JMPREL fixups)
    // for `load_base`, calling `resolve` for undefined named symbols in
    // relocation order.
    Bytes relocated_image(uint64_t load_base, const Resolver& resolve) const;
    // relocated_image() + map + write into `engine`.
    void load(uint64_t load_base, emu::Engine& engine, const Resolver& resolve) const;

private:
    struct LoadSegment {
        uint64_t vaddr, memsz, file_offset, filesz;
    };
    struct DynSym {
        std::string name;
        bool defined;
        uint64_t value;
    };
    struct Rela {
        uint64_t offset;
        size_t sym_index;
        uint32_t kind;
        int64_t addend;
    };

    void parse();
    size_t find_dynsym_count(const std::unordered_map<uint64_t, uint64_t>& tags, size_t shoff,
                             size_t shentsize, size_t shnum) const;
    void parse_dynsyms(uint64_t symtab_vaddr, size_t sym_count, uint64_t strtab_vaddr,
                       size_t strtab_size);
    void parse_relas(uint64_t rela_vaddr, size_t rela_size);
    size_t vaddr_to_file_offset(uint64_t vaddr, size_t len) const;

    std::string name_;
    BytesView data_;
    std::vector<LoadSegment> segments_;
    uint64_t base_page_ = 0;
    uint64_t span_ = 0;
    std::vector<DynSym> dynsyms_;
    std::unordered_map<std::string, uint64_t> exports_;
    std::vector<Rela> relas_;
};

}  // namespace ipa::adi
