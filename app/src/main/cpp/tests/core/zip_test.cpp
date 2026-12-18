// core/zip: reader and writer differential tests against the zip crate 9.1.2,
// Info-ZIP and CPython's zipfile.
//
// tests/data/core/zip/*.zip were produced by /usr/bin/zip, python3 zipfile (incl.
// data descriptors, forced ZIP64 local headers, DOS attributes, prepended data)
// and the Rust zip crate (scratch crate `zipgen write`). rust_view.tsv is the zip
// crate's view of each archive (`zipgen dump`): entry metadata, raw central extra,
// data_start, unix_mode and the CRC/length of the decompressed content.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <fstream>
#include <random>

#include "core/bytes.h"
#include "core/compress.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/io.h"
#include "core/strings.h"
#include "core/zip.h"
#include "tests/test.h"

using namespace ipa;

namespace {

std::string fixture(const std::string& name) { return ipa::test::data_path("core/zip/" + name); }

// Same generator as zipgen's payload() (xorshift32).
Bytes payload(size_t length, uint32_t seed, bool compressible) {
    uint32_t s = seed * 2654435761u + 1;
    Bytes out(length);
    for (auto& byte : out) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        byte = compressible ? uint8_t("abcdefgh"[s % 8]) : uint8_t(s);
    }
    return out;
}

bool have_tool(const char* path) { return ::access(path, X_OK) == 0; }

std::string shell_quote(const std::string& text) {
    std::string out = "'";
    for (char c : text) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    return out + "'";
}

// Validates an archive with CPython's zipfile (CRC of every member) and Info-ZIP.
void validate_with_tools(const std::string& path) {
    if (have_tool("/usr/bin/python3")) {
        std::string command =
            "/usr/bin/python3 -I -c 'import sys,zipfile; z=zipfile.ZipFile(sys.argv[1]); "
            "sys.exit(1 if z.testzip() else 0)' " + shell_quote(path) + " >/dev/null 2>&1";
        if (std::system(command.c_str()) != 0) throw ipa::test::Failure{"python zipfile rejected " + path};
    }
    if (have_tool("/usr/bin/unzip")) {
        std::string command = "/usr/bin/unzip -tqq " + shell_quote(path) + " >/dev/null 2>&1";
        if (std::system(command.c_str()) != 0) throw ipa::test::Failure{"unzip -t rejected " + path};
    }
    // Optional: export for manual verification with the Rust zip crate (zipgen dump).
    // Large (sparse) archives are moved instead; the caller must not use them afterwards.
    if (const char* dir = std::getenv("IPA_ZIP_EXPORT_DIR")) {
        std::string target = fs::join(dir, fs::file_name(path));
        if (fs::metadata(path)->size < (64u << 20)) fs::write_file(target, fs::read_file(path), 0644);
        else fs::rename(path, target);
    }
}

Bytes read_all(Reader& reader) { return reader.read_to_end(); }

uint32_t crc_of(BytesView data) { return compress::crc32(data); }

// Replays zipgen's ops() with ipa::zip::Writer.
void write_ops(const std::string& path) {
    fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    zip::Writer writer(file);
    zip::FileOptions stored;
    stored.method = zip::kStored;
    writer.start_file("README.txt", stored);
    writer.write(view(std::string_view("hello")));
    zip::FileOptions dir = stored;
    dir.unix_mode = 0755;
    writer.add_directory("Payload", dir);
    zip::FileOptions dated = stored;
    dated.modified.time = uint16_t(7 << 11 | 8 << 5 | 10 / 2);
    dated.modified.date = uint16_t((2024 - 1980) << 9 | 5 << 5 | 6);
    writer.start_file("Payload/App.app/Info.plist", dated);
    writer.write(payload(3000, 1, true));
    writer.start_file("Payload/App.app/\xc3\x9cn\xc3\xaf" "code.txt", stored);
    writer.write(view(std::string_view("unicode \xf0\x9f\x98\x80")));
    zip::FileOptions large = stored;
    large.large_file = true;
    writer.start_file("big-flag.bin", large);
    writer.write(payload(100, 2, false));
    zip::FileOptions extra = stored;
    extra.unix_mode = 0600;
    extra.local_extra = {0x55, 0x54, 5, 0, 1, 0x10, 0x20, 0x30, 0x40};
    extra.central_extra = {0x75, 0x78, 11, 0, 1, 4, 0xf5, 1, 0, 0, 4, 0x14, 0, 0, 0};
    writer.start_file("with-extra", extra);
    writer.write(view(std::string_view("extra fields")));
    writer.start_file("empty", stored);
    zip::FileOptions exec = stored;
    exec.unix_mode = 0755;
    writer.start_file("exec", exec);
    writer.write(view(std::string_view("#!/bin/sh\n")));
    zip::FileOptions both = stored;
    both.large_file = true;
    both.unix_mode = 0755;  // zip crate default directory permissions
    both.local_extra = {0xfe, 0xca, 7, 0, 9, 9, 9, 9, 9, 9, 9};
    writer.add_directory("Payload/App.app/", both);
    writer.finish("archive comment");
}

struct ViewEntry {
    std::vector<std::string> f;
};

}  // namespace

TEST(zip_reads_foreign_archives_like_the_zip_crate) {
    std::ifstream in(fixture("rust_view.tsv"));
    CHECK(in.good());
    std::string line;
    std::optional<zip::Archive> archive;
    size_t index = 0;
    int entries = 0, archives = 0;
    while (std::getline(in, line)) {
        auto f = str::split(line, '\t');
        if (f[0] == "archive") {
            CHECK(!archive || index == archive->size());
            archive.emplace(zip::Archive::open_file(fixture(f[1])));
            CHECK_EQ(archive->size(), size_t(std::stoul(f[2])));
            CHECK_EQ(hex_lower(archive->archive_comment()), f.size() > 3 ? f[3] : std::string());
            index = 0;
            ++archives;
            continue;
        }
        CHECK_EQ(f[0], std::string("entry"));
        const zip::Entry& e = archive->entry(index);
        std::string context = f[1];
        CHECK_EQ(hex_lower(view(e.name)), f[1]);
        CHECK_EQ(std::to_string(e.version_made_by), f[2]);
        CHECK_EQ(std::to_string(e.version_needed), f[3]);
        CHECK_EQ(std::to_string(e.flags), f[4]);
        CHECK_EQ(std::to_string(e.method), f[5]);
        CHECK_EQ(std::format("{:08x}", e.crc32), f[6]);
        CHECK_EQ(std::to_string(e.compressed_size), f[7]);
        CHECK_EQ(std::to_string(e.size), f[8]);
        CHECK_EQ(std::to_string(e.header_start), f[9]);
        CHECK_EQ(std::to_string(e.central_header_start), f[10]);
        CHECK_EQ(std::to_string(archive->data_start(index)), f[11]);
        auto mode = e.unix_mode();
        CHECK_EQ(mode ? std::to_string(*mode) : std::string("-"), f[12]);
        CHECK_EQ(std::to_string(e.external_attributes), f[13]);
        CHECK_EQ(std::to_string(e.modified.time), f[14]);
        CHECK_EQ(std::to_string(e.modified.date), f[15]);
        CHECK_EQ(hex_lower(e.central_extra), f[16]);
        CHECK_EQ(e.is_dir(), str::contains(e.name, "/") && e.name.back() == '/');
        CHECK(archive->find(e.name).has_value());
        if (f[17] != "error") {
            auto reader = archive->open(index);
            Bytes content = read_all(*reader);
            CHECK_EQ(std::format("{:08x}", crc_of(content)), f[17]);
            CHECK_EQ(std::to_string(content.size()), f[18]);
            CHECK(archive->read(index) == content);
            CHECK(archive->read(e.name) == content);
            auto raw = archive->open_raw(index);
            CHECK_EQ(uint64_t(read_all(*raw).size()), e.compressed_size);
        }
        ++index;
        ++entries;
    }
    CHECK_EQ(archives, 9);
    CHECK(entries >= 50);
}

TEST(zip_local_extra_and_data_start) {
    // CPython writes the forced ZIP64 sizes only into the local header.
    zip::Archive python = zip::Archive::open_file(fixture("python.zip"));
    auto forced = python.find("zip64-forced.txt");
    CHECK(forced.has_value());
    Bytes local = python.local_extra(*forced);
    CHECK_EQ(local.size(), size_t(20));
    CHECK_EQ(read_le16(local, 0), uint16_t(1));
    CHECK_EQ(read_le64(local, 4), python.entry(*forced).size);
    CHECK(python.entry(*forced).central_extra.empty());
    CHECK_EQ(python.archive_comment(), to_bytes("python comment"));
    CHECK(!python.find("missing").has_value());
    CHECK_THROWS(python.read("missing"));
    // Info-ZIP local extras (UT with mtime+atime, ux) differ from the central ones.
    zip::Archive infozip = zip::Archive::open_file(fixture("infozip.zip"));
    for (size_t i = 0; i < infozip.size(); ++i) {
        Bytes extra = infozip.local_extra(i);
        CHECK(!extra.empty());
        CHECK_EQ(read_le16(extra, 0), uint16_t(0x5455));
        CHECK(extra != infozip.entry(i).central_extra);
        CHECK_EQ(infozip.data_start(i),
                 infozip.entry(i).header_start + 30 + infozip.entry(i).name.size() + extra.size());
    }
    auto link = infozip.find("Payload/App.app/link");
    CHECK(link.has_value());
    CHECK_EQ(*infozip.entry(*link).unix_mode() & 0170000u, 0120000u);
    CHECK_EQ(to_string(infozip.read(*link)), std::string("Info.plist"));
    // Prepended data (self-extracting style) is located through the CD size.
    zip::Archive prefixed = zip::Archive::open_file(fixture("prefixed.zip"));
    CHECK_EQ(prefixed.entry(0).header_start, uint64_t(38));
    CHECK_EQ(prefixed.central_directory_start(), python.central_directory_start() + 38);
    CHECK(prefixed.read("stored.bin") == python.read("stored.bin"));
}

TEST(zip_writer_is_byte_identical_to_the_zip_crate) {
    std::string dir = ipa::test::temp_dir();
    std::string path = fs::join(dir, "cpp_ops.zip");
    write_ops(path);
    Bytes ours = fs::read_file(path);
    Bytes theirs = fs::read_file(fixture("rust_ops.zip"));
    if (ours != theirs) {
        size_t i = 0;
        while (i < ours.size() && i < theirs.size() && ours[i] == theirs[i]) ++i;
        throw ipa::test::Failure{std::format("cpp_ops.zip differs from rust_ops.zip at byte {} (sizes {} / {})", i,
                                             ours.size(), theirs.size())};
    }
    validate_with_tools(path);
}

TEST(zip_writer_zip64_end_records_for_many_entries) {
    std::string dir = ipa::test::temp_dir();
    std::string path = fs::join(dir, "cpp_many.zip");
    {
        fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        zip::Writer writer(file);
        zip::FileOptions stored;
        stored.method = zip::kStored;
        for (uint32_t i = 0; i < 70000; ++i) {
            writer.start_file(std::format("f/{:05}", i), stored);
            uint8_t byte = uint8_t(i % 251);
            writer.write(&byte, 1);
        }
        writer.finish();
    }
    // zipgen many(): identical bytes (6370098 bytes, CRC-32 0x05c557aa).
    Bytes bytes = fs::read_file(path);
    CHECK_EQ(bytes.size(), size_t(6370098));
    CHECK_EQ(crc_of(bytes), 0x05c557aau);
    zip::Archive archive = zip::Archive::open_file(path);
    CHECK_EQ(archive.size(), size_t(70000));
    auto last = archive.find("f/69999");
    CHECK(last.has_value());
    CHECK(archive.read(*last) == Bytes{uint8_t(69999 % 251)});
    // ZIP64 archive behind prepended data: the end record is found next to the locator.
    Bytes prefixed = to_bytes("#!/bin/sh\nexit 0\n");
    append(prefixed, bytes);
    zip::Archive shifted(std::make_shared<MemoryRandomAccess>(std::move(prefixed)));
    CHECK_EQ(shifted.size(), size_t(70000));
    CHECK_EQ(shifted.entry(0).header_start, uint64_t(17));
    CHECK(shifted.read("f/12345") == Bytes{uint8_t(12345 % 251)});
    validate_with_tools(path);

    // CPython's own ZIP64 end records (> 65535 members).
    if (have_tool("/usr/bin/python3")) {
        std::string python_path = fs::join(dir, "python_many.zip");
        std::string command =
            "/usr/bin/python3 -I -c 'import sys,zipfile\nwith zipfile.ZipFile(sys.argv[1],\"w\") as z:\n"
            " [z.writestr(\"p/%05d\" % i, bytes([i % 7])) for i in range(66000)]' " +
            shell_quote(python_path);
        CHECK_EQ(std::system(command.c_str()), 0);
        zip::Archive python = zip::Archive::open_file(python_path);
        CHECK_EQ(python.size(), size_t(66000));
        CHECK(python.read("p/65999") == Bytes{uint8_t(65999 % 7)});
    }
}

TEST(zip_writer_deflate_round_trip_and_streaming) {
    std::string dir = ipa::test::temp_dir();
    std::string path = fs::join(dir, "cpp_deflate.zip");
    Bytes big = payload(1 << 18, 3, true);
    Bytes random = payload(20000, 4, false);
    {
        fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        zip::Writer writer(file);
        zip::FileOptions deflated;
        zip::FileOptions dir_options;
        dir_options.unix_mode = 0755;
        writer.add_directory("Payload/", dir_options);
        zip::FileOptions exec = deflated;
        exec.unix_mode = 0755;
        writer.start_file("Payload/A.app/A", exec);
        // Byte-at-a-time and large writes through the ipa::Writer adapter.
        for (size_t i = 0; i < 1000; ++i) writer.write(&big[i], 1);
        MemoryReader rest(BytesView(big).subspan(1000));
        ipa::copy(rest, writer.entry_writer());
        writer.start_file("Payload/A.app/random.bin", deflated);
        writer.write(random);
        writer.start_file("Payload/A.app/empty-deflated", deflated);
        zip::FileOptions stored;
        stored.method = zip::kStored;
        writer.start_file("stored.txt", stored);
        writer.write(view(std::string_view("stored data")));
        zip::FileOptions level0 = deflated;
        level0.level = 0;
        writer.start_file("level0", level0);
        writer.write(random);
        CHECK_THROWS(writer.start_file("stored.txt", stored));  // duplicate name
        writer.finish();
        CHECK_THROWS(writer.finish());
    }
    zip::Archive archive = zip::Archive::open_file(path);
    zip::Archive rust = zip::Archive::open_file(fixture("rust_deflate.zip"));
    CHECK_EQ(archive.size(), size_t(6));
    for (size_t i = 0; i < rust.size(); ++i) {
        const zip::Entry& theirs = rust.entry(i);
        auto index = archive.find(theirs.name);
        CHECK(index.has_value());
        const zip::Entry& ours = archive.entry(*index);
        CHECK_EQ(ours.crc32, theirs.crc32);
        CHECK_EQ(ours.size, theirs.size);
        CHECK_EQ(ours.method, theirs.method);
        CHECK_EQ(ours.version_made_by, theirs.version_made_by);
        CHECK_EQ(ours.version_needed, theirs.version_needed);
        CHECK_EQ(ours.external_attributes, theirs.external_attributes);
        CHECK_EQ(ours.flags, theirs.flags);
        CHECK(archive.read(*index) == rust.read(i));
    }
    CHECK(archive.read("Payload/A.app/A") == big);
    CHECK(archive.read("level0") == random);
    // Streaming reads in odd chunk sizes.
    auto reader = archive.open(*archive.find("Payload/A.app/A"));
    Bytes streamed;
    uint8_t buffer[777];
    for (;;) {
        size_t count = reader->read(buffer, sizeof buffer);
        if (count == 0) break;
        streamed.insert(streamed.end(), buffer, buffer + count);
    }
    CHECK(streamed == big);
    CHECK_EQ(reader->read(buffer, sizeof buffer), size_t(0));
    // Limits.
    CHECK_THROWS(archive.read("Payload/A.app/A", big.size() - 1));
    CHECK(archive.read("Payload/A.app/A", big.size()) == big);
    validate_with_tools(path);
}

TEST(zip_raw_copy_preserves_entries) {
    std::string dir = ipa::test::temp_dir();
    for (const char* name : {"rust_deflate.zip", "infozip.zip", "python_stream.zip", "prefixed.zip", "python.zip",
                             "python_dos.zip", "rust_ops.zip"}) {
        zip::Archive source = zip::Archive::open_file(fixture(name));
        std::string path = fs::join(dir, std::string("copy_") + name);
        {
            fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
            zip::Writer writer(file);
            for (size_t i = 0; i < source.size(); ++i) writer.raw_copy(source, i);
            CHECK_THROWS(writer.raw_copy(source, 0));  // duplicate name
            writer.raw_copy(source, 0, std::string_view("renamed-\xc3\xa9"));
            writer.finish(to_string(source.archive_comment()));
        }
        zip::Archive copy = zip::Archive::open_file(path);
        CHECK_EQ(copy.size(), source.size() + 1);
        CHECK(copy.archive_comment() == source.archive_comment());
        for (size_t i = 0; i <= source.size(); ++i) {
            size_t from = i == source.size() ? 0 : i;
            const zip::Entry& a = source.entry(from);
            const zip::Entry& b = copy.entry(i);
            if (i < source.size()) {
                CHECK_EQ(b.name, a.name);
                CHECK_EQ(b.flags, uint16_t(a.flags & ~8));
            } else {
                CHECK_EQ(b.name, std::string("renamed-\xc3\xa9"));
                CHECK((b.flags & 0x800) != 0);
            }
            CHECK_EQ(b.method, a.method);
            CHECK_EQ(b.crc32, a.crc32);
            CHECK_EQ(b.size, a.size);
            CHECK_EQ(b.compressed_size, a.compressed_size);
            CHECK_EQ(b.external_attributes, a.external_attributes);
            CHECK_EQ(b.version_made_by, a.version_made_by);
            CHECK_EQ(b.modified.time, a.modified.time);
            CHECK_EQ(b.modified.date, a.modified.date);
            CHECK(b.comment == a.comment);
            // Central extras survive (minus ZIP64, which is rebuilt as needed).
            Bytes expected_extra;
            for (size_t x = 0; x + 4 <= a.central_extra.size();) {
                size_t len = read_le16(a.central_extra, x + 2);
                if (read_le16(a.central_extra, x) != 1) {
                    expected_extra.insert(expected_extra.end(), a.central_extra.begin() + long(x),
                                          a.central_extra.begin() + long(x + 4 + len));
                }
                x += 4 + len;
            }
            CHECK(b.central_extra == expected_extra);
            // Local extras are copied too (minus ZIP64 for small entries).
            Bytes local_a = source.local_extra(from);
            Bytes local_b = copy.local_extra(i);
            if (local_a.size() >= 4 && read_le16(local_a, 0) == 1) local_a.erase(local_a.begin(), local_a.begin() + 20);
            CHECK(local_b == local_a);
            CHECK(copy.read(i) == source.read(from));
        }
        validate_with_tools(path);
    }
}

TEST(zip_handles_offsets_beyond_4gib) {
    // A sparse file whose first 4.25 GiB are a hole: every header lands beyond
    // the 32-bit range, exercising central ZIP64 offsets and the ZIP64 end records.
    std::string dir = ipa::test::temp_dir();
    std::string path = fs::join(dir, "sparse.zip");
    const uint64_t base = 0x110000000ull;
    Bytes data = payload(100000, 9, true);
    {
        fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        file.seek(int64_t(base), SEEK_SET);
        zip::Writer writer(file);
        CHECK_EQ(writer.offset(), base);
        writer.start_file("a.txt");
        writer.write(data);
        zip::FileOptions stored;
        stored.method = zip::kStored;
        stored.large_file = true;
        writer.start_file("b.bin", stored);
        writer.write(data);
        zip::Archive source = zip::Archive::open_file(fixture("rust_deflate.zip"));
        writer.raw_copy(source, 1);
        writer.finish("sparse");
    }
    zip::Archive archive = zip::Archive::open_file(path);
    CHECK_EQ(archive.size(), size_t(3));
    CHECK_EQ(archive.entry(0).header_start, base);
    CHECK(archive.central_directory_start() > base);
    for (size_t i = 0; i < archive.size(); ++i) {
        const zip::Entry& entry = archive.entry(i);
        CHECK(entry.header_start >= base);
        // Offset-only ZIP64 fields for small entries, sizes as well for large_file.
        CHECK_EQ(read_le16(entry.central_extra, 0), uint16_t(1));
        uint16_t length = read_le16(entry.central_extra, 2);
        CHECK_EQ(length, uint16_t(entry.name == "b.bin" ? 24 : 8));
    }
    CHECK(archive.read("a.txt") == data);
    CHECK(archive.read("b.bin") == data);
    CHECK(archive.read(2) == zip::Archive::open_file(fixture("rust_deflate.zip")).read(1));
    CHECK_EQ(archive.archive_comment(), to_bytes("sparse"));
    validate_with_tools(path);
}

TEST(zip_rejects_corrupt_archives) {
    Bytes good = fs::read_file(fixture("rust_ops.zip"));
    auto open = [](Bytes bytes) { return zip::Archive(std::make_shared<MemoryRandomAccess>(std::move(bytes))); };
    CHECK_THROWS(open(Bytes{}));
    CHECK_THROWS(open(Bytes(100, 0)));
    CHECK_THROWS(open(Bytes(good.begin(), good.end() - 30)));
    try {
        open(Bytes(64, 1));
        CHECK(false);
    } catch (const Error& error) {
        CHECK(str::contains(error.message(), "invalid ZIP archive: "));
    }
    {
        // Damaged central directory signature.
        Bytes bad = good;
        zip::Archive reference = open(good);
        bad[size_t(reference.central_directory_start())] ^= 0xff;
        CHECK_THROWS(open(bad));
    }
    {
        // Flipped content byte: CRC mismatch surfaces at EOF.
        zip::Archive reference = open(good);
        size_t index = *reference.find("Payload/App.app/Info.plist");
        Bytes bad = good;
        bad[size_t(reference.data_start(index)) + 10] ^= 1;
        zip::Archive archive = open(bad);
        try {
            archive.read(index);
            CHECK(false);
        } catch (const Error& error) {
            CHECK_EQ(error.message(), std::string("Invalid checksum"));
        }
        // Raw access does not verify.
        CHECK_EQ(archive.open_raw(index)->read_to_end().size(), size_t(3000));
    }
    {
        // Damaged local header.
        zip::Archive reference = open(good);
        Bytes bad = good;
        bad[size_t(reference.entry(0).header_start)] = 0;
        zip::Archive archive = open(bad);
        CHECK_THROWS(archive.data_start(0));
        CHECK_THROWS(archive.read(0));
    }
    {
        // Corrupt deflate data.
        Bytes deflated = fs::read_file(fixture("rust_deflate.zip"));
        zip::Archive reference = open(deflated);
        size_t index = *reference.find("Payload/A.app/A");
        for (size_t k = 0; k < 64; ++k) deflated[size_t(reference.data_start(index)) + 100 + k] ^= 0x5a;
        zip::Archive archive = open(deflated);
        CHECK_THROWS(archive.read(index));
    }
    {
        // Encrypted flag and unknown method are refused for decompression.
        zip::Archive reference = open(good);
        Bytes bad = good;
        size_t central = size_t(reference.entry(0).central_header_start);
        bad[central + 8] |= 1;
        CHECK_THROWS(open(bad).open(0));
        bad = good;
        bad[central + 10] = 99;
        CHECK_THROWS(open(bad).open(0));
        CHECK_EQ(open(bad).open_raw(0)->read_to_end().size(), size_t(5));
    }
}

TEST(zip_entry_unix_mode_rules) {
    zip::Entry entry;
    CHECK(!entry.unix_mode().has_value());
    entry.version_made_by = 3 << 8;
    entry.external_attributes = (0104755u) << 16;  // setuid is cleared like the zip crate
    CHECK_EQ(entry.unix_mode().value_or(0) + 0, 0100755u);
    entry.version_made_by = 0;
    entry.external_attributes = 0x10;
    CHECK_EQ(entry.unix_mode().value_or(0) + 0, 040775u);
    entry.external_attributes = 0x01;
    CHECK_EQ(entry.unix_mode().value_or(0) + 0, 0100444u);
    entry.version_made_by = 255 << 8;  // unknown system: high bits when present
    entry.external_attributes = (0120777u) << 16;
    CHECK_EQ(entry.unix_mode().value_or(0) + 0, 0120777u);
    entry.version_made_by = 7 << 8;  // known non-Unix system
    CHECK(!entry.unix_mode().has_value());
    zip::DosDateTime now = zip::DosDateTime::now();
    CHECK((now.date >> 9) + 1980 >= 2024);
    zip::DosDateTime fallback;
    CHECK_EQ(fallback.date, uint16_t(0x21));
    CHECK_EQ(fallback.time, uint16_t(0));
}

TEST(zip_empty_deflated_entry_without_data_and_writer_offsets) {
    std::string dir = ipa::test::temp_dir();
    std::string path = fs::join(dir, "empty.zip");
    {
        fs::File file = fs::File::open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
        zip::Writer writer(file);
        CHECK_EQ(writer.offset(), uint64_t(0));
        zip::FileOptions stored;
        stored.method = zip::kStored;
        writer.start_file("e", stored);
        CHECK_EQ(writer.offset(), uint64_t(30 + 1));
        writer.entry_writer().write(view(std::string_view("abc")));
        CHECK_EQ(writer.offset(), uint64_t(30 + 1 + 3));
        writer.add_directory("e", stored);  // "e/" differs from "e"
        CHECK_THROWS(writer.add_directory("e/", stored));
        writer.start_file("z", stored);
        writer.finish();
        CHECK_THROWS(writer.write(view(std::string_view("late"))));
    }
    // Rewrite "z" as Deflated with zero compressed bytes (some writers do this).
    Bytes bytes = fs::read_file(path);
    zip::Archive original(std::make_shared<MemoryRandomAccess>(bytes));
    size_t index = *original.find("z");
    store_le16(&bytes[size_t(original.entry(index).header_start) + 8], zip::kDeflated);
    store_le16(&bytes[size_t(original.entry(index).central_header_start) + 10], zip::kDeflated);
    zip::Archive archive(std::make_shared<MemoryRandomAccess>(bytes));
    CHECK_EQ(archive.entry(index).method, zip::kDeflated);
    CHECK(archive.read(index).empty());
    CHECK_EQ(to_string(archive.read("e")), std::string("abc"));
    CHECK(archive.find("e/").has_value());
}
