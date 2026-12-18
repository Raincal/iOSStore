// Ports of the fairplay_key, fairplay_supf, fairplay_macho, fairplay_decrypt
// and fairplay_codesign unit tests.
#include <cstring>

#include "core/crypto.h"
#include "fairplay/fairplay_codesign.h"
#include "fairplay/fairplay_decrypt.h"
#include "fairplay/fairplay_key.h"
#include "fairplay/fairplay_macho.h"
#include "fairplay/fairplay_supf.h"
#include "tests/fairplay/builders.h"
#include "tests/fairplay/fixtures.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace ipa::fairplay {
struct CurrentSinfModelTestAccess {
    static size_t private_start(BytesView sinf) { return CurrentSinfModel::sinf_private(sinf).second.start; }
};
}  // namespace ipa::fairplay

namespace {

Supf single_architecture(std::vector<PageRecord> records) {
    Supf supf;
    supf.variant = 5;
    SupfArchitecture arch;
    arch.cpu_type = 0x0100000c;
    arch.cpu_subtype = 2;
    arch.records = std::move(records);
    supf.architectures.push_back(std::move(arch));
    return supf;
}

Bytes supf_architecture(uint8_t variant, uint32_t cpu, uint32_t subtype, const std::vector<PageRecord>& records) {
    Bytes payload;
    append(payload, be32_bytes(cpu));
    append(payload, be32_bytes(subtype));
    if (variant == 3) payload.resize(payload.size() + 20, 0);
    append(payload, be32_bytes(uint32_t(records.size())));
    for (const auto& record : records) append(payload, BytesView(record.data(), 32));
    Bytes entry = be32_bytes(uint32_t(payload.size()));
    append(entry, payload);
    return entry;
}

Bytes supf_bytes(uint8_t variant, const std::vector<Bytes>& entries) {
    Bytes result = {variant, 0, 0, 0};
    size_t outer = 4;
    for (const auto& entry : entries) outer += entry.size();
    append(result, be32_bytes(uint32_t(outer)));
    append(result, be32_bytes(uint32_t(entries.size())));
    for (const auto& entry : entries) append(result, entry);
    return result;
}

Bytes thin() {
    Bytes bytes(kPage * 3, 0);
    le32_at(bytes, 0, 0xfeedfacf);
    le32_at(bytes, 4, 0x0100000c);
    le32_at(bytes, 8, 2);
    le32_at(bytes, 16, 2);
    le32_at(bytes, 20, 40);
    le32_at(bytes, 32, 0x2c);
    le32_at(bytes, 36, 24);
    le32_at(bytes, 40, uint32_t(kPage));
    le32_at(bytes, 44, uint32_t(kPage));
    le32_at(bytes, 48, 1);
    le32_at(bytes, 56, 0x1d);
    le32_at(bytes, 60, 16);
    le32_at(bytes, 64, uint32_t(kPage * 2));
    le32_at(bytes, 68, uint32_t(kPage));
    return bytes;
}

// fairplay_codesign::tests::fixture
std::pair<Bytes, MachOLayout> codesign_fixture(uint8_t shift, uint8_t hash_type) {
    size_t crypt_offset = 4096, crypt_size = 8192;
    size_t code_limit = crypt_offset + crypt_size;
    size_t page_size = shift == 0 ? code_limit : size_t(1) << shift;
    size_t slots = (code_limit + page_size - 1) / page_size;
    size_t hash_size = hash_type == 2 ? 32 : hash_type == 4 ? 48 : 20;
    Bytes directory(44 + slots * hash_size, 0);
    be32_at(directory, 0, 0xfade0c02);
    be32_at(directory, 4, uint32_t(directory.size()));
    be32_at(directory, 8, 0x20000);
    be32_at(directory, 16, 44);
    be32_at(directory, 28, uint32_t(slots));
    be32_at(directory, 32, uint32_t(code_limit));
    directory[36] = uint8_t(hash_size);
    directory[37] = hash_type;
    directory[39] = shift;
    Bytes blob(code_limit);
    for (size_t i = 0; i < code_limit; ++i) blob[i] = uint8_t(i % 251);
    for (size_t slot = 0; slot < slots; ++slot) {
        size_t end = std::min((slot + 1) * page_size, code_limit);
        Bytes digest = fairplay::detail::hash_code_page(hash_type, BytesView(blob).subspan(slot * page_size, end - slot * page_size));
        std::memcpy(directory.data() + 44 + slot * hash_size, digest.data(), hash_size);
    }
    Bytes signature(20, 0);
    be32_at(signature, 0, 0xfade0cc0);
    be32_at(signature, 4, uint32_t(20 + directory.size()));
    be32_at(signature, 8, 1);
    be32_at(signature, 16, 20);
    append(signature, directory);
    MachOLayout layout;
    layout.cpu_type = 0x0100000c;
    layout.cpu_subtype = 2;
    layout.crypt_offset = crypt_offset;
    layout.crypt_size = crypt_size;
    layout.crypt_id = 1;
    layout.crypt_id_offset = 48;
    layout.signature_offset = code_limit;
    layout.signature_size = signature.size();
    append(blob, signature);
    return {blob, layout};
}

std::pair<Bytes, MachOLayout> codesign_pre_encryption_fixture(uint8_t shift, uint8_t hash_type) {
    auto [blob, layout] = codesign_fixture(shift, hash_type);
    Bytes old(blob.begin() + long(layout.signature_offset + 20), blob.end());
    Bytes directory(96, 0);
    std::memcpy(directory.data(), old.data(), 44);
    be32_at(directory, 8, 0x20500);
    be32_at(directory, 16, 96);
    size_t pre_offset = 96 + old.size() - 44;
    be32_at(directory, 92, uint32_t(pre_offset));
    directory.insert(directory.end(), old.begin() + 44, old.end());
    directory.insert(directory.end(), old.begin() + 44, old.end());
    be32_at(directory, 4, uint32_t(directory.size()));
    blob.resize(layout.signature_offset + 20);
    append(blob, directory);
    layout.signature_size = 20 + directory.size();
    be32_at(blob, layout.signature_offset + 4, uint32_t(layout.signature_size));
    return {blob, layout};
}

}  // namespace

// --- fairplay_key -----------------------------------------------------------------

TEST(fairplay_key_derives_legacy_logical_key_and_rejects_corrupt_model) {
    Key16 aes_key = filled16(0x42);
    Bytes model_bytes = v1_model(aes_key);
    Bytes sinf_bytes = legacy_sinf(aes_key, 7, 9);
    CurrentSinfModel model = CurrentSinfModel::parse(model_bytes);
    CHECK(model.logical_key(sinf_bytes) == logical_from_inner(inner_key()));
    Bytes corrupt = model_bytes;
    corrupt[81] = corrupt[80];
    CHECK_THROWS(CurrentSinfModel::parse(corrupt));
    Bytes corrupt_sinf = sinf_bytes;
    corrupt_sinf.back() = 0xff;
    CHECK_THROWS(model.logical_key(corrupt_sinf));
}

TEST(fairplay_key_derives_version_three_key_with_bound_selector) {
    Key16 aes_key = filled16(0x24);
    crypto::Aes cipher(BytesView(aes_key.data(), 16));
    constexpr size_t kV3Source = CurrentSinfModel::kV3SourceBytes;
    constexpr size_t kV3Bytes = 8 + 4 + 4 + 32 + 4 + 4 + 4 + 4 + 4 + 16 + kTableBytes + kV3Source + kTableBytes;
    Bytes plaintext(kV3Source, 0);
    std::memcpy(plaintext.data(), "itun", 4);
    be32_at(plaintext, 4, 12);
    std::memcpy(plaintext.data() + 8, "vers", 4);
    be32_at(plaintext, 12, 1);
    const std::tuple<size_t, uint32_t, const char*> atoms[] = {
        {16, 24, "key "}, {40, 24, "iviv"}, {64, 24, "tmpr"}, {88, 88, "righ"}, {176, 264, "name"}};
    for (const auto& [offset, size, type] : atoms) {
        be32_at(plaintext, offset, size);
        std::memcpy(plaintext.data() + offset + 4, type, 4);
    }
    std::memcpy(plaintext.data() + 24, inner_key().data(), 16);
    Bytes priv;
    for (size_t offset = 0; offset < plaintext.size(); offset += 16) {
        uint8_t block[16];
        cipher.encrypt_block(plaintext.data() + offset, block);
        priv.insert(priv.end(), block, block + 16);
    }
    priv.resize(priv.size() + 8, 0);
    Bytes sinf_bytes = sinf(11, 13, priv);
    size_t span_start = CurrentSinfModelTestAccess::private_start(sinf_bytes);
    Bytes model(kV3Bytes, 0);
    std::memcpy(model.data(), "FPSENR3\0", 8);
    store_le32(model.data() + 8, 3);
    store_le32(model.data() + 12, uint32_t(kV3Bytes));
    store_le32(model.data() + 48, 11);
    store_le32(model.data() + 52, 13);
    store_le32(model.data() + 56, uint32_t(span_start));
    store_le32(model.data() + 60, uint32_t(kV3Source));
    std::memcpy(model.data() + 68, aes_key.data(), 16);
    identity_tables(model.data() + 84, kTableBytes);
    identity_tables(model.data() + 84 + kTableBytes + kV3Source, model.size() - (84 + kTableBytes + kV3Source));
    CHECK(CurrentSinfModel::parse(model).logical_key(sinf_bytes) == logical_from_inner(inner_key()));
    model[48] ^= 1;
    CurrentSinfModel rebound = CurrentSinfModel::parse(model);
    CHECK_THROWS(rebound.logical_key(sinf_bytes));
}

// --- fairplay_supf ----------------------------------------------------------------

TEST(fairplay_supf_parses_both_variants_and_rejects_bad_geometry) {
    PageRecord record = filled32(0x42);
    for (uint8_t variant : {uint8_t(3), uint8_t(5)}) {
        Bytes bytes = supf_bytes(variant, {supf_architecture(variant, 0x0100000c, 2, {record})});
        Supf parsed = Supf::parse(bytes);
        auto records = parsed.records_for(0x0100000c, 2);
        CHECK_EQ(records.size(), size_t(1));
        CHECK(records[0] == record);
        CHECK_THROWS(parsed.records_for(0x0100000c, 3));
        Bytes corrupt = bytes;
        size_t last = corrupt.size() - 36;
        be32_at(corrupt, last, 2);
        CHECK_THROWS(Supf::parse(corrupt));
        Bytes duplicate = supf_bytes(variant, {supf_architecture(variant, 1, 2, {}), supf_architecture(variant, 1, 2, {})});
        CHECK_THROWS(Supf::parse(duplicate));
    }
}

TEST(fairplay_supf_decrypts_pages_and_rejects_mismatched_table_without_mutation) {
    Key16 logical;
    for (size_t i = 0; i < 16; ++i) logical[i] = uint8_t(i + 1);
    PageKeyDeriver deriver = PageKeyDeriver::from_logical_key(logical);
    PageRecord record;
    for (size_t i = 0; i < 32; ++i) record[i] = uint8_t(i + 0x40);
    Bytes image(kPage * 2, 0x7b);
    Bytes plaintext(image.begin() + long(kPage), image.end());
    encrypt_page(image, kPage, logical, record, 0x5000);
    Bytes encrypted = image;
    CHECK_THROWS(decrypt_pages_in_place(image, kPage, kPage, 0x4000, {}, deriver));
    CHECK(image == encrypted);
    std::vector<PageRecord> records = {record};
    decrypt_pages_in_place(image, kPage, kPage, 0x4000, records, deriver);
    CHECK(std::equal(image.begin(), image.begin() + long(kPage), encrypted.begin()));
    CHECK(std::equal(image.begin() + long(kPage), image.end(), plaintext.begin()));
}

// --- fairplay_macho ---------------------------------------------------------------

TEST(fairplay_macho_parses_encrypted_thin_and_fat_images) {
    Bytes image = thin();
    auto parsed = parse_macho_slices(image);
    CHECK_EQ(parsed[0].layout.crypt_id_offset, size_t(48));
    CHECK_EQ(parsed[0].layout.crypt_size, kPage);
    Bytes fat(kPage + image.size(), 0);
    be32_at(fat, 0, 0xcafebabe);
    be32_at(fat, 4, 1);
    be32_at(fat, 8, 0x0100000c);
    be32_at(fat, 12, 2);
    be32_at(fat, 16, uint32_t(kPage));
    be32_at(fat, 20, uint32_t(image.size()));
    be32_at(fat, 24, 12);
    std::memcpy(fat.data() + kPage, image.data(), image.size());
    size_t fat_offset = parse_macho_slices(fat)[0].offset;
    CHECK_EQ(fat_offset, kPage);
    be32_at(fat, 12, 3);
    CHECK_THROWS(parse_macho_slices(fat));
}

TEST(fairplay_macho_thin_probe_checks_ranges_against_member_size) {
    Bytes image = thin();
    BytesView probe = BytesView(image).first(72);
    auto slices = parse_macho_slices_probe(probe, image.size());
    CHECK_EQ(slices[0].size, image.size());
    CHECK_EQ(slices[0].layout.crypt_size, kPage);
    CHECK_THROWS(parse_macho_slices_probe(probe, kPage));
    CHECK_THROWS(parse_macho_slices_probe(probe.first(64), image.size()));
}

TEST(fairplay_macho_rejects_encrypted_range_overlapping_signature) {
    Bytes bytes = thin();
    le32_at(bytes, 64, uint32_t(kPage));
    CHECK_THROWS(parse_macho_slices(bytes));
}

// --- fairplay_decrypt -------------------------------------------------------------

TEST(fairplay_decrypt_validates_plaintext_without_instruction_scoring_and_rejects_wrong_final_page) {
    Key16 logical = filled16(0x31);
    auto [source, records, plaintext] = pre_encryption_fixture(logical);
    Supf supf = single_architecture(records);
    auto [output, reports] = decrypt_macho(source, supf, logical);
    CHECK(std::equal(plaintext.begin(), plaintext.end(), output.begin() + long(kPage)));
    CHECK(reports[0].plaintext_verified);
    CHECK_EQ(reports[0].pre_encryption_code_directories[0].slot_count, size_t(2));
    CHECK_THROWS(decrypt_macho(source, supf, filled16(0x32)));
    // A correct first page must not hide an incorrect final page key.
    supf.architectures[0].records[1][0] ^= 1;
    CHECK_THROWS(decrypt_macho(source, supf, logical));
}

TEST(fairplay_decrypt_restores_cryptid_before_auditing_pages_that_overlap_the_header) {
    for (uint8_t shift : {uint8_t(0), uint8_t(13), uint8_t(14)}) {
        Key16 logical = filled16(0x31);
        auto [source, records, plaintext] = pre_encryption_fixture(logical, shift);
        auto [output, reports] = decrypt_macho(source, single_architecture(records), logical);
        CHECK(std::equal(plaintext.begin(), plaintext.end(), output.begin() + long(kPage)));
        CHECK(reports[0].plaintext_verified);
        CHECK_EQ(le32(output.data() + 48), 0u);
    }
}

TEST(fairplay_decrypt_decrypts_signed_encrypted_image_and_rejects_tampered_source) {
    Key16 logical = filled16(0x31);
    auto [source, record, plaintext] = encrypted_fixture(logical);
    Supf supf = single_architecture({record});
    auto [output, reports] = decrypt_macho(source, supf, logical);
    CHECK(std::equal(plaintext.begin(), plaintext.end(), output.begin() + long(kPage)));
    CHECK_EQ(le32(output.data() + 48), 0u);
    CHECK_EQ(reports[0].pages, size_t(1));
    CHECK(!reports[0].plaintext_verified);
    CHECK(reports[0].pre_encryption_code_directories.empty());
    // A legacy image without plaintext hashes cannot identify a wrong key.
    CHECK(!decrypt_macho(source, supf, filled16(0x32)).second[0].plaintext_verified);
    Bytes tampered = source;
    tampered[kPage + 99] ^= 1;
    CHECK_THROWS(decrypt_macho(tampered, supf, logical));
}

TEST(fairplay_decrypt_in_place_matches_copying_decrypt) {
    Key16 logical = filled16(0x31);
    auto [source, records, plaintext] = pre_encryption_fixture(logical);
    Supf supf = single_architecture(records);
    auto [output, reports] = decrypt_macho(source, supf, logical);
    Bytes in_place = source;
    auto in_place_reports = decrypt_macho_in_place(in_place, supf, logical);
    CHECK(in_place == output);
    CHECK_EQ(in_place_reports[0].decrypted_sha256, reports[0].decrypted_sha256);
    CHECK_EQ(in_place_reports[0].encrypted_sha256, reports[0].encrypted_sha256);
}

// --- fairplay_codesign ------------------------------------------------------------

TEST(fairplay_codesign_verifies_all_intersecting_code_slots_and_detects_mutation) {
    for (uint8_t shift : {0, 12, 13, 14}) {
        for (uint8_t hash_type : {1, 2, 3, 4}) {
            auto [blob, layout] = codesign_fixture(shift, hash_type);
            auto audits = audit_code_directories(blob, layout);
            CHECK_EQ(audits[0].matched_slots, audits[0].slot_count);
            blob[layout.crypt_offset + layout.crypt_size - 1] ^= 1;
            audits = audit_code_directories(blob, layout);
            CHECK_EQ(audits[0].matched_slots + 1, audits[0].slot_count);
        }
    }
}

TEST(fairplay_codesign_rejects_invalid_hash_geometry_and_missing_coverage) {
    {
        auto [blob, layout] = codesign_fixture(12, 2);
        blob[layout.signature_offset + 20 + 36] = 31;
        CHECK_THROWS(audit_code_directories(blob, layout));
    }
    {
        auto [blob, layout] = codesign_fixture(12, 2);
        be32_at(blob, layout.signature_offset + 20 + 32, 4096);
        CHECK_THROWS(audit_code_directories(blob, layout));
    }
}

TEST(fairplay_codesign_pre_encryption_audit_covers_last_page_and_all_hash_geometries) {
    for (uint8_t shift : {0, 12, 13, 14}) {
        for (uint8_t hash_type : {1, 2, 3, 4}) {
            auto [blob, layout] = codesign_pre_encryption_fixture(shift, hash_type);
            auto checks = audit_pre_encryption_code_directories(blob, layout);
            CHECK_EQ(checks.size(), size_t(1));
            CHECK_EQ(checks[0].matched_slots, checks[0].slot_count);
            blob[layout.crypt_offset + layout.crypt_size - 1] ^= 1;
            checks = audit_pre_encryption_code_directories(blob, layout);
            CHECK_EQ(checks[0].matched_slots + 1, checks[0].slot_count);
        }
    }
}

TEST(fairplay_codesign_missing_pre_table_is_unavailable_but_present_malformed_table_is_an_error) {
    {
        auto [blob, layout] = codesign_fixture(12, 2);
        CHECK(audit_pre_encryption_code_directories(blob, layout).empty());
    }
    for (uint32_t offset : {0u, 44u, 0xffffffffu}) {
        auto [blob, layout] = codesign_pre_encryption_fixture(12, 2);
        be32_at(blob, layout.signature_offset + 20 + 92, offset);
        if (offset == 0) {
            CHECK(audit_pre_encryption_code_directories(blob, layout).empty());
        } else {
            CHECK_THROWS(audit_pre_encryption_code_directories(blob, layout));
        }
    }
    auto [blob, layout] = codesign_pre_encryption_fixture(12, 2);
    size_t start = layout.signature_offset + 20;
    be32_at(blob, start + 8, 0x20600);
    be32_at(blob, start + 4, 96);
    CHECK_THROWS(audit_pre_encryption_code_directories(blob, layout));
}

TEST(fairplay_codesign_sha384_matches_known_answer) {
    // FIPS 180-2 "abc" vector.
    auto digest = fairplay::detail::sha384(view(std::string_view("abc")));
    CHECK_EQ(hex_lower(digest), std::string("cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                                            "8086072ba1e7cc2358baeca134c825a7"));
}
