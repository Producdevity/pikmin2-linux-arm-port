#pragma once

#include <chrono>
#include <string>

namespace p2::platform {

// Inserts the memory cards: slot A is Dolphin's GCI folder for the boot disc's
// region under saves_dir (<saves_dir>/USA/Card A), created if missing; slot B
// stays empty. Without a usable folder slot A is empty too. Call before the game
// starts; the game mounts the card itself.
void initialize_card(const std::string& saves_dir);
// Waits up to timeout for the card requests already made to reach the folder; for the
// exit path. Returns false when some are still running.
bool finish_card_writes(std::chrono::milliseconds timeout);

}
