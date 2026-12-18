// Ports of the fairplay_current, fairplay_current/{outer,state,tags} and
// fairplay_page unit tests (public synthetic vectors only).
#include <array>
#include <cstring>

#include "core/crypto.h"
#include "fairplay/current/current.h"
#include "fairplay/fairplay.h"
#include "fairplay/fairplay_key.h"
#include "fairplay/fairplay_page.h"
#include "tests/fairplay/fixtures.h"

using namespace ipa;
using namespace ipa::fairplay;
using namespace fairplay_test;

namespace {

std::array<uint8_t, 16> hex16(std::string_view value) {
    Bytes bytes = from_hex(value);
    std::array<uint8_t, 16> out{};
    std::memcpy(out.data(), bytes.data(), 16);
    return out;
}

}  // namespace

TEST(fairplay_account_class_keys_match_pinned_go_for_public_synthetic_inputs) {
    Json vectors = load_vectors("fairplay-current-recovery-public-vectors.json");
    const auto& classes = *vectors["classes"].as_array();
    CHECK_EQ(classes.size(), size_t(32));
    for (const auto& item : classes) {
        Bytes hardware = bytes(item["hardware"]);
        SecretKey16 key = current::account_key(hardware, uint32_t(number(item["user"])), uint32_t(number(item["key"])));
        CHECK(equal(BytesView(key), bytes(item["class_key"])));
    }
}

TEST(fairplay_authenticates_current_containers_and_recovers_identical_go_models_and_routes) {
    Json vectors = load_vectors("fairplay-current-recovery-public-vectors.json");
    const auto& controls = *vectors["controls"].as_array();
    CHECK_EQ(controls.size(), size_t(2));
    bool high_slot = false;
    for (const auto& control : controls) high_slot |= number(control["slot"]) >= 14;
    CHECK(high_slot);
    static constexpr std::pair<const char*, const char*> kRouteFields[] = {
        {"root_version", "RootVersion"},
        {"account_version", "AccountVersion"},
        {"type_cursor", "TypeCursor"},
        {"type_length", "TypeLength"},
        {"sign_cursor", "SignCursor"},
        {"sign_length", "SignLength"},
        {"value_cursor", "ValueCursor"},
        {"value_length", "ValueLength"},
        {"selected_record_index", "SelectedRecordIndex"},
        {"selected_payload_offset", "SelectedPayloadOffset"},
        {"selected_window_offset", "SelectedWindowOffset"},
    };
    for (const auto& control : controls) {
        Bytes container = bytes(control["container"]);
        Bytes hardware = bytes(control["hardware"]);
        Bytes sinf = bytes(control["sinf"]);
        current::DecodedSidb decoded = current::decode(container, hardware);
        CHECK_EQ(crypto::sha256_hex(decoded.body), text(control["body_sha256"]));
        current::RecoveredEnrollment result = current::recover(container, hardware, sinf);
        CHECK_EQ(crypto::sha256_hex(result.model), text(control["model_sha256"]));
        CHECK_EQ(result.state_sha256, text(control["state_sha256"]));
        CHECK_EQ(result.layout.selected_slot, size_t(number(control["slot"])));
        CHECK_EQ(result.layout.source_bytes, size_t(number(control["source_bytes"])));
        Json route = result.route.to_json();
        for (const auto& [ours, reference] : kRouteFields) CHECK(route[ours] == control["route"][reference]);
        CurrentSinfModel model = CurrentSinfModel::parse(result.model);
        (void)model.logical_key(sinf);
        CHECK(inspect_sinf(sinf).current_layout);
    }
}

TEST(fairplay_rejects_metadata_fallback_tampering_unknown_tags_and_cancellation) {
    Json vectors = load_vectors("fairplay-current-recovery-public-vectors.json");
    for (const auto& control : *vectors["controls"].as_array()) {
        Bytes container = bytes(control["container"]);
        Bytes hardware = bytes(control["hardware"]);
        Bytes sinf = bytes(control["sinf"]);
        // A valid metadata record must not replace the selected route.
        CHECK_THROWS(current::recover(container, hardware, bytes(control["trap_sinf"])));
        for (size_t offset : {size_t(0), container.size() / 2, container.size() - 1}) {
            Bytes changed = container;
            changed[offset] ^= 1;
            CHECK_THROWS(current::recover(changed, hardware, sinf));
        }
        SinfSelector selector = parse_sinf_selector(sinf);
        current::DecodedSidb decoded = current::decode(container, hardware);
        size_t tag = decoded.layout.root_cursor + 4;
        decoded.body[tag] ^= 1;
        CHECK_THROWS(current::select(decoded.body, hardware, selector));
        Bytes other_hardware = hardware;
        other_hardware[0] ^= 1;
        CHECK_THROWS(current::recover(container, other_hardware, sinf));
        expect_cancelled([&] { current::recover(container, hardware, sinf); });
    }
}

TEST(fairplay_recovery_failures_carry_model_preparation_context) {
    Json vectors = load_vectors("fairplay-current-recovery-public-vectors.json");
    const auto& control = (*vectors["controls"].as_array())[0];
    Bytes container = bytes(control["container"]);
    Bytes hardware = bytes(control["hardware"]);
    container[container.size() - 1] ^= 1;
    expect_error([&] { current::recover(container, hardware, bytes(control["sinf"])); },
                 "Model preparation checks failed");
}

TEST(fairplay_outer_complete_semantic_iterations_match_pinned_go_on_public_synthetic_state) {
    Json vectors = load_vectors("fairplay-current-outer-public-vectors.json");
    const auto& iterations = *vectors["iterations"].as_array();
    CHECK_EQ(iterations.size(), size_t(32));
    for (const auto& vector : iterations) {
        size_t n = size_t(number(vector["index"]));
        std::array<uint32_t, 167> table;
        for (size_t i = 0; i < 167; ++i) table[i] = (uint32_t(i) + 1) * 0x9e3779b9u ^ uint32_t(n) * 0x1234567u;
        current::outer::detail::OuterState state;
        for (size_t i = 0; i < 5; ++i) state.words[i] = (uint32_t(i) + 1) * 0x31415927u ^ uint32_t(n) * 0x1b2b3b4bu;
        for (size_t i = 0; i < 6; ++i) state.hardware[i] = uint8_t(n * 17 + i * 37);
        state.hardware_index = n % 6;
        for (size_t i = 0; i < state.codec.size(); ++i) state.codec[i] = uint8_t(i * 29 + n * 13);
        for (size_t i = 0; i < state.source.size(); ++i) state.source[i] = uint8_t(i * 31 + n * 19);
        for (size_t i = 0; i < state.tail.size(); ++i) state.tail[i] = uint8_t(i * 41 + n * 3);
        for (size_t i = 0; i < state.writer.size(); ++i) state.writer[i] = uint8_t(i * 43 + n * 5);
        state.optional_word = 0;
        static constexpr uint32_t kX1[3] = {0x60319d83, 0x60319e4b, 0x60319d87};
        uint32_t x1 = kX1[n % 3];
        uint32_t seed = uint32_t(n) * 0xf1234567u + 0x0a782fecu;
        uint32_t next = current::outer::detail::full_iteration(table, uint32_t(n * 13 % 167), state, x1, seed);
        CHECK_EQ(next, uint32_t(number(vector["next"])));
        crypto::Sha256 hash;
        auto word = [&](uint32_t value) {
            uint8_t le[4];
            store_le32(le, value);
            hash.update(le, 4);
        };
        for (uint32_t value : table) word(value);
        for (uint32_t value : state.words) word(value);
        hash.update(state.hardware.data(), state.hardware.size());
        uint8_t index = uint8_t(state.hardware_index);
        hash.update(&index, 1);
        hash.update(state.codec.data(), state.codec.size());
        hash.update(state.source.data(), state.source.size());
        hash.update(state.tail.data(), state.tail.size());
        hash.update(state.writer.data(), state.writer.size());
        for (uint32_t value : {state.optional_word, x1, seed}) word(value);
        CHECK_EQ(hex_lower(hash.finish()), text(vector["sha256"]));
    }
}

TEST(fairplay_outer_derives_content_selected_boundary_and_source_matching_go) {
    Json vectors = load_vectors("fairplay-current-outer-public-vectors.json");
    Bytes container = bytes(vectors["container"]);
    Bytes hardware = bytes(vectors["hardware"]);
    auto derived = current::outer::derive_selection_source(container, hardware);
    const Json& layout = vectors["layout"];
    current::outer::Layout expected{size_t(number(layout["codec_bytes"])),    size_t(number(layout["payload_offset"])),
                                    size_t(number(layout["payload_bytes"])),  size_t(number(layout["source_bytes"])),
                                    size_t(number(layout["selector_modulus"])), size_t(number(layout["selected_slot"])),
                                    size_t(number(layout["root_cursor"])),    size_t(number(layout["iterations"]))};
    CHECK(derived.layout == expected);
    CHECK_EQ(crypto::sha256_hex(derived.source), text(vectors["source_sha256"]));
    Bytes changed = container;
    changed[derived.layout.payload_offset + 17] ^= 1;
    auto other = current::outer::derive_selection_source(changed, hardware);
    CHECK(equal(other.source, derived.source));  // body authentication is a separate gate
    CHECK_THROWS(current::outer::derive_selection_source(BytesView(container).first(container.size() - 1), hardware));
    CHECK_THROWS(current::outer::derive_selection_source(container, BytesView(hardware).first(5)));
    changed[3] ^= 1;
    CHECK_THROWS(current::outer::derive_selection_source(changed, hardware));
    expect_cancelled([&] { current::outer::derive_selection_source(container, hardware); });
}

TEST(fairplay_state_authenticates_openssl_known_answer_and_rejects_every_changed_boundary) {
    Bytes source(256, 0);
    for (size_t i = 0; i < 16; ++i) source[i] = uint8_t(i) ^ 0x1b;
    Bytes container = {0, 7, 0, 11};
    append(container, std::string_view("public synthetic authentication fixture"));
    append(container, Bytes{0x75, 0xd6, 0x82, 0xd7, 0x3c, 0xa1, 0x53, 0x47, 0x16, 0xa0, 0x2f, 0xa2, 0x47, 0x9b,
                            0x3f, 0xae});
    current::authenticate_container(container, source);
    for (size_t offset : {size_t(0), size_t(4), container.size() - 1}) {
        Bytes changed = container;
        changed[offset] ^= 1;
        CHECK_THROWS(current::authenticate_container(changed, source));
    }
    source[0] ^= 1;
    CHECK_THROWS(current::authenticate_container(container, source));
    for (size_t length : {0, 15, 32, 255, 257, 321, 336}) {
        CHECK_THROWS(current::authenticate_container(container, Bytes(length, 0)));
    }
}

TEST(fairplay_tags_match_pinned_go_codebooks_for_public_synthetic_identities) {
    Json vectors = load_vectors("fairplay-current-tag-public-vectors.json");
    const auto& items = *vectors.as_array();
    CHECK_EQ(items.size(), size_t(32));
    for (const auto& vector : items) {
        Bytes hardware = bytes(vector["hardware"]);
        Bytes before = hardware;
        current::Codebook codebook = current::generate_codebook(hardware);
        crypto::Sha256 hash;
        for (uint32_t word : codebook.words) {
            uint8_t be[4];
            store_be32(be, word);
            hash.update(be, 4);
        }
        CHECK_EQ(hex_lower(hash.finish()), text(vector["sha256"]));
        CHECK(hardware == before);
    }
}

TEST(fairplay_tags_reject_invalid_identity_and_observe_cancellation) {
    for (size_t length : {0, 5, 7}) CHECK_THROWS(current::generate_codebook(Bytes(length, 0)));
    expect_cancelled([] { current::generate_codebook(Bytes{0, 1, 2, 3, 4, 5}); });
}

TEST(fairplay_page_matches_go_page_key_vectors) {
    Key16 logical, wrapped;
    for (size_t i = 0; i < 16; ++i) {
        logical[i] = uint8_t(i + 1);
        wrapped[i] = uint8_t(i + 0x40);
    }
    CHECK(app_mask_from_logical_key(logical) == hex16("788a1ded63ac217fa650e6fc2e1ac183"));
    CHECK(fairplay::detail::page_fold(wrapped) == hex16("7932f6cfdf98456cc67a6a6d742174e2"));
    PageKeyDeriver deriver = PageKeyDeriver::from_logical_key(logical);
    CHECK(deriver.page_key(wrapped.data(), 0x4000) == hex16("1ab89876c564bd74ad78399082aac803"));
    CHECK(deriver.page_key(wrapped.data(), 0x5000) == hex16("69697c739ee6d719220cdf18efe879e4"));
}
