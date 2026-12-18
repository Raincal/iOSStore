#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <string>
#include <unistd.h>

#include "core/error.h"
#include "tests/test.h"

namespace ipa::test {

std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

std::string data_path(const std::string& relative) {
    return std::string(IPA_TEST_DATA_DIR) + "/" + relative;
}

std::string repo_path(const std::string& relative) {
    return std::string(IPA_REPO_ROOT) + "/" + relative;
}

namespace {
std::vector<std::string>& temp_dirs() {
    static std::vector<std::string> dirs;
    return dirs;
}
void cleanup() {
    for (const auto& dir : temp_dirs()) {
        std::error_code ignored;
        std::filesystem::remove_all(dir, ignored);
    }
}
}  // namespace

std::string temp_dir() {
    static bool registered = false;
    if (!registered) {
        std::atexit(cleanup);
        registered = true;
    }
    std::string pattern = (std::filesystem::temp_directory_path() / "ipa-test-XXXXXX").string();
    char* made = mkdtemp(pattern.data());
    if (!made) {
        std::perror("mkdtemp");
        std::abort();
    }
    std::filesystem::permissions(made, std::filesystem::perms::owner_all);
    temp_dirs().push_back(made);
    return made;
}

std::string fairplay_sample_base() {
    const std::filesystem::path dir = repo_path("build/test-cache/fairplay");
    if (const char* name = std::getenv("IPA_FAIRPLAY_SAMPLE"); name && *name) {
        std::string base = (dir / name).string();
        if (base.ends_with(".ipa")) base.resize(base.size() - 4);
        return base;
    }
    std::vector<std::string> bases;
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(dir, error)) {
        std::string file = entry.path().filename().string();
        if (!file.ends_with(".ipa") || file.ends_with(".decrypted.ipa")) continue;
        bases.push_back((dir / file.substr(0, file.size() - 4)).string());
    }
    std::sort(bases.begin(), bases.end());
    return bases.empty() ? std::string() : bases.front();
}

}  // namespace ipa::test

int main(int argc, char** argv) {
    std::string filter = argc > 1 ? argv[1] : "";
    int passed = 0, failed = 0, skipped = 0;
    for (const auto& test : ipa::test::registry()) {
        if (!filter.empty() && std::string(test.name).find(filter) == std::string::npos) {
            ++skipped;
            continue;
        }
        try {
            test.body();
            ++passed;
            std::printf("ok   %s\n", test.name);
        } catch (const ipa::test::Failure& failure) {
            ++failed;
            std::printf("FAIL %s\n  %s\n", test.name, failure.message.c_str());
        } catch (const ipa::Error& error) {
            ++failed;
            std::printf("FAIL %s\n  ipa::Error: %s\n", test.name, error.full().c_str());
        } catch (const std::exception& error) {
            ++failed;
            std::printf("FAIL %s\n  exception: %s\n", test.name, error.what());
        } catch (...) {
            ++failed;
            std::printf("FAIL %s\n  unknown exception\n", test.name);
        }
        std::fflush(stdout);
    }
    std::printf("\n%d passed, %d failed, %d filtered out\n", passed, failed, skipped);
    return failed == 0 ? 0 : 1;
}
