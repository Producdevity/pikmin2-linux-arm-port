#pragma once

#include <cstddef>
#include <cstdint>

namespace p2::platform {

// Every address the game holds must fit in 32 bits: the decompilation stores
// pointers in u32 fields and casts them to u32, and GX addresses are 32-bit.
// The executable is linked without PIE, so its image sits low; this module
// places the game arena and guest thread stacks low as well.
//
// The GX's copy destination and TLUT load registers hold an address shifted
// right by 5 in 21 bits, as the console's 24 MiB of main memory needed, so
// everything the GX reads or writes must lie below 64 MiB.
inline constexpr std::uintptr_t gx_address_limit = std::uintptr_t{1} << 26;
// Hardware that the game hands addresses to (GX, DMA engines, the DSP) decodes
// 26 physical address bits; the game converts with OSCachedToPhysical, which
// leaves the 0x80000000 cached-segment offset in the upper bits.
inline void* physical_to_native(std::uint32_t address) {
    return reinterpret_cast<void*>(static_cast<std::uintptr_t>(address & (gx_address_limit - 1)));
}
// Guest thread stacks lie in [0x10000000, 0x40000000): there, a stack address and
// the arena's addresses stay distinct under every reading hardware_to_native tries.
inline constexpr std::uintptr_t stack_address_base = 0x10000000;
inline constexpr std::uintptr_t stack_address_limit = 0x40000000;

// The game hands DMA engines and the DSP a pointer, OSCachedToPhysical(pointer)
// (pointer - 0x80000000) or OSCachedToUncached(pointer) (pointer + 0x40000000), in
// 32 bits. Returns the game memory (arena, executable image or a guest stack) that
// holds size bytes at address under one of those readings, or nullptr.
void* hardware_to_native(std::uint32_t address, std::size_t size);

struct Arena {
    std::uint8_t* base = nullptr;
    std::size_t size = 0;
};

// The game arena (MEM1): 52 MiB reserved in the executable's image, below
// gx_address_limit; size 0 takes all of it. Call once, before the game starts.
Arena map_arena(std::size_t size);
const Arena& arena();

// Low, page-aligned stack memory with a guard page below it.
void* allocate_stack(std::size_t size);

// True when [pointer, pointer + size) lies in memory the game may hand to the GX:
// the arena or the executable's own image.
bool gx_visible(const void* pointer, std::size_t size);

// The executable image's address range (non-PIE, so it starts low).
void image_range(std::uintptr_t& begin, std::uintptr_t& end);

}
