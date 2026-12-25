#include <cstdint>

namespace {
// MSL's rand(): 15-bit results, which the game scales by its own RAND_MAX (32768).
std::uint32_t next = 1;
}

extern "C" {

int rand() {
    next = next * 1103515245u + 12345u;
    return int((next >> 16) & 0x7fff);
}

void srand(unsigned seed) { next = seed; }

}
