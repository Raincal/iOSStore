#include "sap/sap_util.h"

#include <algorithm>

#include "core/bytes.h"
#include "emu/unicorn_engine.h"

namespace ipa::sap::detail {
namespace {

constexpr size_t kZeroChunk = 64 << 10;
// Non-const static zero buffer lives in .bss (zero bytes on disk instead of 64 KiB in .rodata).
alignas(64) uint8_t kZeros[kZeroChunk];

template <typename Target>
void write_zeros_impl(Target& target, uint64_t address, uint64_t size) {
    while (size != 0) {
        size_t count = size_t(std::min<uint64_t>(size, kZeroChunk));
        target.mem_write(address, BytesView(kZeros, count));
        address += count;
        size -= count;
    }
}

}  // namespace

bool valid_utf8(const uint8_t* data, size_t size) {
    size_t i = 0;
    while (i < size) {
        uint8_t c = data[i];
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t extra;
        uint32_t min;
        uint32_t cp;
        if ((c & 0xe0) == 0xc0) {
            extra = 1, min = 0x80, cp = c & 0x1f;
        } else if ((c & 0xf0) == 0xe0) {
            extra = 2, min = 0x800, cp = c & 0x0f;
        } else if ((c & 0xf8) == 0xf0) {
            extra = 3, min = 0x10000, cp = c & 0x07;
        } else {
            return false;
        }
        if (size - i <= extra) return false;
        for (size_t k = 1; k <= extra; ++k) {
            uint8_t next = data[i + k];
            if ((next & 0xc0) != 0x80) return false;
            cp = cp << 6 | (next & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        i += extra + 1;
    }
    return true;
}

void write_zeros(emu::Engine& engine, uint64_t address, uint64_t size) { write_zeros_impl(engine, address, size); }

void write_zeros(const emu::HookContext& context, uint64_t address, uint64_t size) {
    write_zeros_impl(context, address, size);
}

}  // namespace ipa::sap::detail
