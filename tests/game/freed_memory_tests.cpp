// Every way the game's heaps free memory must report the freed range, and never a live block (patch 0064).
#include "platform/memory.hpp"
#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/os_core.hpp"

#include "JSystem/JKernel/JKRHeap.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace {

struct Range {
    std::uintptr_t begin, end;
};
Range reported[64];
int reports = 0;
int failures = 0;

void observe(const void* data, std::size_t bytes, bool write) {
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    if (write && reports < 64) reported[reports++] = {begin, begin + bytes};
}
bool touched(const void* data, std::size_t bytes) {
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    for (int i = 0; i < reports; ++i)
        if (begin < reported[i].end && reported[i].begin < begin + bytes) return true;
    return false;
}
bool covered(const void* data, std::size_t bytes) {
    const auto begin = reinterpret_cast<std::uintptr_t>(data);
    for (int i = 0; i < reports; ++i)
        if (reported[i].begin <= begin && begin + bytes <= reported[i].end) return true;
    return false;
}
void expect(bool ok, const char* what) {
    std::printf("%s: %s\n", ok ? "ok" : "FAIL", what);
    failures += !ok;
}

constexpr u32 size = 0x1000;
constexpr u32 heap_size = 0x10000;

int run_tests() {
    JKRHeap* root = JKRExpHeap::createRoot(1, false);

    JKRHeap* heap = JKRExpHeap::create(heap_size, root, false);
    reports = 0;
    void* freed = heap->alloc(size, 0x20);
    void* live = heap->alloc(size, 0x20);
    expect(reports == 0, "an allocation reports nothing");
    heap->free(freed);
    expect(covered(freed, size) && !touched(live, size), "JKRExpHeap free");

    reports = 0;
    heap->resize(live, size / 2);
    expect(covered(static_cast<u8*>(live) + size / 2, size / 2) && !touched(live, size / 2),
           "JKRExpHeap resize to a smaller size");

    void* tail = heap->alloc(size, -0x20);
    reports = 0;
    heap->freeTail();
    expect(covered(tail, size) && !touched(live, size / 2), "JKRExpHeap freeTail");

    reports = 0;
    heap->freeAll();
    expect(covered(live, size / 2), "JKRExpHeap freeAll");

    live = heap->alloc(size, 0x20);
    reports = 0;
    heap->destroy();
    expect(covered(live, size), "JKRExpHeap destroy");

    heap = JKRSolidHeap::create(heap_size, root, false);
    live = heap->alloc(size, 0x20);
    tail = heap->alloc(size, -0x20);
    reports = 0;
    heap->freeTail();
    expect(covered(tail, size) && !touched(live, size), "JKRSolidHeap freeTail");

    reports = 0;
    heap->freeAll();
    expect(covered(live, size), "JKRSolidHeap freeAll");

    live = heap->alloc(size, 0x20);
    reports = 0;
    heap->destroy();
    expect(covered(live, size), "JKRSolidHeap destroy");
    return failures;
}

}

int main() {
    p2::platform::initialize_memory();
    starlet::os::set_dma_observer(observe);
    const int result = starlet::os::run_main_thread(run_tests);
    std::fflush(stdout);
    std::_Exit(result ? 1 : 0);
}
