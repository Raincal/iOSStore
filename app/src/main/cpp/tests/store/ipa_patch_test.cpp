// Port of ipa_patch.rs tests (synthetic IPAs; repack layout, ZIP64, SINFs).
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/compress.h"
#include "core/operation.h"
#include "store/ipa_patch.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

const char* kInfo = R"(<plist version="1.0"><dict><key>CFBundleExecutable</key><string>App</string></dict></plist>)";

struct Member {
    std::string name;
    Bytes data;
    zip::FileOptions options = {};
};

void write_members(const std::string& path, const std::vector<Member>& members) {
    fs::File file = fs::File::create(path, 0644);
    zip::Writer writer(file);
    for (const Member& member : members) {
        writer.start_file(member.name, member.options);
        writer.write(member.data);
    }
    writer.finish();
}

Bytes manifest_plist(std::string_view sinf_path, size_t large = 0) {
    Plist manifest = Plist::dictionary();
    manifest.set("SinfPaths", Plist(Plist::Array{Plist(std::string(sinf_path))}));
    if (large) manifest.set("LargeMetadata", Plist(std::string(large, 'x')));
    return manifest.to_xml();
}

// source(manifest) plus appended members (like ZipWriter::new_append).
std::string source(std::optional<std::string> manifest = std::nullopt, std::vector<Member> appended = {},
                   std::string directory = test::temp_dir()) {
    std::string path = fs::join(directory, "source.ipa");
    std::vector<Member> members;
    members.push_back({"Payload/App.app/Info.plist", to_bytes(kInfo)});
    if (manifest) members.push_back({"Payload/App.app/SC_Info/Manifest.plist", manifest_plist(*manifest)});
    members.push_back({"Payload/App.app/App", to_bytes("executable")});
    for (Member& member : appended) members.push_back(std::move(member));
    write_members(path, members);
    return path;
}

Plist mobile_sinf(Bytes data = to_bytes("ticket")) {
    Plist value = Plist::dictionary();
    value.set("sinf", Plist(std::move(data)));
    return value;
}

Plist empty_metadata() { return Plist::dictionary(); }

std::string read_member(const std::string& path, std::string_view name) {
    zip::Archive archive = zip::Archive::open_file(path);
    return to_string(archive.read(name));
}

bool has_member(const std::string& path, std::string_view name) {
    return zip::Archive::open_file(path).find(name).has_value();
}

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error& error) {
        return error.full();
    }
    return "<no error>";
}

std::pair<Bytes, Bytes> zip_extras(const std::string& path, std::string_view name) {
    zip::Archive archive = zip::Archive::open_file(path);
    size_t index = *archive.find(name);
    return {archive.local_extra(index), archive.entry(index).central_extra};
}

}  // namespace

TEST(patch_desktop_publication_never_replaces_an_existing_ipa) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    std::string output = fs::join(directory, "existing.ipa");
    write_text(output, "original package");
    std::string error = error_of([&] {
        op::Operation().with_transfer_identity("fixture")->run(
            [&] { patch_ipa(input, output, empty_metadata(), "fixture", {}, {}); });
    });
    CHECK(error.find("publish patched IPA") != std::string::npos);
    CHECK_EQ(read_text(output), "original package");
}

TEST(patch_new_ipa_uses_normal_file_mode_and_replacement_keeps_existing_mode) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    std::string control = fs::join(directory, "control");
    int fd = ::open(control.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);
    ::close(fd);
    uint32_t new_mode = fs::metadata(control)->mode & 0777;
    patch_ipa(input, output, empty_metadata(), "account", {}, {});
    CHECK_EQ_V(fs::metadata(output)->mode & 0777, new_mode);
    ::chmod(output.c_str(), 0640);
    patch_ipa(input, output, empty_metadata(), "account", {}, {});
    CHECK_EQ_V(fs::metadata(output)->mode & 0777, 0640u);
}

TEST(patch_patches_sinf_with_large_info_or_manifest_plist) {
    for (bool large_manifest : {false, true}) {
        std::string directory = test::temp_dir();
        std::string input = fs::join(directory, "source.ipa");
        Plist info = Plist::dictionary();
        info.set("CFBundleExecutable", Plist(std::string("App")));
        if (!large_manifest) info.set("LargeMetadata", Plist(std::string(4 * 1024 * 1024, 'x')));
        std::vector<Member> members = {{"Payload/App.app/Info.plist", info.to_xml()}};
        if (large_manifest)
            members.push_back({"Payload/App.app/SC_Info/Manifest.plist", manifest_plist("SC_Info/Custom.sinf", 4 * 1024 * 1024)});
        write_members(input, members);
        std::string output = fs::join(directory, "patched.ipa");
        patch_ipa(input, output, empty_metadata(), "account@example.test", {}, {mobile_sinf()});
        CHECK_EQ(read_member(output, large_manifest ? "Payload/App.app/SC_Info/Custom.sinf" : "Payload/App.app/SC_Info/App.sinf"),
                 "ticket");
    }
}

TEST(patch_preserves_distinct_local_and_central_zip_extras) {
    std::string directory = test::temp_dir();
    std::string input = fs::join(directory, "source.ipa");
    Member member{"Payload/App.app/App", to_bytes("executable")};
    member.options.local_extra = {0xfe, 0xca, 3, 0, 1, 2, 3};
    member.options.central_extra = {0xef, 0xbe, 3, 0, 4, 5, 6};
    write_members(input, {member});
    auto before = zip_extras(input, "Payload/App.app/App");
    CHECK(before.first != before.second);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {});
    auto after = zip_extras(output, "Payload/App.app/App");
    CHECK(after == before);
}

TEST(patch_finds_original_info_plist_name_under_unicode_path_alias) {
    std::string directory = test::temp_dir();
    std::string input = fs::join(directory, "source.ipa");
    Member member{"Payload/A.app/Info.plist",
                  to_bytes(R"(<plist version="1.0"><dict><key>CFBundleExecutable</key><string>A</string></dict></plist>)")};
    Bytes unicode_path = {0x75, 0x70, 0, 0, 1};
    put_le32(unicode_path, 0xdfd601cbu);
    std::string alias = "Payload/B.app/Other.plist";
    unicode_path.insert(unicode_path.end(), alias.begin(), alias.end());
    store_le16(&unicode_path[2], uint16_t(unicode_path.size() - 4));
    member.options.central_extra = unicode_path;
    write_members(input, {member});
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account@example.test", {}, {mobile_sinf()});
    CHECK(has_member(output, "Payload/A.app/SC_Info/A.sinf"));
}

TEST(patch_writes_metadata_artwork_and_manifest_sinf) {
    std::string directory = test::temp_dir();
    std::string input = source("SC_Info/Custom.sinf", {}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    Plist metadata = Plist::dictionary();
    metadata.set("itemId", Plist(int64_t(42)));
    patch_ipa(input, output, metadata, "person@example.test", view(std::string_view("artwork")), {mobile_sinf()});
    CHECK_EQ(read_member(output, "Payload/App.app/App"), "executable");
    CHECK_EQ(read_member(output, "iTunesArtwork"), "artwork");
    Plist written = Plist::parse(view(read_member(output, "iTunesMetadata.plist")));
    CHECK_EQ_V(*written.get("apple-id")->as_string(), "person@example.test");
    CHECK_EQ_V(*written.get("userName")->as_string(), "person@example.test");
    CHECK_EQ_V(*written.get("itemId")->as_integer(), int64_t(42));
    CHECK(read_member(output, "iTunesMetadata.plist").starts_with("bplist00"));
    CHECK_EQ(read_member(output, "Payload/App.app/SC_Info/Custom.sinf"), "ticket");
}

TEST(patch_replaces_existing_store_metadata) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {{"iTunesMetadata.plist", to_bytes("old metadata")}}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "new@example.com", {}, {});
    Plist written = Plist::parse(view(read_member(output, "iTunesMetadata.plist")));
    CHECK_EQ_V(*written.get("apple-id")->as_string(), "new@example.com");
}

TEST(patch_replaces_existing_artwork_and_sinf) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt,
                               {{"iTunesArtwork", to_bytes("old artwork")},
                                {"Payload/App.app/SC_Info/App.sinf", to_bytes("old ticket")}},
                               directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "new@example.com", view(std::string_view("new artwork")), {mobile_sinf()});
    zip::Archive archive = zip::Archive::open_file(output);
    for (auto [name, expected] : std::vector<std::pair<std::string, std::string>>{
             {"iTunesArtwork", "new artwork"}, {"Payload/App.app/SC_Info/App.sinf", "ticket"}}) {
        CHECK_EQ(to_string(archive.read(name)), expected);
        size_t count = 0;
        for (const zip::Entry& entry : archive.entries()) count += entry.name == name;
        CHECK_EQ(count, size_t(1));
    }
}

TEST(patch_repacks_deflated_entries_for_streaming_without_orphan_headers) {
    std::string directory = test::temp_dir();
    std::string input = fs::join(directory, "source.ipa");
    write_members(input, {{"Payload/App.app/Info.plist", to_bytes(kInfo)},
                          {"Payload/App.app/App", Bytes(16384, 'A')},
                          {"iTunesMetadata.plist", to_bytes("old metadata")}});
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {});
    zip::Archive archive = zip::Archive::open_file(output);
    CHECK_EQ(archive.size(), size_t(3));
    struct Header {
        uint64_t start, data_start, size;
        uint16_t method;
        uint64_t central;
    };
    std::vector<Header> headers;
    for (size_t i = 0; i < archive.size(); ++i) {
        const zip::Entry& entry = archive.entry(i);
        headers.push_back({entry.header_start, archive.data_start(i), entry.compressed_size, entry.method,
                           entry.central_header_start});
    }
    std::sort(headers.begin(), headers.end(), [](const Header& a, const Header& b) { return a.start < b.start; });
    CHECK_EQ(headers[0].start, uint64_t(0));
    Bytes data = fs::read_file(output);
    for (size_t i = 0; i < headers.size(); ++i) {
        const Header& header = headers[i];
        bool uses_descriptor = (le16(&data[header.start + 6]) & 8) != 0;
        CHECK_EQ(uses_descriptor, header.method == zip::kDeflated);
        uint64_t end = header.data_start + header.size;
        if (uses_descriptor) CHECK_EQ(le32(&data[end]), 0x08074b50u);
        uint64_t next = end + (uses_descriptor ? 16 : 0);
        CHECK_EQ(next, i + 1 < headers.size() ? headers[i + 1].start : headers[0].central);
    }
    CHECK(to_bytes(read_member(output, "Payload/App.app/App")) == Bytes(16384, 'A'));
}

TEST(patch_clears_existing_stored_descriptors_and_inlines_sizes) {
    // Streamed (data descriptor) stored entry, like ZipWriter::new_stream.
    std::string directory = test::temp_dir();
    std::string input = fs::join(directory, "source.ipa");
    std::string name = "Payload/App.app/Info.plist";
    Bytes body = to_bytes(kInfo);
    uint32_t crc = compress::crc32(body);
    Bytes data;
    put_le32(data, 0x04034b50);
    put_le16(data, 20);
    put_le16(data, 8);
    put_le16(data, 0);
    put_le16(data, 0);
    put_le16(data, 0x21);
    put_le32(data, 0);
    put_le32(data, 0);
    put_le32(data, 0);
    put_le16(data, uint16_t(name.size()));
    put_le16(data, 0);
    data.insert(data.end(), name.begin(), name.end());
    data.insert(data.end(), body.begin(), body.end());
    put_le32(data, 0x08074b50);
    put_le32(data, crc);
    put_le32(data, uint32_t(body.size()));
    put_le32(data, uint32_t(body.size()));
    uint32_t central = uint32_t(data.size());
    put_le32(data, 0x02014b50);
    put_le16(data, 0x0314);
    put_le16(data, 20);
    put_le16(data, 8);
    put_le16(data, 0);
    put_le16(data, 0);
    put_le16(data, 0x21);
    put_le32(data, crc);
    put_le32(data, uint32_t(body.size()));
    put_le32(data, uint32_t(body.size()));
    put_le16(data, uint16_t(name.size()));
    put_le16(data, 0);
    put_le16(data, 0);
    put_le16(data, 0);
    put_le16(data, 0);
    put_le32(data, 0100644u << 16);
    put_le32(data, 0);
    data.insert(data.end(), name.begin(), name.end());
    uint32_t central_size = uint32_t(data.size()) - central;
    put_le32(data, 0x06054b50);
    put_le16(data, 0);
    put_le16(data, 0);
    put_le16(data, 1);
    put_le16(data, 1);
    put_le32(data, central_size);
    put_le32(data, central);
    put_le16(data, 0);
    fs::write_file(input, data);
    CHECK_EQ(read_member(input, name), kInfo);

    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {});
    zip::Archive archive = zip::Archive::open_file(output);
    size_t index = *archive.find(name);
    const zip::Entry& entry = archive.entry(index);
    uint64_t end = archive.data_start(index) + entry.compressed_size;
    Bytes patched = fs::read_file(output);
    const uint8_t* local = &patched[entry.header_start];
    CHECK_EQ(le16(local + 6) & 8, 0);
    CHECK_EQ(le32(local + 14), entry.crc32);
    CHECK_EQ(uint64_t(le32(local + 18)), entry.compressed_size);
    CHECK_EQ(uint64_t(le32(local + 22)), entry.compressed_size);
    CHECK_EQ(le32(&patched[end]), 0x04034b50u);
}

TEST(patch_repacks_prefixed_archive_without_copying_prefix) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    std::string prefixed = fs::join(directory, "prefixed.ipa");
    Bytes data = to_bytes("launcher prefix");
    Bytes original = fs::read_file(input);
    data.insert(data.end(), original.begin(), original.end());
    fs::write_file(prefixed, data);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(prefixed, output, empty_metadata(), "account", {}, {});
    CHECK_EQ(le32(fs::read_file(output).data()), 0x04034b50u);
    CHECK_EQ(read_member(output, "Payload/App.app/App"), "executable");
}

TEST(patch_repacks_zip64_directory_and_entry_offset_without_stale_metadata) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    Bytes data = fs::read_file(input);
    size_t end = data.size() - 22;
    CHECK_EQ(le32(&data[end]), 0x06054b50u);
    size_t central_offset = le32(&data[end + 16]);
    size_t original_central_size = le32(&data[end + 12]);
    size_t name_len = le16(&data[central_offset + 28]);
    CHECK_EQ(int(le16(&data[central_offset + 30])), 0);
    store_le16(&data[central_offset + 30], 12);
    store_le32(&data[central_offset + 42], UINT32_MAX);
    size_t inserted_at = central_offset + 46 + name_len;
    Bytes offset_extra;
    put_le16(offset_extra, 1);
    put_le16(offset_extra, 8);
    put_le64(offset_extra, 0);
    data.insert(data.begin() + long(inserted_at), offset_extra.begin(), offset_extra.end());
    size_t new_end = end + 12;
    Bytes ordinary_end(data.begin() + long(new_end), data.end());
    data.resize(new_end);
    uint64_t zip64_end_offset = data.size();
    put_le32(data, 0x06064b50);
    put_le64(data, 44);
    put_le16(data, 45);
    put_le16(data, 45);
    put_le32(data, 0);
    put_le32(data, 0);
    put_le64(data, 2);
    put_le64(data, 2);
    put_le64(data, original_central_size + 12);
    put_le64(data, central_offset);
    put_le32(data, 0x07064b50);
    put_le32(data, 0);
    put_le64(data, zip64_end_offset);
    put_le32(data, 1);
    store_le16(&ordinary_end[8], UINT16_MAX);
    store_le16(&ordinary_end[10], UINT16_MAX);
    store_le32(&ordinary_end[12], UINT32_MAX);
    store_le32(&ordinary_end[16], UINT32_MAX);
    data.insert(data.end(), ordinary_end.begin(), ordinary_end.end());
    std::string zip64_input = fs::join(directory, "zip64.ipa");
    fs::write_file(zip64_input, data);
    CHECK_EQ(zip::Archive::open_file(zip64_input).size(), size_t(2));

    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(zip64_input, output, empty_metadata(), "account", {}, {});
    zip::Archive archive = zip::Archive::open_file(output);
    CHECK_EQ(archive.size(), size_t(3));
    CHECK_EQ(to_string(archive.read("Payload/App.app/App")), "executable");
    CHECK_EQ(archive.entry(0).header_start, uint64_t(0));
    CHECK(archive.entry(0).central_extra.empty());
}

TEST(patch_uses_info_executable_and_rejects_unsafe_manifest_without_publishing) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {mobile_sinf()});
    CHECK(has_member(output, "Payload/App.app/SC_Info/App.sinf"));
    std::string unsafe_input = source("../../outside.sinf");
    std::string bad_output = fs::join(directory, "bad.ipa");
    CHECK(error_of([&] { patch_ipa(unsafe_input, bad_output, empty_metadata(), "account", {}, {mobile_sinf()}); }) !=
          "<no error>");
    CHECK(!fs::exists(bad_output));
}

TEST(patch_accepts_empty_sinf_data_with_and_without_manifest) {
    for (std::optional<std::string> manifest : {std::optional<std::string>("SC_Info/Custom.sinf"), std::optional<std::string>()}) {
        std::string directory = test::temp_dir();
        std::string input = source(manifest, {}, directory);
        std::string output = fs::join(directory, "patched.ipa");
        patch_ipa(input, output, empty_metadata(), "account", {}, {mobile_sinf({})});
        zip::Archive archive = zip::Archive::open_file(output);
        auto index = archive.find("Payload/App.app/" + manifest.value_or("SC_Info/App.sinf"));
        CHECK(index.has_value());
        CHECK_EQ(archive.entry(*index).size, uint64_t(0));
    }
}

TEST(patch_accepts_omitted_sinf_data_as_empty) {
    std::string directory = test::temp_dir();
    std::string input = source(std::nullopt, {}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {Plist::dictionary()});
    zip::Archive archive = zip::Archive::open_file(output);
    CHECK_EQ(archive.entry(*archive.find("Payload/App.app/SC_Info/App.sinf")).size, uint64_t(0));
}

TEST(patch_ignores_manifest_from_a_different_app_bundle) {
    std::string directory = test::temp_dir();
    std::string input = source(
        std::nullopt,
        {{"Payload/Other.app/SC_Info/Manifest.plist",
          to_bytes(R"(<plist version="1.0"><dict><key>SinfPaths</key><array><string>SC_Info/Other.sinf</string></array></dict></plist>)")}},
        directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account", {}, {mobile_sinf()});
    CHECK(has_member(output, "Payload/App.app/SC_Info/App.sinf"));
    CHECK(!has_member(output, "Payload/App.app/SC_Info/Other.sinf"));
}

TEST(patch_rejects_publishing_ipa_when_manifest_sinf_is_missing_and_store_omitted_sinfs) {
    std::string directory = test::temp_dir();
    std::string input = source("SC_Info/Custom.sinf", {}, directory);
    std::string output = fs::join(directory, "broken.ipa");
    try {
        patch_ipa(input, output, empty_metadata(), "account@example.test", {}, {});
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::LicenseRequired));
    }
    CHECK(!fs::exists(output));
}

TEST(patch_allows_empty_store_sinfs_when_manifest_sinf_already_exists_in_archive) {
    std::string directory = test::temp_dir();
    std::string input = source("SC_Info/Custom.sinf", {{"Payload/App.app/SC_Info/Custom.sinf", to_bytes("embedded-ticket")}}, directory);
    std::string output = fs::join(directory, "patched.ipa");
    patch_ipa(input, output, empty_metadata(), "account@example.test", {}, {});
    CHECK(fs::exists(output));
    CHECK_EQ(read_member(output, "Payload/App.app/SC_Info/Custom.sinf"), "embedded-ticket");
}
