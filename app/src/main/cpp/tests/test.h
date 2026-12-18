// Minimal self-registering test framework for host builds.
//
//   TEST(sha256_matches_vector) { CHECK_EQ(ipa::crypto::sha256_hex(...), "..."); }
//
// Run: build/host/ipa_test_<module> [substring-filter]
#pragma once

#include <format>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace ipa::test {

struct Case {
    const char* name;
    const char* file;
    std::function<void()> body;
};

std::vector<Case>& registry();

struct Registrar {
    Registrar(const char* name, const char* file, std::function<void()> body) {
        registry().push_back({name, file, std::move(body)});
    }
};

struct Failure {
    std::string message;
};

template <typename T>
std::string show(const T& value) {
    if constexpr (requires(std::ostream& out) { out << value; }) {
        std::ostringstream out;
        out << value;
        return out.str();
    } else {
        return "<value>";
    }
}

// Absolute path of a fixture under tests/data.
std::string data_path(const std::string& relative);
// Absolute path inside the repository (e.g. build/test-cache material).
std::string repo_path(const std::string& relative);
// A fresh private temporary directory removed at process exit.
std::string temp_dir();
// Path without ".ipa" of the private FairPlay sample in build/test-cache/fairplay:
// $IPA_FAIRPLAY_SAMPLE names it, otherwise the first "<name>.ipa" there (by name)
// that is not a "<name>.decrypted.ipa". Empty when there is none.
std::string fairplay_sample_base();

}  // namespace ipa::test

#define IPA_TEST_CONCAT2(a, b) a##b
#define IPA_TEST_CONCAT(a, b) IPA_TEST_CONCAT2(a, b)

#define TEST(name)                                                                         \
    static void name();                                                                    \
    static ::ipa::test::Registrar IPA_TEST_CONCAT(name, _registrar)(#name, __FILE__, name); \
    static void name()

#define CHECK(condition)                                                                       \
    do {                                                                                       \
        if (!(condition))                                                                      \
            throw ::ipa::test::Failure{std::format("{}:{}: CHECK({}) failed", __FILE__, __LINE__, \
                                                   #condition)};                               \
    } while (0)

#define CHECK_EQ(actual, expected)                                                                \
    do {                                                                                          \
        const auto& ipa_actual_ = (actual);                                                       \
        const auto& ipa_expected_ = (expected);                                                   \
        if (!(ipa_actual_ == ipa_expected_))                                                      \
            throw ::ipa::test::Failure{std::format("{}:{}: CHECK_EQ({}, {}) failed\n  actual:   {}\n  expected: {}", \
                                                   __FILE__, __LINE__, #actual, #expected,        \
                                                   ::ipa::test::show(ipa_actual_),                \
                                                   ::ipa::test::show(ipa_expected_))};           \
    } while (0)

#define CHECK_THROWS(expression)                                                                   \
    do {                                                                                           \
        bool ipa_threw_ = false;                                                                   \
        try {                                                                                      \
            (void)(expression);                                                                    \
        } catch (const ::ipa::test::Failure&) {                                                    \
            throw;                                                                                 \
        } catch (...) {                                                                            \
            ipa_threw_ = true;                                                                     \
        }                                                                                          \
        if (!ipa_threw_)                                                                           \
            throw ::ipa::test::Failure{std::format("{}:{}: expected exception from {}", __FILE__, \
                                                   __LINE__, #expression)};                        \
    } while (0)
