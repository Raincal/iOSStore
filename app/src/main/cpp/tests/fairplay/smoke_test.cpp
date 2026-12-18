#include "tests/test.h"
#include "fairplay/fairplay_ipa.h"

TEST(fairplay_macho_architecture_names) {
    using ipa::fairplay::detail::macho_architecture;
    CHECK_EQ(macho_architecture(0x0100000c, 2), std::string("arm64e"));
    CHECK_EQ(macho_architecture(0x0100000c, 0), std::string("arm64"));
    CHECK_EQ(macho_architecture(7, 3), std::string("cpu-0x7"));
}
