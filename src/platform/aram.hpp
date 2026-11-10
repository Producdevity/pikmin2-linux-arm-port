#pragma once

#include <cstddef>
#include <cstdint>

namespace p2::platform {

// ARAM contents, for the DSP (which reads samples from ARAM directly).
std::uint8_t* aram_memory();
std::size_t aram_bytes();

}
