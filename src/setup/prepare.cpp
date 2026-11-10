#include "setup/prepare.hpp"

#ifndef PIKMIN2_GPVE01_DOL_SHA1
#error "PIKMIN2_GPVE01_DOL_SHA1 must name the decomp's main.dol SHA-1"
#endif

namespace pikmin2::setup {

starlet::disc::Game supported_game(const starlet::disc::Manifest* manifest) {
    return {"Pikmin 2 (USA)", {{"GPVE01", 0, 0, PIKMIN2_GPVE01_DOL_SHA1, manifest}}};
}

} // namespace pikmin2::setup
