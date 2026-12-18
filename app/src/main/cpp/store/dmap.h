// Bounded DAAP/DMAP tag encoding and decoding for purchase history (dmap.rs).
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>

#include "core/bytes.h"

namespace ipa::store::dmap {

Bytes tag(std::string_view name, BytesView payload);
Bytes uint8(std::string_view name, uint8_t value);
Bytes uint32(std::string_view name, uint32_t value);
Bytes string(std::string_view name, std::string_view value);

using Visitor = std::function<void(std::string_view name, BytesView payload)>;
void walk(BytesView data, const Visitor& visit);
std::optional<uint64_t> first_uint(BytesView data, std::string_view target);

}  // namespace ipa::store::dmap
