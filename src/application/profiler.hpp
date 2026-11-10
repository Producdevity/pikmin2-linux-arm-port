#pragma once

namespace p2::application {

// Development (P2_PROFILE=<Hz>): starts sampling every thread's program counter.
void start_profiler();
// Writes the samples; called on the exit paths. Does nothing when not profiling.
void write_profile();
// Marks a presentation (profile frame marks, P2_FRAME_STATS); called on the GL thread.
void profile_frame();

}
