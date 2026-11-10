#pragma once

#include <string>

namespace p2::platform {

// Reads gamedata/sys/fst.bin and serves gamedata/files through the DVD API.
void initialize_dvd(const std::string& gamedata);

}
