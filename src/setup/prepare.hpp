#pragma once

#include "starlet/disc/install.hpp"

namespace pikmin2::setup {

// Pikmin 2 (USA), GPVE01 disc 0 revision 0. With a manifest, the extracted files must match it.
starlet::disc::Game supported_game(const starlet::disc::Manifest* manifest);

} // namespace pikmin2::setup
