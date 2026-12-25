#pragma once

namespace p2::dev {

// Runs the P2_DEV actions on the game thread, once per PADRead.
void on_pad_read();

}
