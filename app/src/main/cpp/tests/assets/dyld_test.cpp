// Split dyld cache index / member parsing and export-trie decoding.

#include <cstring>

#include "assets/dyld_cache.h"
#include "assets/dyld_export.h"
#include "core/error.h"
#include "core/io.h"
#include "tests/test.h"

using namespace ipa;
using namespace ipa::assets::detail;

namespace {

std::string error_text(const std::function<void()>& body) {
    try {
        body();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

}  // namespace

TEST(dyld_reads_subcache_and_image_index) {
    Bytes bytes(700, 0);
    std::memcpy(bytes.data(), "dyld_v1  arm64e", 15);
    store_le32(&bytes[392], 568);
    store_le32(&bytes[396], 1);
    store_le32(&bytes[448], 624);
    store_le32(&bytes[452], 1);
    std::memset(&bytes[568], 7, 16);
    std::memcpy(&bytes[592], ".1", 2);
    store_le64(&bytes[624], 0x1234);
    store_le32(&bytes[648], 656);
    std::memcpy(&bytes[656], "/app\0", 5);
    MemoryRandomAccess reader(bytes);
    PrimaryIndex index = PrimaryIndex::read(reader);
    CHECK_EQ(index.subcaches.size(), size_t(1));
    CHECK_EQ(index.subcaches[0].suffix, std::string(".1"));
    const SubcacheEntry* candidate = index.candidate_for_address(0x1000, 0x1234);
    CHECK(candidate != nullptr);
    CHECK_EQ(candidate->suffix, std::string(".1"));
    CHECK(index.image_address("/app") == std::optional<uint64_t>(0x1234));
    CHECK(!index.image_address("/other").has_value());
}

TEST(dyld_reads_member_mapping_and_rejects_out_of_range_mapping) {
    Bytes bytes(700, 0);
    std::memcpy(bytes.data(), "dyld_v1  arm64e", 15);
    store_le32(&bytes[312], 568);
    store_le32(&bytes[316], 1);
    store_le64(&bytes[568], 0x1000);
    store_le64(&bytes[576], 100);
    store_le64(&bytes[584], 600);
    {
        MemoryRandomAccess reader(bytes);
        MemberHeader member = MemberHeader::read(reader);
        const DyldMapping* mapping = member.mapping_for_address(0x1030);
        CHECK(mapping != nullptr);
        CHECK_EQ(mapping->file_offset, uint64_t(600));
        CHECK(member.mapping_for_address(0x2000) == nullptr);
    }
    store_le64(&bytes[576], 101);
    MemoryRandomAccess reader(bytes);
    CHECK_THROWS(MemberHeader::read(reader));
    Bytes wrong_magic = bytes;
    wrong_magic[0] = 'x';
    MemoryRandomAccess wrong(wrong_magic);
    CHECK_THROWS(MemberHeader::read(wrong));
}

TEST(dyld_export_decodes_reexport_node) {
    // Root terminal: re-export "foo" from ordinal 1, followed by no children.
    const Bytes trie = {8, 8, 1, 'f', 'o', 'o', 0, 0, 0, 0};
    std::vector<ExportSymbol> symbols = read_reexports(trie, 0x1000);
    CHECK_EQ(symbols.size(), size_t(1));
    CHECK(symbols[0].name == Bytes({0, 'f', 'o', 'o'}));
    CHECK_EQ(symbols[0].kind, uint8_t(0x0b));
}

TEST(dyld_export_decodes_regular_exports_and_rejects_cycles) {
    // Root: edges "_a" -> 14 (regular), "_b" -> 18 (thread-local), "_c" -> 22 (absolute).
    // Only non-regular kinds and re-exports are re-emitted (regular exports stay
    // in the copied LC_DYLD_EXPORTS_TRIE).
    const Bytes trie = {0,    3,    '_', 'a', 0, 14, '_', 'b', 0, 18, '_', 'c', 0, 22,
                        2,    0,    0x10, 0,  2, 1,  0x20, 0,  2, 2,  0x30, 0};
    std::vector<ExportSymbol> symbols = read_reexports(trie, 0x1000);
    CHECK_EQ(symbols.size(), size_t(2));
    CHECK(symbols[0].name == Bytes({'_', 'b', 0}));
    CHECK_EQ(symbols[0].value, uint64_t(0x1020));
    CHECK(symbols[1].name == Bytes({'_', 'c', 0}));
    CHECK_EQ(symbols[1].value, uint64_t(0x30));
    CHECK(read_reexports(Bytes{}, 0).empty());
    const Bytes cycle = {0, 1, 'x', 0, 0};
    CHECK_EQ(error_text([&] { read_reexports(cycle, 0); }),
             std::string("invalid dyld export trie graph"));
    const Bytes truncated = {0x80};
    CHECK_EQ(error_text([&] { read_reexports(truncated, 0); }),
             std::string("truncated dyld ULEB128"));
    const Bytes unterminated = {8, 8, 1, 'f', 'o', 'o'};
    CHECK_THROWS(read_reexports(unterminated, 0));
}
