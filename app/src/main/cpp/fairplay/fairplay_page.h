// FairPlay page-key derivation for encrypted Mach-O pages (port of fairplay_page.rs).
#pragma once

#include <cstdint>

#include "core/crypto.h"
#include "fairplay/fairplay_common.h"

namespace ipa::fairplay {

Key16 app_mask_from_logical_key(const Key16& logical);

class PageKeyDeriver {
public:
    static PageKeyDeriver from_logical_key(const Key16& logical);
    Key16 page_key(const uint8_t wrapped[16], uint64_t crypt_offset) const;

private:
    explicit PageKeyDeriver(BytesView effective) : cipher_(effective) {}
    crypto::Aes cipher_;
};

namespace detail {
Key16 page_fold(const Key16& input);
}

}  // namespace ipa::fairplay
