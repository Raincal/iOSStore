// APFS reader over a small (unsealed) image made with
//   ditto --noclone --hfsCompression ...   (decmpfs-compressed big.txt)
//   hdiutil create -srcfolder src -fs APFS -volname Fixture -layout NONE -size 4m
//   hdiutil convert -format UDTO   (raw container), stored zlib-compressed.
// The pinned restore images (sealed volumes) are covered by the network test.

#include <algorithm>
#include <cstring>

#include "assets/apfs.h"
#include "core/compress.h"
#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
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

Bytes fixture_image() {
    Bytes packed = fs::read_file(ipa::test::data_path("assets/apfs_fixture.img.zz"));
    return compress::inflate(packed, compress::Format::Zlib, 8 << 20);
}

bool has_entry(const std::vector<ApfsDirEntry>& entries, const std::string& name,
               ApfsEntryKind kind) {
    return std::any_of(entries.begin(), entries.end(), [&](const ApfsDirEntry& entry) {
        return entry.name == name && entry.kind == kind;
    });
}

}  // namespace

TEST(apfs_fletcher64_verifies_object_headers) {
    Bytes image = fixture_image();
    BytesView superblock = BytesView(image).first(4096);
    CHECK(std::memcmp(superblock.data() + 32, "NXSB", 4) == 0);
    CHECK(apfs_verify_object(superblock));
    CHECK_EQ(le64(superblock.data()), apfs_fletcher64(superblock.subspan(8)));
    Bytes tampered(superblock.begin(), superblock.end());
    tampered[100] ^= 1;
    CHECK(!apfs_verify_object(tampered));
    CHECK(!apfs_verify_object(Bytes(4096, 0)));
}

TEST(apfs_reads_directories_compressed_files_xattrs_and_symlinks) {
    auto image = std::make_shared<MemoryRandomAccess>(fixture_image());
    ApfsVolume volume = ApfsVolume::open(image);
    CHECK_EQ(volume.volume_info().name, std::string("Fixture"));
    CHECK_EQ(volume.volume_info().block_size, uint32_t(4096));

    auto root = volume.list_directory("/");
    CHECK(has_entry(root, "dir", ApfsEntryKind::Directory));
    CHECK(has_entry(root, "link", ApfsEntryKind::Symlink));
    auto dir = volume.list_directory("/dir");
    CHECK(has_entry(dir, "big.txt", ApfsEntryKind::File));
    CHECK(has_entry(dir, "small.txt", ApfsEntryKind::File));
    CHECK(has_entry(dir, "sub", ApfsEntryKind::Directory));

    ApfsFileStat big = volume.stat("/dir/big.txt");
    CHECK_EQ(big.size, uint64_t(249715));
    CHECK(big.compression.has_value());
    Bytes contents = volume.read_file("/dir/big.txt");
    CHECK_EQ(crypto::sha256_hex(contents),
             std::string("8d2587549e63f10691a7aef601d803ba6e57d5bc8f1b1e0e4218b9a880e10d61"));
    CHECK_EQ(crypto::sha256_hex(volume.read_file("/dir/small.txt")),
             std::string("a40c92e3281895df65abe92c829631e6475c62f2e35367409b9256ee5a1443bc"));
    CHECK_EQ(crypto::sha256_hex(volume.read_file("/dir/sub/rand.bin")),
             std::string("f36d549051f49827f087f51361d5a8d3b2a26c3c3196db386ad73df56516afa9"));
    auto xattr = volume.get_xattr("/dir/sub/rand.bin", "com.example.test");
    CHECK(xattr.has_value());
    CHECK_EQ(to_string(*xattr), std::string("value"));
    CHECK(!volume.get_xattr("/dir/sub/rand.bin", "com.example.absent").has_value());
    CHECK(volume.stat("/link").kind == ApfsEntryKind::Symlink);
    CHECK(volume.exists("/dir/sub"));
    CHECK(!volume.exists("/dir/missing"));
    CHECK_EQ(error_text([&] { volume.stat("/missing"); }), std::string("file not found: missing"));  // component name, as in the Rust apfs crate
    CHECK(error_text([&] { volume.list_directory("/dir/big.txt"); }).starts_with("not a directory"));
}

TEST(apfs_rejects_images_without_a_container) {
    auto zeros = std::make_shared<MemoryRandomAccess>(Bytes(64 * 1024, 0));
    CHECK_THROWS(ApfsVolume::open(zeros));
    Bytes image = fixture_image();
    image.resize(8192);  // superblock only, no checkpoint/omap
    CHECK_THROWS(ApfsVolume::open(std::make_shared<MemoryRandomAccess>(image)));
}
