#include "platform/second_screen_status.hpp"
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>

namespace p2::second_screen {
namespace {
std::atomic<void (*)()> listener{nullptr};
std::mutex lock;
Status latest;
bool valid = false;
std::uint64_t published_ns = 0;

std::uint64_t steady_ns() {
    return std::uint64_t(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}
void notify() {
    if (const auto changed = listener.load()) changed();
}
}

bool wanted() noexcept { return listener.load() != nullptr; }

void open(void (*changed)()) noexcept { listener.store(changed); }

void publish(const Status& status) noexcept {
    bool changed;
    {
        std::lock_guard<std::mutex> guard(lock);
        published_ns = steady_ns();
        changed = !valid || std::memcmp(&latest, &status, sizeof status) != 0;
        if (changed) std::memcpy(&latest, &status, sizeof status);
        valid = true;
    }
    if (changed) notify();
}

bool current(Status& status) noexcept {
    std::lock_guard<std::mutex> guard(lock);
    if (valid) std::memcpy(&status, &latest, sizeof status);
    return valid;
}

void expire(std::uint64_t max_age_ns) noexcept {
    {
        std::lock_guard<std::mutex> guard(lock);
        if (!valid || steady_ns() < published_ns + max_age_ns) return;
        valid = false;
    }
    notify();
}
}
