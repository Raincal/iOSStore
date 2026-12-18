// Unicorn-backed execution of Android CoreADI (port of ipatool-rs adi/machine.rs).
//
// libCoreADI.so and libstoreservicescore.so are mapped into an x86-64 Unicorn
// address space, initialized with a persistent 16-hex-character machine
// identifier and the /adi virtual provisioning directory, and driven through
// libstoreservicescore.so's C entry points.
//
// Engine reuse (C++ addition): the Rust engine built a new Unicorn instance for
// every machine, so every Store request re-translated CoreADI's code. Here a
// closed machine whose guest calls all completed normally returns its engine
// to a small process-wide pool after restoring the exact post-load guest state
// (CPU context, image/stub pages, zeroed scratch/heap/stack, allocator state).
// The next open re-runs the same initialization calls with a fresh VFS and
// device_id, so the guest observes the same state as on a new engine while
// Unicorn's translation cache stays warm.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "adi/adi_machine.h"
#include "adi/shims.h"
#include "core/bytes.h"

namespace ipa::assets {
struct AdiAssetBundle;
}
namespace ipa::emu {
class Engine;
}

namespace ipa::adi {

// adi::STORE_DSID: Store-scoped ADI domain (-1 / 0xFFFF_FFFF_FFFF_FFFF).
inline constexpr int64_t STORE_DSID = -1;

struct PreparedEngine;

class AdiMachine final : public AmdProvider {
public:
    // `state_dir` is the ADI state directory (<state>/adi). `env` must outlive
    // the machine (tests pass a deterministic environment).
    //
    // Fresh engine (exactly like ipatool-rs); `bundle` is only read during open().
    static std::unique_ptr<AdiMachine> open(const std::string& state_dir, const assets::AdiAssetBundle& bundle,
                                            const ShimEnvironment& env = ShimEnvironment::system());
    // Reuses a pooled engine prepared from the same libraries and environment
    // when one is idle; otherwise builds one that joins the pool when closed.
    static std::unique_ptr<AdiMachine> open_pooled(const std::string& state_dir,
                                                   std::shared_ptr<const assets::AdiAssetBundle> bundle,
                                                   const ShimEnvironment& env = ShimEnvironment::system());
    ~AdiMachine() override;

    std::optional<AmdHeaders> headers() override;
    std::pair<Bytes, uint32_t> start_provisioning(BytesView spim) override;
    void end_provisioning(uint32_t session, BytesView ptm, BytesView tk) override;
    void destroy_provisioning(uint32_t session) override;
    // Returns (mid, srm) in the order ipatool-rs AdiMachine::synchronize returns them.
    std::pair<Bytes, Bytes> synchronize(BytesView sim) override;
    void erase_provisioning() override;

    const std::string& state_dir() const { return state_dir_; }
    // Whether this machine runs on an engine taken from the pool (tests).
    bool reused_engine() const { return reused_; }

private:
    AdiMachine() = default;
    static std::unique_ptr<AdiMachine> start(const std::string& state_dir, std::unique_ptr<PreparedEngine> prepared,
                                             bool reused);
    void initialize(const std::string& device_id);
    template <typename F>
    decltype(auto) with_scratch(F&& f);
    uint64_t scratch(const uint8_t* data, size_t data_len, uint64_t size);
    uint64_t scratch_reserve(uint64_t size) { return scratch(nullptr, 0, size); }
    uint64_t scratch_bytes(BytesView data) { return scratch(data.data(), data.size(), data.size()); }
    uint64_t scratch_c_string(std::string_view value);
    uint64_t invoke(uint64_t function, std::initializer_list<uint64_t> arguments);
    int32_t invoke_i32(uint64_t function, std::initializer_list<uint64_t> arguments) {
        return int32_t(uint32_t(invoke(function, arguments)));
    }
    Bytes consume_u32_buffer(uint64_t ptr_field, uint64_t len_field);
    uint64_t read_u64(uint64_t address) const;
    uint32_t read_u32(uint64_t address) const;
    void flush_vfs();

    std::unique_ptr<PreparedEngine> prepared_;
    emu::Engine* engine_ = nullptr;  // owned by prepared_
    Shims* shims_ = nullptr;         // owned by prepared_
    std::string state_dir_;
    uint64_t scratch_cursor_ = 0;
    bool reused_ = false;
};

// Drops idle pooled engines (e.g. on memory pressure). Safe at any time.
void release_cached_engines();

namespace detail {
// load_or_create_device_id (exposed for tests).
std::string load_or_create_device_id(const std::string& state_dir, const ShimEnvironment& env);
// check_adi: throws "ADI <context>: <description> (<code>)" when code != 0.
void check_adi(std::string_view context, int32_t code);
}  // namespace detail

}  // namespace ipa::adi
