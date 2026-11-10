#pragma once

namespace p2::platform {

// What a retrace shows: the external frame buffer the game flushed, or black.
struct VideoFrame {
    void* frame_buffer;
    bool black;
    unsigned width, height;
    unsigned retrace;
};

// Called on the guest CPU at each retrace, after the frame buffer registers
// latch; it hands presentation to the renderer and must not block.
using VideoPresenter = void (*)(const VideoFrame&);
void set_video_presenter(VideoPresenter);

}
