#pragma once

namespace p2::game {

// Guest threads' operator new and delete use the game's current JKRHeap.
void install_game_heap();

}
