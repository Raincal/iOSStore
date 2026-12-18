// LZFSE and LZVN decoders written from Apple's published format (reference
// lzfse 1.0) with the validation rules of the lzfse_rust crate that ipatool-rs
// used: exact block accounting, final FSE states, bit-stream bounds and no
// trailing bytes after the end-of-stream block.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/bytes.h"

namespace ipa::assets::detail {

// Decodes a complete LZFSE stream ("bvx1"/"bvx2"/"bvxn"/"bvx-" blocks ending
// with "bvx$") and appends the output to `out`. Throws ipa::Error when the
// stream is malformed or the decoded size would exceed `max_output`.
void lzfse_decode(BytesView input, Bytes& out, size_t max_output = SIZE_MAX);
Bytes lzfse_decode(BytesView input, size_t max_output = SIZE_MAX);

// Decodes a raw LZVN stream (decmpfs types 7/8) into `dst`, stopping at the
// end-of-stream opcode and ignoring any bytes after it (like Apple's
// lzvn_decode_buffer and the lzvn-core crate). Returns the bytes written.
// Throws when the input is malformed or `dst` is too small.
size_t lzvn_decode_into(BytesView src, MutableBytesView dst);

}  // namespace ipa::assets::detail
