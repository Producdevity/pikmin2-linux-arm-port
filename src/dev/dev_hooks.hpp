#pragma once

namespace p2::dev {

// Probe builds only (P2_DEV_TOOLS): runs P2_DEV actions on the game thread, once per PADRead.
void on_pad_read();

}
