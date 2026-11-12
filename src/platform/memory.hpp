#pragma once

namespace p2::platform {

// Pikmin 2's memory on starlet::os: game memory sits low (physical address p is native
// address p), the arena is a 52 MiB block of the executable's zero-initialized data below
// the GX's 64 MiB, guest stacks come from a pool below 1 GiB. Then the console's boot
// state for GPVE01. Call first, before the GPU driver and SDL map anything low.
void initialize_memory();

}
