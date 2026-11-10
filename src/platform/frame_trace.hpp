#pragma once

#include <cstdint>

namespace p2::platform {

// Development (P2_FRAME_TRACE): timestamps of the steps between a frame's last draw
// and its presentation, written to $P2_CAPTURE_DIR/p2-frames.txt at exit, one
// "microseconds kind value" line per event. Kinds:
//   r retrace timer fired      R retrace handled by the guest
//   d GXSetDrawDone            D draw done reached the GPU thread
//   e GXWaitDrawDone returned  S VISetNextFrameBuffer
//   F VIFlush                  P present on the GPU thread
//   W swap on the GL thread
void frame_event(char kind, std::uint32_t value = 0);
void write_frame_trace();

}
