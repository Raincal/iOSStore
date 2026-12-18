// Synthetic Mach-O / SINF / model builders shared by the FairPlay tests
// (ports of the Rust test fixtures; public synthetic data only).
#pragma once

#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <tuple>
#include <vector>

#include "core/bytes.h"
#include "core/crypto.h"
#include "fairplay/fairplay_page.h"
#include "fairplay/fairplay_supf.h"

namespace fairplay_test {

using ipa::Bytes;
using ipa::BytesView;
using Record = ipa::fairplay::PageRecord;
using Key16 = ipa::fairplay::Key16;

constexpr size_t kPage = ipa::fairplay::kPageBytes;

inline void le32_at(Bytes& out, size_t offset, uint32_t value) { ipa::store_le32(out.data() + offset, value); }
inline void be32_at(Bytes& out, size_t offset, uint32_t value) { ipa::store_be32(out.data() + offset, value); }

inline Key16 filled16(uint8_t value) {
    Key16 key;
    key.fill(value);
    return key;
}

inline Record filled32(uint8_t value) {
    Record record;
    record.fill(value);
    return record;
}

// FairPlay page CBC encryption with the derived page key and record IV.
inline void encrypt_page(Bytes& image, size_t offset, const Key16& logical, const Record& record,
                         uint64_t crypt_offset) {
    Key16 key = ipa::fairplay::PageKeyDeriver::from_logical_key(logical).page_key(record.data(), crypt_offset);
    ipa::crypto::Aes cipher(BytesView(key.data(), 16));
    uint8_t previous[16];
    std::memcpy(previous, record.data() + 16, 16);
    for (size_t chunk = offset; chunk < offset + kPage; chunk += 16) {
        for (size_t i = 0; i < 16; ++i) image[chunk + i] ^= previous[i];
        cipher.encrypt_block(image.data() + chunk);
        std::memcpy(previous, image.data() + chunk, 16);
    }
}

inline std::array<uint8_t, 32> sha256(BytesView bytes) { return ipa::crypto::sha256(bytes); }

// fairplay_decrypt::tests::encrypted_fixture
inline std::tuple<Bytes, Record, Bytes> encrypted_fixture(const Key16& logical) {
    Record record;
    for (size_t i = 0; i < 32; ++i) record[i] = uint8_t(i + 1);
    Bytes source(kPage * 3, 0);
    le32_at(source, 0, 0xfeedfacf);
    le32_at(source, 4, 0x0100000c);
    le32_at(source, 8, 2);
    le32_at(source, 16, 2);
    le32_at(source, 20, 40);
    le32_at(source, 32, 0x2c);
    le32_at(source, 36, 24);
    le32_at(source, 40, uint32_t(kPage));
    le32_at(source, 44, uint32_t(kPage));
    le32_at(source, 48, 1);
    le32_at(source, 56, 0x1d);
    le32_at(source, 60, 16);
    le32_at(source, 64, uint32_t(kPage * 2));
    le32_at(source, 68, 20 + 44 + 2 * 32);
    Bytes plaintext(kPage);
    for (size_t i = 0; i < kPage; i += 4) ipa::store_le32(plaintext.data() + i, 0xd503201f);
    std::memcpy(source.data() + kPage, plaintext.data(), kPage);
    encrypt_page(source, kPage, logical, record, kPage);
    Bytes directory(44 + 2 * 32, 0);
    be32_at(directory, 0, 0xfade0c02);
    be32_at(directory, 4, uint32_t(directory.size()));
    be32_at(directory, 8, 0x20000);
    be32_at(directory, 16, 44);
    be32_at(directory, 28, 2);
    be32_at(directory, 32, uint32_t(kPage * 2));
    directory[36] = 32;
    directory[37] = 2;
    directory[39] = 12;
    for (size_t slot = 0; slot < 2; ++slot) {
        auto digest = sha256(BytesView(source).subspan(slot * kPage, kPage));
        std::memcpy(directory.data() + 44 + slot * 32, digest.data(), 32);
    }
    Bytes signature(20, 0);
    be32_at(signature, 0, 0xfade0cc0);
    be32_at(signature, 4, uint32_t(20 + directory.size()));
    be32_at(signature, 8, 1);
    be32_at(signature, 16, 20);
    ipa::append(signature, directory);
    le32_at(source, 68, uint32_t(signature.size()));
    std::memcpy(source.data() + kPage * 2, signature.data(), signature.size());
    return {source, record, plaintext};
}

// fairplay_decrypt::tests::pre_encryption_fixture_with_records_and_shift
inline std::tuple<Bytes, std::vector<Record>, Bytes> pre_encryption_fixture(
    const Key16& logical, uint8_t shift = 12, std::optional<std::vector<Record>> chosen = std::nullopt) {
    auto [original, record, unused] = encrypted_fixture(logical);
    (void)unused;
    std::vector<Record> records = chosen ? *chosen : std::vector<Record>{record, filled32(0x47)};
    Bytes source(kPage * 4, 0);
    std::memcpy(source.data(), original.data(), kPage);
    le32_at(source, 44, uint32_t(2 * kPage));
    le32_at(source, 64, uint32_t(3 * kPage));
    size_t page_size = shift == 0 ? 3 * kPage : size_t(1) << shift;
    size_t slots = (3 * kPage + page_size - 1) / page_size;
    size_t pre_offset = 96 + slots * 32;
    size_t signature_size = 20 + 96 + 2 * slots * 32;
    le32_at(source, 68, uint32_t(signature_size));
    Bytes plaintext(2 * kPage);
    for (size_t i = 0; i < plaintext.size(); ++i) plaintext[i] = uint8_t(i * 37 + 7);
    std::memcpy(source.data() + kPage, plaintext.data(), plaintext.size());
    Bytes directory(signature_size - 20, 0);
    be32_at(directory, 0, 0xfade0c02);
    be32_at(directory, 4, uint32_t(directory.size()));
    be32_at(directory, 8, 0x20500);
    be32_at(directory, 16, 96);
    be32_at(directory, 28, uint32_t(slots));
    be32_at(directory, 32, uint32_t(3 * kPage));
    directory[36] = 32;
    directory[37] = 2;
    directory[39] = shift;
    be32_at(directory, 92, uint32_t(pre_offset));
    le32_at(source, 48, 0);
    auto slot_digest = [&](size_t slot) {
        size_t end = std::min((slot + 1) * page_size, 3 * kPage);
        return sha256(BytesView(source).subspan(slot * page_size, end - slot * page_size));
    };
    for (size_t slot = 0; slot < slots; ++slot) {
        auto digest = slot_digest(slot);
        std::memcpy(directory.data() + pre_offset + slot * 32, digest.data(), 32);
    }
    le32_at(source, 48, 1);
    for (size_t index = 0; index < records.size(); ++index) {
        size_t offset = (index + 1) * kPage;
        encrypt_page(source, offset, logical, records[index], offset);
    }
    for (size_t slot = 0; slot < slots; ++slot) {
        auto digest = slot_digest(slot);
        std::memcpy(directory.data() + 96 + slot * 32, digest.data(), 32);
    }
    size_t start = 3 * kPage;
    be32_at(source, start, 0xfade0cc0);
    be32_at(source, start + 4, uint32_t(signature_size));
    be32_at(source, start + 8, 1);
    be32_at(source, start + 16, 20);
    std::memcpy(source.data() + start + 20, directory.data(), directory.size());
    return {source, records, plaintext};
}

// SINF atoms (fairplay_key::tests).
inline Bytes atom(std::string_view type, BytesView payload) {
    Bytes result(8);
    ipa::store_be32(result.data(), uint32_t(payload.size() + 8));
    std::memcpy(result.data() + 4, type.data(), 4);
    ipa::append(result, payload);
    return result;
}

inline Bytes be32_bytes(uint32_t value) {
    Bytes out(4);
    ipa::store_be32(out.data(), value);
    return out;
}

inline Bytes sinf(uint32_t user, uint32_t key, BytesView priv) {
    Bytes fields;
    ipa::append(fields, atom("user", be32_bytes(user)));
    ipa::append(fields, atom("key ", be32_bytes(key)));
    ipa::append(fields, atom("priv", priv));
    return atom("sinf", atom("schi", fields));
}

inline void identity_tables(uint8_t* bytes, size_t size) {
    for (size_t offset = 0; offset + 256 <= size; offset += 256) {
        for (size_t i = 0; i < 256; ++i) bytes[offset + i] = uint8_t(i);
    }
}

constexpr size_t kTableBytes = 16 * 256;
constexpr size_t kV1Bytes = 8 + 4 + 4 + 32 + 16 + 16 + kTableBytes;

inline Bytes v1_model(const Key16& key) {
    Bytes model(kV1Bytes, 0);
    std::memcpy(model.data(), "FPSENR1\0", 8);
    ipa::store_le32(model.data() + 8, 1);
    ipa::store_le32(model.data() + 12, uint32_t(kV1Bytes));
    std::memcpy(model.data() + 48, key.data(), 16);
    identity_tables(model.data() + 80, model.size() - 80);
    return model;
}

inline Key16 inner_key() {
    return {0x01, 0x23, 0x45, 0x67, 0x89, 0xab, 0xcd, 0xef, 0xf0, 0xde, 0xbc, 0x9a, 0x78, 0x56, 0x34, 0x12};
}

// A legacy (version 1 model) SINF whose priv decrypts with `aes_key`.
inline Bytes legacy_sinf(const Key16& aes_key, uint32_t user, uint32_t key) {
    ipa::crypto::Aes cipher(BytesView(aes_key.data(), 16));
    Bytes plaintext;
    const std::pair<const char*, size_t> atoms[] = {{"key ", 24}, {"iviv", 24}, {"tmpr", 24}, {"righ", 88}, {"name", 264}};
    for (size_t index = 0; index < 5; ++index) {
        Bytes body(atoms[index].second - 8, 0);
        if (index == 0) std::memcpy(body.data(), inner_key().data(), 16);
        ipa::append(plaintext, atom(atoms[index].first, body));
    }
    uint8_t previous[16];
    std::memset(previous, 0x11, 16);
    Bytes protected_bytes(previous, previous + 16);
    for (size_t offset = 0; offset < 416; offset += 16) {
        uint8_t block[16];
        for (size_t i = 0; i < 16; ++i) block[i] = plaintext[offset + i] ^ previous[i];
        cipher.encrypt_block(block);
        protected_bytes.insert(protected_bytes.end(), block, block + 16);
        std::memcpy(previous, block, 16);
    }
    protected_bytes.insert(protected_bytes.end(), plaintext.begin() + 416, plaintext.end());
    return sinf(user, key, protected_bytes);
}

}  // namespace fairplay_test

namespace fairplay_test {

// fairplay_ipa::tests::model_and_sinf: a version 1 model and a SINF (selector
// 7:9) whose logical key is `logical`.
inline std::pair<Bytes, Bytes> model_and_sinf(const Key16& logical) {
    Bytes model = v1_model(filled16(0x42));
    Key16 inner;
    for (uint32_t word = 0; word < 4; ++word) {
        uint32_t value = ipa::le32(logical.data() + word * 4) - (13 + word) * 0xa6b13d89u;
        ipa::store_be32(inner.data() + word * 4, value);
    }
    ipa::crypto::Aes cipher(BytesView(filled16(0x42).data(), 16));
    Bytes plaintext;
    const std::pair<const char*, size_t> atoms[] = {{"key ", 24}, {"iviv", 24}, {"tmpr", 24}, {"righ", 88}, {"name", 264}};
    for (size_t index = 0; index < 5; ++index) {
        Bytes body(atoms[index].second - 8, 0);
        if (index == 0) std::memcpy(body.data(), inner.data(), 16);
        ipa::append(plaintext, atom(atoms[index].first, body));
    }
    Bytes priv(16, 0x11);
    uint8_t previous[16];
    std::memset(previous, 0x11, 16);
    for (size_t offset = 0; offset < 416; offset += 16) {
        uint8_t block[16];
        for (size_t i = 0; i < 16; ++i) block[i] = plaintext[offset + i] ^ previous[i];
        cipher.encrypt_block(block);
        priv.insert(priv.end(), block, block + 16);
        std::memcpy(previous, block, 16);
    }
    priv.resize(priv.size() + 8, 0);
    return {model, sinf(7, 9, priv)};
}

// fairplay_ipa::tests::supf_records: a v5 SUPF for one arm64e architecture.
inline Bytes supf_records(const std::vector<Record>& records) {
    Bytes arch;
    ipa::append(arch, be32_bytes(0x0100000c));
    ipa::append(arch, be32_bytes(2));
    ipa::append(arch, be32_bytes(uint32_t(records.size())));
    for (const auto& record : records) ipa::append(arch, BytesView(record.data(), 32));
    Bytes bytes = {5, 0, 0, 0};
    ipa::append(bytes, be32_bytes(uint32_t(4 + 4 + arch.size())));
    ipa::append(bytes, be32_bytes(1));
    ipa::append(bytes, be32_bytes(uint32_t(arch.size())));
    ipa::append(bytes, arch);
    return bytes;
}

}  // namespace fairplay_test
