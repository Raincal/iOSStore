// Bounded decoder for Apple's "ZBM\x09" LZBITMAP block stream (port of
// ipatool-rs src/lzbitmap.rs).
#pragma once

#include <cstddef>

#include "core/bytes.h"

namespace ipa::assets::detail {

// Decodes one LZBITMAP stream; throws when the output would exceed `maximum_size`.
Bytes lzbitmap_decompress(BytesView input, size_t maximum_size);

}  // namespace ipa::assets::detail
