// Shared helpers for the FairPlay tests (public vectors only).
#pragma once

#include <cstdint>
#include <string>

#include "core/bytes.h"
#include "core/error.h"
#include "core/fs.h"
#include "core/json.h"
#include "core/operation.h"
#include "tests/test.h"

namespace fairplay_test {

inline ipa::Json load_vectors(const std::string& name) {
    return ipa::Json::parse(ipa::fs::read_text(ipa::test::data_path("fairplay/" + name)));
}

// serde Vec<u8> (JSON array of numbers).
inline ipa::Bytes bytes(const ipa::Json& value) {
    ipa::Bytes out;
    const auto* array = value.as_array();
    if (!array) throw ipa::test::Failure{"expected a byte array"};
    for (const auto& item : *array) out.push_back(uint8_t(*item.as_u64()));
    return out;
}

inline uint64_t number(const ipa::Json& value) { return *value.as_u64(); }
inline std::string text(const ipa::Json& value) { return *value.as_string(); }

// Runs `work` inside a cancelled operation and checks it fails with Cancelled.
template <typename F>
void expect_cancelled(F&& work) {
    ipa::op::Operation operation;
    bool cancelled = false;
    try {
        operation.run([&] {
            operation.cancel();
            work();
        });
    } catch (const ipa::Error& error) {
        cancelled = ipa::op::is_cancellation(error);
    }
    if (!cancelled) throw ipa::test::Failure{"expected cancellation"};
}

// Asserts that `work` throws an ipa::Error whose outermost message (anyhow `{}`) is `message`.
template <typename F>
void expect_error(F&& work, const std::string& message) {
    try {
        work();
    } catch (const ipa::Error& error) {
        if (error.message() != message)
            throw ipa::test::Failure{"unexpected error: " + error.full() + "\n  expected: " + message};
        return;
    }
    throw ipa::test::Failure{"expected error: " + message};
}

// Asserts that some layer of the error chain equals `message`.
template <typename F>
void expect_error_chain(F&& work, const std::string& message) {
    try {
        work();
    } catch (const ipa::Error& error) {
        for (const auto& layer : error.chain()) {
            if (layer == message) return;
        }
        throw ipa::test::Failure{"unexpected error chain: " + std::string(error.what()) + "\n  expected layer: " +
                                 message};
    }
    throw ipa::test::Failure{"expected error: " + message};
}

}  // namespace fairplay_test
