#pragma once

namespace p2::platform {

// Game memory sits low: physical address p is native address p, and the arena lies below the GX's 64 MiB.
// Call before the GPU driver and SDL map anything low.
void initialize_memory();

}
