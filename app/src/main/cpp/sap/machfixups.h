// Decode arm64e userland chained fixups from a Mach-O linkedit command
// (port of ipatool-rs machfixups.rs).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/bytes.h"

namespace ipa::sap::machfixups {

struct Import {
    std::string name;
    int64_t addend = 0;
};

// FixupKind::Rebase { target } or FixupKind::Bind { name, addend }. Bind names
// are stored once in ChainedFixups::imports and referenced by index.
struct Fixup {
    uint64_t file_offset = 0;
    bool bind = false;
    uint64_t target = 0;   // rebase target (image-relative)
    uint32_t import = 0;   // bind: index into ChainedFixups::imports
    int64_t addend = 0;    // bind: import addend + pointer addend

    bool operator==(const Fixup&) const = default;
};

struct ChainedFixups {
    std::vector<Import> imports;
    std::vector<Fixup> fixups;

    const std::string& name(const Fixup& fixup) const { return imports[fixup.import].name; }
};

// Parse LC_DYLD_CHAINED_FIXUPS in the selected 64-bit arm64e Mach-O slice.
ChainedFixups parse(BytesView data, uint32_t payload_offset, uint32_t payload_size);

}  // namespace ipa::sap::machfixups
