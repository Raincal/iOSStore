#include "sap/sap_prelinked.h"

#include "core/fmt.h"
#include <set>
#include <vector>

#include "core/error.h"

namespace ipa::sap::prelinked {
namespace {
constexpr uint64_t kPageSize = 4096;
}

const std::array<Address, 23> kFunctions = {{
    {0x180675ce8, "_malloc"},
    {0x1806766f0, "_free"},
    {0x1806cf570, "_dispatch_once"},
    {0x18071acc8, "_sysctlbyname"},
    {0x18071bec4, "_gettimeofday"},
    {0x180721fb8, "_arc4random"},
    {0x1807238a4, "___memset_chk"},
    {0x1807903c4, "_abort"},
    {0x180849604, "___error"},
    {0x180889bc4, "_pthread_once"},
    {0x18088a6f8, "_pthread_rwlock_unlock"},
    {0x18088a7c0, "_pthread_rwlock_wrlock"},
    {0x18088b2d8, "_pthread_rwlock_init"},
    {0x180894b40, "_strlen"},
    {0x1808cf540, "_CFStringCreateWithCString"},
    {0x1808d4200, "_CFStringGetLength"},
    {0x1808d44dc, "_CFStringGetCString"},
    {0x1808d7278, "_CFRelease"},
    {0x1808e89e8, "_CFDataGetLength"},
    {0x184d6b4cc, "_IOServiceMatching"},
    {0x184d6c168, "_IOServiceGetMatchingServices"},
    {0x184d6c4fc, "_IOIteratorNext"},
    {0x184d6cb50, "_IOObjectRelease"},
}};

const std::array<Address, 2> kSlots = {{
    {0x1e02205c0, "___stack_chk_guard"},
    {0x1e800c958, "___chkstk_darwin"},
}};

void install(Memory& memory, const SymbolResolver& resolve) {
    std::vector<std::pair<uint64_t, uint64_t>> functions;
    std::vector<std::pair<uint64_t, uint64_t>> slots;
    functions.reserve(kFunctions.size());
    slots.reserve(kSlots.size());
    std::set<uint64_t> pages;
    for (const auto& [address, name] : kFunctions) {
        if (address % 4 != 0) bailf("unaligned shared-cache function {}", name);
        uint64_t target = with_context_lazy([&] { return ipa::fmt("resolve shared-cache function {}", name); },
                                            [&] { return resolve(name); });
        uint64_t end;
        if (__builtin_add_overflow(address, uint64_t(15), &end)) bail("shared-cache function range overflows");
        pages.insert(address & ~(kPageSize - 1));
        pages.insert(end & ~(kPageSize - 1));
        functions.emplace_back(address, target);
    }
    for (const auto& [address, name] : kSlots) {
        if (address % 8 != 0) bailf("unaligned shared-cache slot {}", name);
        uint64_t value = with_context_lazy([&] { return ipa::fmt("resolve shared-cache slot {}", name); },
                                           [&] { return resolve(name); });
        pages.insert(address & ~(kPageSize - 1));
        slots.emplace_back(address, value);
    }
    for (uint64_t page : pages) {
        with_context_lazy([&] { return ipa::fmt("map shared-cache page {:#x}", page); },
                          [&] { memory.map(page, kPageSize); });
    }
    for (const auto& [address, target] : functions) {
        uint8_t trampoline[16];
        store_le32(trampoline, 0x5800'0050);      // ldr x16, #8
        store_le32(trampoline + 4, 0xd61f'0200);  // br x16
        store_le64(trampoline + 8, target);
        with_context_lazy([&] { return ipa::fmt("write trampoline at {:#x}", address); },
                          [&] { memory.write(address, BytesView(trampoline, 16)); });
    }
    for (const auto& [address, value] : slots) {
        uint8_t bytes[8];
        store_le64(bytes, value);
        with_context_lazy([&] { return ipa::fmt("write shared-cache slot at {:#x}", address); },
                          [&] { memory.write(address, BytesView(bytes, 8)); });
    }
}

}  // namespace ipa::sap::prelinked
