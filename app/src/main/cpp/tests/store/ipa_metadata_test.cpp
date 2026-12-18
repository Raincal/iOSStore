// Port of ipa_metadata.rs tests.
#include <cmath>
#include <limits>

#include "store/ipa_metadata.h"
#include "tests/store/helpers.h"

using namespace ipa;
using namespace ipa::store;
using namespace ipa::store::testing;

namespace {

zip::DosDateTime dos(int year, int month, int day, int hour, int minute, int second) {
    zip::DosDateTime value;
    value.date = uint16_t(((year - 1980) << 9) | (month << 5) | day);
    value.time = uint16_t((hour << 11) | (minute << 5) | (second / 2));
    return value;
}

Bytes build_zip(const std::function<void(zip::Writer&)>& fill) {
    std::string path = fs::join(test::temp_dir(), "fixture.ipa");
    {
        fs::File file = fs::File::create(path, 0644);
        zip::Writer writer(file);
        fill(writer);
        writer.finish();
    }
    return fs::read_file(path);
}

Bytes fixture_ipa(std::string_view info) {
    return build_zip([&](zip::Writer& writer) {
        zip::FileOptions stored;
        stored.method = zip::kStored;
        writer.start_file("Payload/Test.app/Filler.bin", stored);
        writer.write(Bytes(2 * 1024 * 1024, 0));
        zip::FileOptions deflated;
        deflated.modified = dos(2025, 2, 3, 4, 5, 6);
        writer.start_file("Payload/Test.app/Info.plist", deflated);
        writer.write(view(info));
    });
}

Bytes fixture_ipa_with_extra_time(uint16_t tag, BytesView field, std::string_view info) {
    return build_zip([&](zip::Writer& writer) {
        zip::FileOptions options;
        options.modified = dos(2025, 2, 3, 4, 5, 6);
        Bytes extra;
        extra.push_back(uint8_t(tag));
        extra.push_back(uint8_t(tag >> 8));
        extra.push_back(uint8_t(field.size()));
        extra.push_back(uint8_t(field.size() >> 8));
        extra.insert(extra.end(), field.begin(), field.end());
        options.central_extra = extra;
        writer.start_file("Payload/Test.app/Info.plist", options);
        writer.write(view(info));
    });
}

Sender fixture_sender(std::shared_ptr<Bytes> data, std::shared_ptr<size_t> served) {
    return [data, served](const Request& request) {
        CHECK_EQ(request.method, "GET");
        CHECK(!request.timeout);
        CHECK_EQ(request.headers.get("Accept-Encoding").value_or(""), "identity");
        std::string range = request.headers.get("Range").value_or("");
        CHECK(range.starts_with("bytes="));
        size_t dash = range.find('-');
        uint64_t start = std::stoull(range.substr(6, dash - 6));
        uint64_t end = std::stoull(range.substr(dash + 1));
        CHECK(start <= end && end < data->size());
        Response response;
        response.status = 206;
        response.body.assign(data->begin() + long(start), data->begin() + long(end) + 1);
        *served += response.body.size();
        response.headers["content-range"] = std::format("bytes {}-{}/{}", start, end, data->size());
        response.headers["content-length"] = std::to_string(response.body.size());
        return response;
    };
}

VersionMetadata read_fixture(Bytes data, std::string url = "https://example.test/app.ipa") {
    return read_version_metadata_with_sender(url, fixture_sender(std::make_shared<Bytes>(std::move(data)),
                                                                 std::make_shared<size_t>(0)));
}

bool fails(const std::function<void()>& work) {
    try {
        work();
    } catch (const Error&) {
        return true;
    }
    return false;
}


}  // namespace

TEST(metadata_range_response_accepts_go_compatible_unit_case_but_checks_bounds) {
    Response response;
    response.status = 206;
    response.headers["content-range"] = "Bytes  0-0/10";
    response.body = {'x'};
    CHECK_EQ(validate_range(response, 0, 0, std::nullopt), uint64_t(10));
    CHECK(fails([&] { validate_range(response, 1, 1, std::nullopt); }));
}

TEST(metadata_reads_info_plist_without_downloading_entire_ipa) {
    auto data = std::make_shared<Bytes>(fixture_ipa(
        R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>2.3.4</string><key>releaseDate</key><string>2025-01-02T03:04:05Z</string></dict></plist>)"));
    auto served = std::make_shared<size_t>(0);
    VersionMetadata metadata = read_version_metadata_with_sender("https://example.test/app.ipa", fixture_sender(data, served));
    CHECK_EQ(metadata.display_version, "2.3.4");
    CHECK_EQ(metadata.release_date, "2025-01-02T03:04:05Z");
    CHECK(*served < data->size() / 2);
    CHECK_EQ(version_metadata_json(metadata).dump(), R"({"displayVersion":"2.3.4","releaseDate":"2025-01-02T03:04:05Z"})");
}

TEST(metadata_reads_info_plist_larger_than_four_megabytes) {
    std::string info = std::format(
        "<plist version=\"1.0\"><dict><key>CFBundleShortVersionString</key><string>2.3.4</string><key>releaseDate</key><string>2025-01-02T03:04:05Z</string><key>Note</key><string>{}</string></dict></plist>",
        std::string(4 * 1024 * 1024, 'x'));
    VersionMetadata metadata = read_fixture(fixture_ipa(info));
    CHECK_EQ(metadata.display_version, "2.3.4");
    CHECK_EQ(metadata.release_date, "2025-01-02T03:04:05Z");
}

TEST(metadata_formats_non_string_display_versions_like_go) {
    for (auto [value, expected] : std::vector<std::pair<const char*, const char*>>{
             {"<true/>", "true"},
             {"<data>AQID</data>", "[1 2 3]"},
             {"<array><string>1</string><integer>2</integer><true/></array>", "[1 2 true]"},
             {"<dict><key>x</key><integer>2</integer><key>a</key><string>foo</string></dict>", "map[a:foo x:2]"},
             {"<date>2025-01-02T03:04:05Z</date>", "2025-01-02 03:04:05 +0000 UTC"},
             {"<real>1000000</real>", "1e+06"},
         }) {
        std::string info = std::format(
            "<plist version=\"1.0\"><dict><key>CFBundleShortVersionString</key>{}<key>releaseDate</key><string>2025-01-02T03:04:05Z</string></dict></plist>",
            value);
        CHECK_EQ_V(read_fixture(fixture_ipa(info)).display_version, expected);
    }
    for (auto [value, expected] : std::vector<std::pair<double, const char*>>{
             {0.0001, "0.0001"},
             {0.00001, "1e-05"},
             {999999.0, "999999"},
             {1000000.0, "1e+06"},
             {1.2e20, "1.2e+20"},
             {std::numeric_limits<double>::infinity(), "+Inf"},
             {-std::numeric_limits<double>::infinity(), "-Inf"},
         }) {
        CHECK_EQ(go_float_string(value), expected);
    }
    CHECK_EQ(go_float_string(std::nan("")), "NaN");
    CHECK_EQ(go_float_string(-0.0), "-0");
}

TEST(metadata_reads_original_info_plist_name_when_unicode_path_aliases_it) {
    Bytes unicode_path = {1};
    put_le32(unicode_path, 0x8b17b45cu);
    std::string alias = "Payload/Fake.app/Other.plist";
    unicode_path.insert(unicode_path.end(), alias.begin(), alias.end());
    VersionMetadata metadata = read_fixture(fixture_ipa_with_extra_time(
        0x7075, unicode_path, R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>2.3.4</string></dict></plist>)"));
    CHECK_EQ(metadata.display_version, "2.3.4");
}

TEST(metadata_reads_metadata_from_http_ipa_url_with_userinfo_and_fragment) {
    auto data = std::make_shared<Bytes>(
        fixture_ipa(R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>2.3.4</string></dict></plist>)"));
    auto served = std::make_shared<size_t>(0);
    VersionMetadata metadata =
        read_version_metadata_with_sender("http://user:pass@example.test/app.ipa#fragment", fixture_sender(data, served));
    CHECK_EQ(metadata.display_version, "2.3.4");
    CHECK(*served < data->size());
}

TEST(metadata_uses_zip_timestamp_when_release_date_is_absent) {
    VersionMetadata metadata = read_fixture(
        fixture_ipa(R"(<plist version="1.0"><dict><key>bundleShortVersionString</key><string>1.0</string></dict></plist>)"));
    CHECK_EQ(metadata.display_version, "1.0");
    CHECK_EQ(metadata.release_date, "2025-02-03T04:05:06Z");
}

TEST(metadata_normalizes_invalid_dos_timestamp_like_go) {
    Bytes data = fixture_ipa(R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>1.0</string></dict></plist>)");
    std::string name = "Payload/Test.app/Info.plist";
    bool found = false;
    for (size_t offset = 0; offset + 46 + name.size() < data.size(); ++offset) {
        if (data[offset] == 0x50 && data[offset + 1] == 0x4b && data[offset + 2] == 1 && data[offset + 3] == 2 &&
            std::equal(name.begin(), name.end(), data.begin() + long(offset) + 46)) {
            std::fill(data.begin() + long(offset) + 12, data.begin() + long(offset) + 16, 0);
            found = true;
            break;
        }
    }
    CHECK(found);
    CHECK_EQ_V(read_fixture(data).release_date, "1979-11-30T00:00:00Z");
    uint16_t invalid_date = (2 << 5) | 31;
    uint16_t invalid_time = (31 << 11) | (63 << 5) | 31;
    CHECK_EQ(format_rfc3339_utc(go_dos_time(invalid_date, invalid_time)), "1980-03-03T08:04:02Z");
}

TEST(metadata_parses_go_release_date_string_forms) {
    for (auto [input, expected] : std::vector<std::pair<const char*, const char*>>{
             {"Tuesday, January 2, 2006", "2006-01-02T00:00:00Z"},
             {"MONDAY, JANUARY 2, 2006", "2006-01-02T00:00:00Z"},
             {"Monday,  January  2, 2006", "2006-01-02T00:00:00Z"},
             {"Monday, January 02, 2006", "2006-01-02T00:00:00Z"},
             {"2025-01-02T03:04:05.1234567890Z", "2025-01-02T03:04:05.123456789Z"},
             {"2025-01-02T03:04:05+15:00", "2025-01-01T12:04:05Z"},
         }) {
        CHECK_EQ(format_rfc3339_utc(parse_release_date(Plist(std::string(input)))), expected);
    }
    VersionMetadata metadata = read_fixture(fixture_ipa(
        R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>1.0</string><key>releaseDate</key><string>MONDAY, JANUARY 2, 2006</string></dict></plist>)"));
    CHECK_EQ(metadata.release_date, "2006-01-02T00:00:00Z");
    CHECK(fails([] { parse_release_date(Plist(std::string("Monday,January 2, 2006"))); }));
    CHECK(fails([] { parse_release_date(Plist(std::string("Mon, January 2, 2006"))); }));
    CHECK(fails([] { parse_release_date(Plist(std::string("2025-01-02 03:04:05Z"))); }));
}

TEST(metadata_prefers_central_zip_extended_timestamps_over_dos_time) {
    const char* info = R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>1.0</string></dict></plist>)";
    uint32_t seconds = 1720431011u;
    Bytes extended = {1};
    put_le32(extended, seconds);
    Bytes unix_field(4, 0);
    put_le32(unix_field, seconds);
    uint64_t ticks = (uint64_t(seconds) + 11644473600ull) * 10000000ull;
    Bytes ntfs(4, 0);
    put_le16(ntfs, 1);
    put_le16(ntfs, 24);
    put_le64(ntfs, ticks);
    ntfs.insert(ntfs.end(), 16, 0);
    Bytes ntfs_other(4, 0);
    put_le16(ntfs_other, 2);
    put_le16(ntfs_other, 0);
    ntfs_other.insert(ntfs_other.end(), ntfs.begin() + 4, ntfs.end());
    for (auto& [tag, field] : std::vector<std::pair<uint16_t, Bytes>>{
             {0x5455, extended}, {0x5855, unix_field}, {0x000a, ntfs}, {0x000a, ntfs_other}}) {
        CHECK_EQ_V(read_fixture(fixture_ipa_with_extra_time(tag, field, info)).release_date, "2024-07-08T09:30:11Z");
    }
    const char* explicit_date =
        R"(<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>1.0</string><key>releaseDate</key><string>2023-01-02T03:04:05Z</string></dict></plist>)";
    CHECK_EQ_V(read_fixture(fixture_ipa_with_extra_time(0x5455, extended, explicit_date)).release_date,
               "2023-01-02T03:04:05Z");
}

TEST(metadata_rejects_server_that_ignores_range_or_lies_about_offsets) {
    Bytes data = fixture_ipa(R"(<plist version="1.0"><dict/></plist>)");
    CHECK(fails([] {
        read_version_metadata_with_sender("https://example.test/app.ipa", [](const Request&) { return text_response(200, ""); });
    }));
    size_t size = data.size();
    CHECK(fails([size] {
        read_version_metadata_with_sender("https://example.test/app.ipa", [size](const Request&) {
            Response response;
            response.status = 206;
            response.headers["content-range"] = std::format("bytes 1-1/{}", size);
            response.body = {0};
            return response;
        });
    }));
    bool called = false;
    CHECK(fails([&] {
        read_version_metadata_with_sender("ftp://example.test/app.ipa", [&](const Request&) {
            called = true;
            return text_response(200, "");
        });
    }));
    CHECK(!called);
}
