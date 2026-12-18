// Template body of with_sap_signer (included by store_owned.h).
#pragma once

#include <memory>

#include "core/error.h"
#include "sap/sap_signer.h"
#include "store/backend.h"

namespace ipa::store {

template <typename T, typename F>
T with_sap_signer(const SapConfig& config, const HardwareId& hardware_id, const char* open_context,
                  const char* close_context, F&& work) {
    std::unique_ptr<sap::Signer> signer = with_context(open_context, [&] {
        return sap::Signer::open(config, BytesView(hardware_id.data(), hardware_id.size()));
    });
    ActionSigner sign = [&](BytesView body) { return signer->sign(body); };
    std::optional<T> result;
    std::optional<Error> failure;
    try {
        result.emplace(work(sign));
    } catch (...) {
        failure = current_error();
    }
    std::optional<Error> close_failure;
    try {
        with_context(close_context, [&] { signer->close(); });
    } catch (...) {
        close_failure = current_error();
    }
    if (failure && close_failure) {
        // anyhow first.context(second): the close error message becomes the outer context.
        failure->context(close_failure->full());
        throw *failure;
    }
    if (failure) throw *failure;
    if (close_failure) throw *close_failure;
    return std::move(*result);
}

}  // namespace ipa::store
