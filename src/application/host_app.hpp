#pragma once

namespace p2::application {

// Runs guest_main on the guest CPU and returns the process status.
int run(int argc, char** argv, int (*guest_main)());

const char* build_id();

}
