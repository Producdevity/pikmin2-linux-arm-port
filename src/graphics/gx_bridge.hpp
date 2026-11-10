#pragma once

#include <cstdint>
#include <functional>

namespace starlet::gx {
class GlesRenderer;
}

namespace p2::platform {
struct VideoFrame;
}

namespace p2::graphics {

// The GX as the game sees it. Guest threads write commands through the
// write-gather pipe (native/gx_fifo.h); this module hands them to a GPU thread,
// which owns Starlet's decoder and the renderer and runs the commands in order:
// draws, EFB copies, the draw-done and token interrupts, and VI presentation.
// GX addresses are native addresses below 512 MiB (platform/low_memory.hpp).
struct GpuSetup {
    starlet::gx::GlesRenderer* renderer = nullptr;
    int efb_height = 448;
    // Runs on the GPU thread before decoding starts (adopt the renderer, start its
    // submission thread) and when it stops.
    std::function<void()> start;
    std::function<void()> stop;
    // Drawable size for presentation, read on the GPU thread.
    std::function<void(int&, int&)> drawable_size;
};

void start_gpu(GpuSetup setup);
void stop_gpu();

// VI retrace hook (guest CPU): queues presentation of the frame behind the
// commands written so far.
void present(const p2::platform::VideoFrame& frame);

// Development: the GX command stream failed; the message names the first error.
const char* gpu_failure();

}
