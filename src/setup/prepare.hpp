#pragma once

#include "starlet/disc/install.hpp"

namespace pikmin2::setup {

// Pikmin 2 (USA): GPVE01 disc 0 revision 0, with the main.dol SHA-1 the pinned decomp builds.
// With a manifest, the extracted gamedata files must match it.
starlet::disc::Game supported_game(const starlet::disc::Manifest* manifest);

} // namespace pikmin2::setup
