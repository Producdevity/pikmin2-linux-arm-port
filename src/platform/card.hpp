#pragma once

#include <string>

namespace p2::platform {

// Inserts the memory cards: slot A is the GCI folder <saves_dir>/card_a,
// created if missing; slot B stays empty. Without a usable folder slot A is
// empty too. Call before the game starts; the game mounts the card itself.
void initialize_card(const std::string& saves_dir);

}
