// Guest service address space and dispatch for SAP's imported symbols
// (port of ipatool-rs sap_shims.rs).
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace ipa::emu {
class Engine;
}

namespace ipa::sap {

constexpr uint64_t kShimBase = 0x0000'7ff8'8000'0000;
constexpr uint64_t kShimCodeSize = 0x80000;
constexpr uint64_t kShimSize = 0x100000;

class SapShims {
public:
    SapShims();
    ~SapShims();
    SapShims(SapShims&&) noexcept;
    SapShims& operator=(SapShims&&) noexcept;

    // Attach one service-area hook. The entire code area contains RET stubs,
    // so resolving a new import only changes the dispatch table.
    void install(emu::Engine& engine);
    // Stable address for `name`: a known service, data symbol, or an
    // "unsupported import" slot that faults when called.
    uint64_t resolve(const std::string& name);
    void add_zero_aliases(std::span<const char* const> names);
    void set_core_exports(const std::vector<std::pair<std::string, uint64_t>>& exports);
    std::optional<std::string> take_fault();

    struct State;

    // Test helpers.
    enum class HandlerKind { Return, Unchanged, Unsupported, Other };
    HandlerKind handler_kind(uint64_t address) const;
    uint64_t handler_value(uint64_t address) const;  // Return(value)

private:
    std::shared_ptr<State> state_;
    bool installed_ = false;
};

}  // namespace ipa::sap
