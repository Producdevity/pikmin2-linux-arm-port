// The audio interface DMA. AIInitDMA programs the next block, which the DMA
// latches when the current one finishes; the latch raises the AI interrupt, so
// the game programs the block after it from the callback, as on the console.
#include "platform/audio_ai.hpp"
#include "platform/low_memory.hpp"

#include "platform/guest_cpu.hpp"
#include "platform/host_allocation.hpp"
#include "platform/thread_name.hpp"

#include "Dolphin/ai.h"
#include "Dolphin/os.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace p2::platform {
namespace {

using clock = std::chrono::steady_clock;

// How long a finished block waits for the game to program the next one before
// the DMA replays the previous block, as the hardware does when software is late.
constexpr auto late_wait = std::chrono::milliseconds(12);

[[noreturn]] void fail(const char* message, unsigned a = 0, unsigned b = 0) {
    std::fprintf(stderr, "p2: ai: ");
    std::fprintf(stderr, message, a, b);
    std::fprintf(stderr, "\n");
    std::fflush(nullptr);
    std::abort();
}

// Without a device the DMA still has to finish blocks at the playback rate.
class SilentClock final : public AudioOutput {
public:
    ~SilentClock() override { close(); }
    void open(unsigned sample_rate, AudioPull pull, void* context) override {
        close();
        running_ = true;
        thread_ = std::thread([this, sample_rate, pull, context] {
            p2::platform::name_thread("p2-ai-clock");
            const std::size_t frames = sample_rate / 200;
            std::vector<std::int16_t> slice(frames * 2);
            const auto period = std::chrono::nanoseconds(std::uint64_t(frames) * 1000000000u / sample_rate);
            auto next = clock::now() + period;
            while (running_.load(std::memory_order_acquire)) {
                std::this_thread::sleep_until(next);
                pull(context, slice.data(), frames);
                next += period;
                if (clock::now() - next > period * 8) next = clock::now() + period;
            }
        });
    }
    void close() noexcept override {
        running_ = false;
        if (thread_.joinable()) thread_.join();
    }

private:
    std::atomic<bool> running_{false};
    std::thread thread_;
};

// A programmed DMA block, copied when it is programmed. The DMA reads its
// samples right channel first.
struct Block {
    std::vector<std::int16_t> samples;
    std::size_t frames = 0;
};

// Development: P2_AUDIO_CAPTURE=path.wav records what the output plays, as a
// 16-bit stereo WAV at the AI rate; the header is kept current after each write.
struct Capture {
    std::FILE* file = nullptr;
    unsigned rate = 0;
    std::uint32_t bytes = 0;

    void open(unsigned sample_rate) {
        const char* path = std::getenv("P2_AUDIO_CAPTURE");
        if (!path || (file && rate == sample_rate)) return;
        if (file) {
            std::fprintf(stderr, "p2: ai: capture stops: the rate changed to %u Hz\n", sample_rate);
            std::fclose(file);
            file = nullptr;
            return;
        }
        if (bytes) return;
        file = std::fopen(path, "wb");
        if (!file) {
            std::fprintf(stderr, "p2: ai: cannot write %s\n", path);
            return;
        }
        rate = sample_rate;
        header();
    }
    void write(const std::int16_t* samples, std::size_t frames) {
        if (!file) return;
        std::fwrite(samples, 4, frames, file);
        bytes += std::uint32_t(frames * 4);
        header();
        std::fseek(file, 0, SEEK_END);
    }
    void header() {
        auto u32 = [](std::uint8_t* p, std::uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(v >> (8 * i)); };
        std::uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0,
                              0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 16, 0, 'd', 'a', 't', 'a', 0, 0, 0, 0};
        u32(h + 4, 36 + bytes);
        u32(h + 24, rate);
        u32(h + 28, rate * 4);
        u32(h + 40, bytes);
        std::fseek(file, 0, SEEK_SET);
        std::fwrite(h, 1, sizeof h, file);
        std::fflush(file);
    }
};

struct State {
    std::mutex mutex;
    std::condition_variable programmed;
    AudioOutput* bound = nullptr;
    AudioOutput* output = nullptr;
    SilentClock silent;
    bool initialized = false;
    bool running = false;
    std::uint32_t selector = 0;
    unsigned rate = 0;
    // The DMA registers, and the blocks they and the running transfer use.
    std::uint32_t address = 0, length = 0;
    Block blocks[3];
    int active = -1, pending = -1;
    bool fresh = false;  // Programmed since the last latch.
    std::size_t offset = 0;
    AiStats stats{};
    Capture capture;
};

State& state() {
    static State* s = [] {
        host_allocation_scope host;
        return new State;
    }();
    return *s;
}

// Guest state: the game's DMA callback runs as the AI interrupt.
AIDCallback dma_callback = nullptr;

void dma_interrupt() {
    if (dma_callback) dma_callback();
}

void pull(void* context, std::int16_t* out, std::size_t frames) noexcept {
    auto& s = *static_cast<State*>(context);
    std::size_t written = 0;
    std::unique_lock<std::mutex> lock(s.mutex);
    while (written < frames && s.running) {
        const Block& block = s.blocks[s.active];
        const std::size_t count = std::min(frames - written, block.frames - s.offset);
        const std::int16_t* source = block.samples.data() + s.offset * 2;
        for (std::size_t i = 0; i < count; ++i) {
            out[(written + i) * 2] = source[i * 2 + 1];
            out[(written + i) * 2 + 1] = source[i * 2];
        }
        s.offset += count;
        written += count;
        s.stats.frames += count;
        if (s.offset < block.frames) continue;
        if (!s.fresh) {
            const auto start = clock::now();
            ++s.stats.waits;
            s.programmed.wait_for(lock, late_wait, [&] { return s.fresh || !s.running; });
            s.stats.wait_us += std::uint64_t(
                std::chrono::duration_cast<std::chrono::microseconds>(clock::now() - start).count());
            if (!s.running) break;
            if (!s.fresh) ++s.stats.repeats;
        }
        s.active = s.pending;
        s.offset = 0;
        s.fresh = false;
        ++s.stats.completions;
        lock.unlock();
        raise_interrupt(dma_interrupt);
        lock.lock();
    }
    std::fill(out + written * 2, out + frames * 2, std::int16_t{0});
    s.capture.write(out, frames);
}

// Opens the device at the selector's rate. Called with the DMA stopped.
void open_output(State& s) {
    host_allocation_scope host;
    if (s.output) s.output->close();
    s.output = s.bound;
    if (!s.output) {
        std::fprintf(stderr, "p2: ai: no audio output bound; the DMA runs on a silent clock\n");
        s.output = &s.silent;
    }
    s.rate = ai_output_rate(s.selector);
    s.capture.open(s.rate);
    try {
        s.output->open(s.rate, pull, &s);
    } catch (const std::exception& error) {
        // AIInit is called from game code built without exceptions.
        std::fprintf(stderr, "p2: ai: %s; the DMA runs on a silent clock\n", error.what());
        s.output = &s.silent;
        s.output->open(s.rate, pull, &s);
    }
}

}

void set_audio_output(AudioOutput* output) {
    auto& s = state();
    if (s.initialized) fail("the audio output is bound after AIInit");
    s.bound = output;
}

unsigned ai_output_rate(std::uint32_t selector) { return selector ? 48043 : 32028; }

void ai_init_dma(const void* data, std::uint32_t bytes) {
    const auto address = reinterpret_cast<std::uintptr_t>(data);
    if (!data || (address & 31) || !bytes || (bytes & 31) || bytes > 0x7FFFu * 32)
        fail("invalid DMA block 0x%x (%u bytes)", unsigned(address), bytes);
    auto& s = state();
    int free = 0;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        while (free == s.active || free == s.pending) ++free;
        s.address = std::uint32_t(address);
        s.length = bytes;
    }
    // Only the DMA's active and pending blocks are shared with the device thread.
    Block& block = s.blocks[free];
    {
        host_allocation_scope host;
        block.samples.resize(bytes / 2);
    }
    std::memcpy(block.samples.data(), data, bytes);
    block.frames = bytes / 4;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.pending = free;
        s.fresh = true;
    }
    s.programmed.notify_all();
}

AiStats ai_stats() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    AiStats stats = s.stats;
    stats.running = s.running;
    stats.sample_rate = s.rate;
    return stats;
}

}

using namespace p2::platform;

extern "C" {

void AIInit(u8*) {
    auto& s = state();
    if (s.initialized) return;
    dma_callback = nullptr;
    s.selector = 0;
    open_output(s);
    s.initialized = true;
}

BOOL AICheckInit() { return state().initialized; }

AIDCallback AIRegisterDMACallback(AIDCallback callback) {
    const BOOL enabled = OSDisableInterrupts();
    const AIDCallback previous = dma_callback;
    dma_callback = callback;
    OSRestoreInterrupts(enabled);
    return previous;
}

void AIInitDMA(u32 start_addr, u32 length) {
    void* samples = p2::platform::hardware_to_native(start_addr, length);
    if (!samples) OSPanic(__FILE__, __LINE__, "AI DMA from 0x%08x (0x%x bytes) outside the game's memory", start_addr, length);
    ai_init_dma(samples, length);
}

void AIStartDMA() {
    auto& s = state();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.initialized || s.pending < 0) fail("AIStartDMA before AIInit and AIInitDMA");
        if (s.running) return;
        s.running = true;
        s.active = s.pending;
        s.offset = 0;
        s.fresh = false;
    }
    s.programmed.notify_all();
}

void AIStopDMA() {
    auto& s = state();
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        s.running = false;
    }
    s.programmed.notify_all();
}

BOOL AIGetDMAEnableFlag() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.running;
}

u32 AIGetDMAStartAddr() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.address;
}

u32 AIGetDMALength() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    return s.length;
}

u32 AIGetDMABytesLeft() {
    auto& s = state();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.running) return 0;
    return u32((s.blocks[s.active].frames - s.offset) * 4);
}

u32 AIGetDSPSampleRate() { return state().selector; }

void AISetDSPSampleRate(u32 rate) {
    auto& s = state();
    const u32 selector = rate ? 1 : 0;
    if (selector == s.selector) return;
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.running) fail("AISetDSPSampleRate(%u) while the DMA runs", rate);
    }
    s.selector = selector;
    if (s.initialized) open_output(s);
}

}
