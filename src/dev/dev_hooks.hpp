#pragma once

namespace Game {
struct Navi;
}

namespace p2::dev {

// Runs the P2_DEV actions on the game thread, once per PADRead.
void on_pad_read();

Game::Navi* leader();
bool in_play();
// Brings the field to 100 Pikmin. Calls everyone, or only the new ones, to the leader.
void call_squad(bool everyone);
void tour();

void request_capture(const char* name);
const char* capture_requested();

}
