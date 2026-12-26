#pragma once

namespace p2::application {

int run(int argc, char** argv, int (*guest_main)());

const char* build_id();

}
