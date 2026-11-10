#include "platform/sdl_audio_output.hpp"

#include "platform/host_allocation.hpp"
#include "platform/thread_name.hpp"

#include <SDL.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace p2::platform {

struct SdlAudioOutput::Impl {
    SDL_AudioDeviceID device = 0;
    AudioPull pull = nullptr;
    void* context = nullptr;
    std::thread feeder;
    std::atomic<bool> feeding{false};
    std::atomic<unsigned> rate{0}, buffer{0}, peak{0};
    std::atomic<std::uint64_t> frames{0}, nonzero{0}, late{0};
    bool queue_failed = false;

    void produce(std::vector<std::int16_t>& slice) noexcept {
        pull(context, slice.data(), slice.size() / 2);
        unsigned high = 0;
        std::uint64_t count = 0;
        for (const int value : slice) {
            if (value) ++count;
            high = std::max(high, unsigned(value < 0 ? -value : value));
        }
        unsigned old = peak.load(std::memory_order_relaxed);
        while (old < high && !peak.compare_exchange_weak(old, high, std::memory_order_relaxed)) {}
        frames.fetch_add(slice.size() / 2, std::memory_order_relaxed);
        nonzero.fetch_add(count, std::memory_order_relaxed);
        if (SDL_QueueAudio(device, slice.data(), Uint32(slice.size() * sizeof(std::int16_t))) && !queue_failed) {
            queue_failed = true;
            std::fprintf(stderr, "p2: audio: SDL_QueueAudio failed: %s\n", SDL_GetError());
        }
    }

    // DMA completions must stay evenly spaced even when the device takes its
    // whole buffer at once (2048 frames or more on some firmware), or several
    // blocks would finish back to back, faster than the game mixes them. One
    // ~5 ms slice is queued per tick on a steady clock; the queue holds the
    // device buffer plus four slices, which also absorbs clock drift between the
    // device and the host.
    void feed() noexcept {
        p2::platform::name_thread("p2-audio-feed");
        SDL_SetThreadPriority(SDL_THREAD_PRIORITY_HIGH);
        const unsigned hz = rate.load(), size = hz / 200;
        const std::size_t device_frames = buffer.load();
        const std::size_t target = device_frames + 4 * size, high = device_frames + 8 * size;
        std::vector<std::int16_t> slice(std::size_t(size) * 2);
        const auto tick = std::chrono::nanoseconds(std::uint64_t(size) * 1000000000u / hz);
        while (feeding.load(std::memory_order_acquire) && SDL_GetQueuedAudioSize(device) / 4 < target) produce(slice);
        auto next = std::chrono::steady_clock::now() + tick;
        while (feeding.load(std::memory_order_acquire)) {
            std::this_thread::sleep_until(next);
            const auto now = std::chrono::steady_clock::now();
            next = now - next > 4 * tick ? now + tick : next + tick;
            std::size_t queued = SDL_GetQueuedAudioSize(device) / 4;
            if (!queued) late.fetch_add(1, std::memory_order_relaxed);
            if (queued > high) continue;
            produce(slice);
            queued += size;
            while (queued < std::size_t(size) * 2 && feeding.load(std::memory_order_acquire)) {
                produce(slice);
                queued += size;
            }
        }
    }
};

SdlAudioOutput::SdlAudioOutput() {
    host_allocation_scope host;
    impl_ = std::make_unique<Impl>();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO))
        throw std::runtime_error(std::string("SDL audio initialization: ") + SDL_GetError());
}

SdlAudioOutput::~SdlAudioOutput() {
    close();
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}

void SdlAudioOutput::close() noexcept {
    impl_->feeding.store(false, std::memory_order_release);
    if (impl_->feeder.joinable()) impl_->feeder.join();
    if (impl_->device) {
        SDL_CloseAudioDevice(impl_->device);
        impl_->device = 0;
    }
    impl_->pull = nullptr;
    impl_->context = nullptr;
}

void SdlAudioOutput::open(unsigned sample_rate, AudioPull pull, void* context) {
    host_allocation_scope host;
    close();
    auto& s = *impl_;
    s.pull = pull;
    s.context = context;
    s.rate = sample_rate;
    s.peak = 0;
    s.frames = 0;
    s.nonzero = 0;
    s.late = 0;
    s.queue_failed = false;
    SDL_AudioSpec desired{}, obtained{};
    desired.freq = int(sample_rate);
    desired.format = AUDIO_S16SYS;
    desired.channels = 2;
    desired.samples = 512;
    // No allowed changes: SDL converts to whatever the device plays.
    s.device = SDL_OpenAudioDevice(nullptr, 0, &desired, &obtained, 0);
    if (!s.device) throw std::runtime_error(std::string("SDL audio device: ") + SDL_GetError());
    if (obtained.freq != int(sample_rate) || obtained.format != AUDIO_S16SYS || obtained.channels != 2 || !obtained.samples) {
        close();
        throw std::runtime_error("SDL did not keep the s16 stereo format");
    }
    s.buffer = obtained.samples;
    s.feeding.store(true, std::memory_order_release);
    s.feeder = std::thread([&s] { s.feed(); });
    SDL_PauseAudioDevice(s.device, 0);
}

SdlAudioStats SdlAudioOutput::stats() const {
    const auto& s = *impl_;
    return {s.rate.load(), s.buffer.load(), s.peak.load(), s.frames.load(), s.nonzero.load(), s.late.load()};
}

}
