#include "platform/low_memory.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <initializer_list>
#include <mutex>
#include <stdexcept>
#include <string>

#if defined(__linux__)
extern "C" char __executable_start[];
extern "C" char _end[];
#endif

namespace p2::platform {
namespace {

Arena game_arena;

constexpr std::size_t stack_pool_size = std::size_t{96} << 20;
constexpr std::size_t arena_capacity = std::size_t{52} << 20;
std::mutex stack_mutex;
std::uint8_t* stack_pool = nullptr;
std::size_t stack_used = 0;

std::size_t page_size() { return static_cast<std::size_t>(sysconf(_SC_PAGESIZE)); }

std::size_t round_up(std::size_t value, std::size_t unit) { return (value + unit - 1) / unit * unit; }

// Linux honours a free hint without MAP_FIXED, and the H700 kernels (4.9) lack
// MAP_FIXED_NOREPLACE, so each candidate is tried as a hint and checked.
std::uint8_t* try_map(std::uintptr_t hint, std::size_t size, std::uintptr_t limit) {
    if (hint + size > limit) return nullptr;
    void* result = mmap(reinterpret_cast<void*>(hint), size, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (result == MAP_FAILED) return nullptr;
    const auto address = reinterpret_cast<std::uintptr_t>(result);
    if (address + size <= limit) return static_cast<std::uint8_t*>(result);
    munmap(result, size);
    return nullptr;
}

std::uint8_t* map_low(std::size_t size, const char* what, std::uintptr_t limit, std::initializer_list<std::uintptr_t> hints) {
#if !defined(__linux__)
    // macOS reserves the low 4 GiB (__PAGEZERO); host tests there need no low addresses.
    (void)limit;
    (void)hints;
    void* anywhere = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (anywhere == MAP_FAILED) throw std::runtime_error(std::string("cannot map the ") + what);
    return static_cast<std::uint8_t*>(anywhere);
#else
    for (const auto hint : hints)
        if (auto* memory = try_map(hint, size, limit)) return memory;
    throw std::runtime_error(std::string("no low address space for the ") + what);
#endif
}

}

// The arena is part of the executable's zero-initialized data: the linker places
// it below 64 MiB with the rest of the image, the kernel maps it lazily, and the
// brk heap (randomized after the image) always starts above it.
alignas(1 << 20) std::uint8_t arena_storage[arena_capacity];

Arena map_arena(std::size_t size) {
    if (game_arena.base) throw std::logic_error("the game arena is already mapped");
    if (!size) size = arena_capacity;
    if (size > arena_capacity) throw std::runtime_error("the game arena is larger than its reserved space");
    game_arena.base = arena_storage;
    game_arena.size = size;
#if defined(__linux__)
    std::uintptr_t begin = 0, end = 0;
    image_range(begin, end);
    if (end > gx_address_limit) throw std::runtime_error("the executable image ends above the GX's 64 MiB limit");
#endif
    return game_arena;
}

const Arena& arena() { return game_arena; }

void* allocate_stack(std::size_t size) {
    const std::size_t page = page_size();
    size = round_up(size, page);
    std::lock_guard<std::mutex> lock(stack_mutex);
    if (!stack_pool)
        stack_pool = map_low(stack_pool_size, "thread stacks", stack_address_limit,
                             {stack_address_base, 0x18000000, 0x20000000, 0x28000000, 0x30000000});
    if (stack_used + page + size > stack_pool_size) throw std::runtime_error("guest thread stack pool exhausted");
    std::uint8_t* guard = stack_pool + stack_used;
    mprotect(guard, page, PROT_NONE);
    stack_used += page + size;
    return guard + page;
}

void image_range(std::uintptr_t& begin, std::uintptr_t& end) {
#if defined(__linux__)
    begin = reinterpret_cast<std::uintptr_t>(__executable_start);
    end = reinterpret_cast<std::uintptr_t>(_end);
#else
    begin = end = 0;
#endif
}

void* hardware_to_native(std::uint32_t address, std::size_t size) {
    for (const std::uint32_t offset : {0u, 0x80000000u, 0xc0000000u}) {
        const std::uint32_t candidate = address + offset;
        auto* pointer = reinterpret_cast<std::uint8_t*>(static_cast<std::uintptr_t>(candidate));
        if (gx_visible(pointer, size)) return pointer;
        std::lock_guard<std::mutex> lock(stack_mutex);
        if (stack_pool && pointer >= stack_pool && std::size_t(pointer - stack_pool) + size <= stack_used) return pointer;
    }
    return nullptr;
}

bool gx_visible(const void* pointer, std::size_t size) {
    const auto address = reinterpret_cast<std::uintptr_t>(pointer);
    if (address + size < address) return false;
    const auto base = reinterpret_cast<std::uintptr_t>(game_arena.base);
    if (address >= base && address + size <= base + game_arena.size) return true;
    std::uintptr_t begin = 0, end = 0;
    image_range(begin, end);
    return address >= begin && address + size <= end;
}

}
