#include "platform/memory.hpp"

#include "starlet/os/game_memory.hpp"
#include "starlet/os/os_core.hpp"

#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace p2::platform {
namespace {

#ifndef P2_ARENA_MIB
#define P2_ARENA_MIB 52
#endif
// Instrumented (PGO training) builds pass a smaller P2_ARENA_MIB so their larger image still fits.
constexpr std::size_t arena_capacity = std::size_t{P2_ARENA_MIB} << 20;
constexpr std::size_t stack_pool_size = std::size_t{96} << 20;

}

// Part of the executable's zero-initialized data: the linker places it below 64 MiB with the rest
// of the image (the executable links without PIE), the kernel maps it lazily, and the brk heap
// starts above it.
alignas(1 << 20) std::uint8_t arena_storage[arena_capacity];

void initialize_memory() {
    starlet::os::set_memory_map({0});
    starlet::os::set_arena(arena_storage, arena_capacity);
#if defined(__linux__)
    std::uintptr_t begin = 0, end = 0;
    starlet::os::image_range(begin, end);
    if (end > starlet::os::gx_window_size) throw std::runtime_error("the executable image ends above the GX's 64 MiB window");
#endif
    // JKRAram DMAs into buffers on guest stacks, so the stacks are game memory too.
    const std::uintptr_t hints[] = {0x10000000, 0x18000000, 0x20000000, 0x28000000, 0x30000000};
    starlet::os::set_stack_pool(stack_pool_size, 0x40000000, hints, sizeof hints / sizeof hints[0]);
    starlet::os::OsConfig config;
    std::memcpy(config.game_id, "GPVE01", 6);
    starlet::os::initialize_os(config);
}

}

extern "C" {

// JKRHeap reserves the SDK allocator's heap table and builds its own heaps on the rest;
// the SDK allocator itself is not used by the game.
void* OSInitAlloc(void* arenaStart, void* arenaEnd, int maxHeaps) {
    constexpr std::size_t descriptor = 12;
    auto* start = static_cast<std::uint8_t*>(arenaStart) + std::size_t(maxHeaps) * descriptor;
    if (start > arenaEnd) return nullptr;
    return reinterpret_cast<void*>((reinterpret_cast<std::uintptr_t>(start) + 31) & ~std::uintptr_t{31});
}

}
