// End-to-end check against a private local sample in build/test-cache/fairplay:
// <name>.ipa (encrypted), the ipatool-rs outputs <name>.decrypted.ipa and
// <name>.decrypted.json, and authorization.fpauth ($IPA_FAIRPLAY_SAMPLE picks
// <name> when there are several). Skips when the sample is absent. Never prints
// keys, SINFs or member contents.
#include <sys/stat.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include "core/crypto.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/zip.h"
#include "fairplay/fairplay_api.h"
#include "fairplay/fairplay_macho.h"
#include "tests/test.h"

namespace {

using namespace ipa;

struct Sample {
    std::string dir, input, authorization, rust_output, rust_report;
};

std::optional<Sample> sample() {
    std::string base = test::fairplay_sample_base();
    if (base.empty()) {
        std::printf("  (skipped: FairPlay sample not present)\n");
        return std::nullopt;
    }
    Sample s;
    s.dir = test::repo_path("build/test-cache/fairplay");
    s.input = base + ".ipa";
    s.authorization = s.dir + "/authorization.fpauth";
    s.rust_output = base + ".decrypted.ipa";
    s.rust_report = base + ".decrypted.json";
    for (const auto* path : {&s.input, &s.authorization, &s.rust_output, &s.rust_report}) {
        if (!fs::exists(*path)) {
            std::printf("  (skipped: FairPlay sample not present)\n");
            return std::nullopt;
        }
    }
    return s;
}

std::array<uint8_t, 32> member_digest(zip::Archive& archive, size_t index) {
    auto reader = archive.open(index);
    crypto::Sha256 hash;
    std::vector<uint8_t> buffer(256 * 1024);
    for (;;) {
        size_t count = reader->read(buffer.data(), buffer.size());
        if (count == 0) break;
        hash.update(buffer.data(), count);
    }
    return hash.finish();
}

bool member_is_macho(zip::Archive& archive, size_t index) {
    if (archive.entry(index).size < 4) return false;
    auto reader = archive.open(index);
    uint8_t prefix[4];
    reader->read_exact(prefix, 4);
    return fairplay::is_macho(BytesView(prefix, 4));
}

int run(const std::string& command) { return std::system(command.c_str()); }

// Report equality except for local paths and the output digest (the compressed
// bytes of re-encoded members depend on the deflate implementation).
void compare_reports(const Json& actual, const Json& expected) {
    const auto* a = actual.as_object();
    const auto* e = expected.as_object();
    CHECK(a && e);
    CHECK_EQ(a->size(), e->size());
    for (size_t i = 0; i < a->size(); ++i) {
        const auto& [key, value] = (*a)[i];
        CHECK_EQ(key, (*e)[i].first);  // field order matches serde
        if (key == "input") {
            CHECK_EQ(value["sha256"], (*e)[i].second["sha256"]);
            CHECK_EQ(value["bytes"], (*e)[i].second["bytes"]);
        } else if (key == "output") {
            CHECK_EQ(value["mode"], (*e)[i].second["mode"]);
            CHECK(value["path"].is_string());
            CHECK(value["sha256"].is_string());
        } else if (!(value == (*e)[i].second)) {
            throw test::Failure{std::format("report field {} differs from the Rust report", key)};
        }
    }
}

}  // namespace

TEST(fairplay_e2e_sample_matches_rust_output) {
    auto s = sample();
    if (!s) return;
    std::string dir = test::temp_dir();
    std::string output = dir + "/out/decrypted.ipa";
    std::string report = dir + "/out/decrypted.json";

    auto started = std::chrono::steady_clock::now();
    fairplay::IpaDecryptResult result =
        fairplay::decrypt_ipa_with_authorization(s->input, output, s->authorization, report, false);
    double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    double megabytes = double(fs::metadata(s->input)->size) / (1024.0 * 1024.0);
    std::printf("  decrypted %.1f MiB in %.2f s (%.1f MiB/s), %zu images, %zu pages\n", megabytes, seconds,
                megabytes / seconds, result.encrypted_images, result.decrypted_pages);

    Json rust = Json::parse(fs::read_text(s->rust_report));
    Json ours = Json::parse(fs::read_text(report));
    CHECK_EQ(result.encrypted_images, size_t(*rust["encrypted_image_count"].as_u64()));
    CHECK_EQ(result.decrypted_pages, size_t(*rust["decrypted_page_count"].as_u64()));
    CHECK_EQ(result.plaintext_verified, bool(*rust["plaintext_verified"].as_bool()));
    CHECK_EQ(result.output_sha256, *ours["output"]["sha256"].as_string());
    CHECK_EQ(result.output_sha256, crypto::sha256_hex(fs::read_file(output)));
    compare_reports(ours, rust);
    {
        // Byte-level formatting (serde_json::to_writer_pretty + "\n") once the
        // local paths and the output digest are substituted.
        std::string ours_text = fs::read_text(report);
        std::string rust_text = fs::read_text(s->rust_report);
        auto substitute = [&](const Json& from, const Json& to) {
            std::string a = "\"" + *from.as_string() + "\"", b = "\"" + *to.as_string() + "\"";
            for (size_t at = ours_text.find(a); at != std::string::npos; at = ours_text.find(a, at + b.size()))
                ours_text.replace(at, a.size(), b);
        };
        substitute(ours["output"]["sha256"], rust["output"]["sha256"]);
        substitute(ours["input"]["path"], rust["input"]["path"]);
        substitute(ours["output"]["path"], rust["output"]["path"]);
        CHECK(ours_text == rust_text);
    }

    // Private outputs.
    CHECK_EQ(fs::metadata(output)->mode & 0777, 0600u);
    CHECK_EQ(fs::metadata(report)->mode & 0777, 0600u);

    // Member-by-member contents and metadata against the Rust output and the input.
    zip::Archive input = zip::Archive::open_file(s->input);
    zip::Archive expected = zip::Archive::open_file(s->rust_output);
    zip::Archive actual = zip::Archive::open_file(output);
    CHECK_EQ(actual.size(), expected.size());
    CHECK_EQ(actual.size(), input.size());
    // Decrypted members must match the Rust output (contents and metadata).
    // Every other member is raw-copied: its compressed bytes, method, time,
    // attributes and extras must equal the input's (the writer may only clear
    // the data-descriptor bit and normalize the UTF-8 name flag).
    size_t macho = 0, decrypted = 0, metadata_differences = 0, raw_identical = 0;
    for (size_t i = 0; i < actual.size(); ++i) {
        const zip::Entry& a = actual.entry(i);
        const zip::Entry& e = expected.entry(i);
        const zip::Entry& in = input.entry(i);
        CHECK_EQ(a.name, e.name);
        CHECK_EQ(a.name, in.name);
        CHECK_EQ(a.size, e.size);
        CHECK_EQ(a.crc32, e.crc32);
        bool changed = a.crc32 != in.crc32 || a.size != in.size;
        const zip::Entry& reference = changed ? e : in;
        constexpr uint16_t kNormalized = 0x0008 | 0x0800;
        if (a.method != reference.method || a.external_attributes != reference.external_attributes ||
            a.modified.date != reference.modified.date || a.modified.time != reference.modified.time ||
            a.central_extra != reference.central_extra || a.version_made_by != reference.version_made_by ||
            (a.flags & ~kNormalized) != (reference.flags & ~kNormalized)) {
            ++metadata_differences;
        }
        if (changed) {
            ++decrypted;
        } else if (a.compressed_size == in.compressed_size) {
            ++raw_identical;
        }
        if (a.is_dir()) continue;
        auto digest = member_digest(actual, i);
        if (member_is_macho(actual, i)) {
            ++macho;
            CHECK(digest == member_digest(expected, i));
        } else {
            CHECK(digest == member_digest(input, i));
        }
    }
    std::printf("  %zu members, %zu Mach-O, %zu decrypted, %zu raw-copied, %zu metadata differences\n", actual.size(),
                macho, decrypted, raw_identical, metadata_differences);
    CHECK_EQ(metadata_differences, size_t(0));
    CHECK_EQ(decrypted + raw_identical, actual.size());

    // Structural ZIP checks with independent tools.
    CHECK_EQ(run(std::format("python3 -I -m zipfile -t '{}' > /dev/null", output)), 0);
    CHECK_EQ(run(std::format("unzip -tq '{}' > /dev/null", output)), 0);
}

TEST(fairplay_e2e_sample_refuses_existing_output) {
    auto s = sample();
    if (!s) return;
    std::string dir = test::temp_dir();
    std::string output = dir + "/existing.ipa";
    fs::write_file(output, ipa::view(std::string_view("x")));
    try {
        fairplay::decrypt_ipa_with_authorization(s->input, output, s->authorization, std::nullopt, false);
        CHECK(false);
    } catch (const Error& error) {
        CHECK_EQ(std::string(error.what()), std::format("refusing to replace {}", output));
    }
    CHECK_EQ(fs::read_text(output), std::string("x"));
}

TEST(fairplay_e2e_sample_force_replaces_output) {
    auto s = sample();
    if (!s) return;
    std::string dir = test::temp_dir();
    std::string output = dir + "/existing.ipa";
    fs::write_file(output, ipa::view(std::string_view("x")));
    auto result = fairplay::decrypt_ipa_with_authorization(s->input, output, s->authorization, std::nullopt, true);
    CHECK_EQ(result.output_sha256, crypto::sha256_hex(fs::read_file(output)));
    // No backup directories are left behind.
    for (const auto& name : fs::list_dir(dir)) CHECK(!name.starts_with(".fairplay-backup-"));
}

TEST(fairplay_e2e_missing_authorization_is_missing) {
    auto s = sample();
    if (!s) return;
    std::string dir = test::temp_dir();
    try {
        fairplay::decrypt_ipa_with_authorization(s->input, dir + "/out.ipa", dir + "/none.fpauth", std::nullopt,
                                                 false);
        CHECK(false);
    } catch (const Error& error) {
        CHECK(error.is(ErrorKind::AuthorizationMissing));
        CHECK_EQ(std::string(error.what()),
                 std::string("No saved FairPlay authorization. Export it on the Mac signed in to the App Store."));
    }
    CHECK(!fs::exists(dir + "/out.ipa"));
}
