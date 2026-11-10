// C library behaviour the game depends on where the host's differs.
#include <cstdint>

namespace {
// MSL's rand(): the C standard's example generator, 15-bit results. The game
// scales by its own RAND_MAX (32768) and seeds with OSGetTick().
std::uint32_t next = 1;
}

extern "C" {

int rand() {
    next = next * 1103515245u + 12345u;
    return int((next >> 16) & 0x7fff);
}

void srand(unsigned seed) { next = seed; }

}
