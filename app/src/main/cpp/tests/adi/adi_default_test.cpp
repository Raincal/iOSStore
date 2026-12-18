// open_default_machine over the pinned asset cache (needs the assets module).
#include <chrono>
#include <cstdio>
#include <filesystem>

#include "adi/adi_machine.h"
#include "adi/machine.h"
#include "core/config.h"
#include "tests/test.h"

namespace ipa::adi {

TEST(adi_open_default_machine_uses_pinned_assets) {
    EngineConfig config;
    config.cache_dir = test::repo_path("build/test-cache");
    config.state_dir = test::temp_dir();
    set_config(config);
    release_cached_engines();

    using clock = std::chrono::steady_clock;
    for (int round = 0; round < 3; ++round) {
        const auto t0 = clock::now();
        std::unique_ptr<AmdProvider> machine = open_default_machine(config.state_dir);
        const auto t1 = clock::now();
        CHECK(!machine->headers().has_value());
        const auto t2 = clock::now();
        std::printf("     default open %.2f ms, headers %.2f ms\n",
                    std::chrono::duration<double, std::milli>(t1 - t0).count(),
                    std::chrono::duration<double, std::milli>(t2 - t1).count());
        CHECK_EQ(static_cast<AdiMachine*>(machine.get())->reused_engine(), round > 0);
    }
    CHECK(std::filesystem::exists(adi_state_directory(config.state_dir) + "/device_id"));
    CHECK(!std::filesystem::exists(adi_state_directory(config.state_dir) + "/vfs"));
    release_cached_engines();
}

}  // namespace ipa::adi
