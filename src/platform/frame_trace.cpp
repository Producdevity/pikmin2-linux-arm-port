#include "platform/frame_trace.hpp"

#include "platform/host_allocation.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>

namespace p2::platform {
namespace {

struct Event {
    std::uint64_t microseconds;
    std::uint32_t value;
    char kind;
};

constexpr std::size_t capacity = std::size_t{1} << 18;

struct Trace {
    std::unique_ptr<Event[]> events{new Event[capacity]};
    std::atomic<std::size_t> next{0};
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
};

Trace* trace() {
    // The first event may come from a guest thread, whose allocations come from the game's heap.
    static Trace* t = [] {
        host_allocation_scope host;
        return std::getenv("P2_FRAME_TRACE") ? new Trace : nullptr;
    }();
    return t;
}

}

void frame_event(char kind, std::uint32_t value) {
    Trace* t = trace();
    if (!t) return;
    const std::size_t i = t->next.fetch_add(1, std::memory_order_relaxed);
    if (i >= capacity) return;
    const auto now = std::chrono::steady_clock::now() - t->start;
    t->events[i] = {std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(now).count()), value, kind};
}

void write_frame_trace() {
    Trace* t = trace();
    if (!t) return;
    const char* dir = std::getenv("P2_CAPTURE_DIR");
    const std::string path = std::string(dir ? dir : "/tmp") + "/p2-frames.txt";
    std::FILE* out = std::fopen(path.c_str(), "w");
    if (!out) return;
    const std::size_t count = std::min(t->next.load(), capacity);
    for (std::size_t i = 0; i < count; ++i)
        std::fprintf(out, "%llu %c %u\n", (unsigned long long)t->events[i].microseconds, t->events[i].kind, t->events[i].value);
    std::fclose(out);
    std::printf("Frame trace: %zu events in %s\n", count, path.c_str());
}

}
