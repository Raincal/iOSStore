// ARM64e instruction preparation for Mach-O images executed by Unicorn
// (port of ipatool-rs machimage.rs).
//
// Unlike the Rust Image, which copies the whole arm64e slice and rewrites it in
// place, this Image keeps a view of the caller's bytes (which must outlive it)
// plus a sorted patch list. Pointer-authentication rewriting and fixup patches
// are applied while streaming each segment into guest memory, so loading the
// 95 MB CoreFP image needs no second full-size host copy.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "core/bytes.h"
#include "sap/machfixups.h"
#include "sap/store_memory.h"

namespace ipa::emu {
class Engine;
}

namespace ipa::sap {

struct Segment {
    std::string name;
    uint64_t address = 0;
    uint64_t size = 0;
    uint64_t file_offset = 0;
    uint64_t file_size = 0;
};

// Guest address space used by Image::load (machimage::Memory).
class Memory {
public:
    virtual ~Memory() = default;
    virtual void map(uint64_t address, uint64_t size) = 0;
    virtual void write(uint64_t address, BytesView bytes) = 0;
};

// Memory implementation over a Unicorn engine (impl Memory for Engine).
class EngineMemory final : public Memory {
public:
    explicit EngineMemory(emu::Engine& engine) : engine_(engine) {}
    void map(uint64_t address, uint64_t size) override;
    void write(uint64_t address, BytesView bytes) override;

private:
    emu::Engine& engine_;
};

using SymbolResolver = std::function<uint64_t(const std::string& name)>;

class Image;
namespace detail {
Image make_image_for_test(std::string name, BytesView data, uint64_t base, std::vector<Segment> segments,
                          std::vector<machfixups::Fixup> fixups, std::vector<machfixups::Import> imports);
}

class Image {
public:
    // Parses the arm64e slice of `input`. `input` must stay alive and unchanged
    // for the lifetime of the Image.
    static Image open(std::string name, BytesView input);
    // Keep selected original text opcodes visible to guest code that reads its
    // own executable image, after the usual arm64e preparation.
    static Image open_preserving_instructions(std::string name, BytesView input,
                                              std::span<const uint64_t> addresses);

    uint64_t base() const { return base_; }
    const std::string& name() const { return name_; }
    // Locate opcodes that need the shared ARM64 compatibility interpreter.
    std::vector<std::pair<uint64_t, uint32_t>> compatibility_sites() const;
    // Resolve a Mach-O symbol (ASCII case-insensitive) and translate it to `load_base`.
    uint64_t export_address(std::string_view name, uint64_t load_base) const;
    const std::vector<std::pair<uint64_t, uint64_t>>& code_ranges() const { return code_ranges_; }
    const std::vector<Segment>& segments() const { return segments_; }
    size_t fixup_count() const { return fixups_.fixups.size(); }
    const machfixups::ChainedFixups& fixups() const { return fixups_; }

    // Apply chained arm64e pointers before placing the image at `load_base`.
    void relocate(uint64_t load_base, const SymbolResolver& resolve);
    // Cache images stay at their preferred address. Resolve the supplied
    // external cache pointers in writable file-backed segments before load.
    void prepare_prelinked(std::span<const std::pair<uint64_t, std::string>> external,
                           const SymbolResolver& resolve);
    std::vector<MemoryRegion> mapped_regions() const;
    void load(Memory& memory) const;

    // The prepared image bytes (instruction rewrite + relocation patches) of
    // file range [offset, offset + out.size()); equals the Rust Image::data.
    void read_prepared(uint64_t offset, MutableBytesView out) const;
    size_t size() const { return source_.size(); }

private:
    friend Image detail::make_image_for_test(std::string, BytesView, uint64_t, std::vector<Segment>,
                                             std::vector<machfixups::Fixup>, std::vector<machfixups::Import>);
    Image() = default;
    struct CodeSection {
        uint64_t address;
        uint64_t offset;
        uint64_t size;
    };
    void apply_instruction_rewrite(uint64_t offset, MutableBytesView out) const;
    void apply_patches(uint64_t offset, MutableBytesView out) const;

    std::string name_;
    BytesView source_;  // arm64e slice of the caller's input
    uint64_t base_ = 0;
    std::vector<Segment> segments_;
    std::vector<std::pair<uint64_t, uint64_t>> code_ranges_;
    std::vector<CodeSection> code_sections_;
    std::vector<uint64_t> preserved_offsets_;  // sorted file offsets left unrewritten
    machfixups::ChainedFixups fixups_;
    // (file offset, little-endian u64 value), sorted by offset (stable).
    std::vector<std::pair<uint64_t, uint64_t>> patches_;
    bool prepared_ = false;
    uint64_t loaded_base_ = 0;
};

// Replace pointer-authentication instructions with their unsigned equivalents.
uint32_t without_pointer_authentication(uint32_t instruction);
// Rewrite a validated instruction section in place.
void rewrite_instruction_section(MutableBytesView data, uint64_t offset, uint64_t size);

namespace detail {
// Test hook: segment validation of machimage.rs validate_segments.
void validate_segments(const std::string& name, size_t data_len, const std::vector<Segment>& segments);
// Builds an Image from synthetic parts (Rust tests construct Image literals).
Image make_image_for_test(std::string name, BytesView data, uint64_t base, std::vector<Segment> segments,
                          std::vector<machfixups::Fixup> fixups, std::vector<machfixups::Import> imports);
}  // namespace detail

}  // namespace ipa::sap
