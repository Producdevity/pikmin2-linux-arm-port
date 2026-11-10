#pragma once

#include <cstddef>
#include <cstdint>

namespace p2::platform {

// The audio interface: the DMA that plays the game's mixed buffers. The output
// device pulls samples on a host thread; each finished DMA block latches the
// next programmed one and raises the AI interrupt, so the game's audio runs at
// the device's playback rate.

// Interleaved native s16 frames, left then right. Pulls are serial.
using AudioPull = void (*)(void* context, std::int16_t* frames, std::size_t count) noexcept;

class AudioOutput {
public:
    virtual ~AudioOutput() = default;
    // Starts pulling at sample_rate Hz. Throws if the device cannot play it.
    virtual void open(unsigned sample_rate, AudioPull pull, void* context) = 0;
    // Stops pulling; no pull runs once it returns.
    virtual void close() noexcept = 0;
};

// The application binds the device before the game initializes AI. Without
// one, AIInit reports it and the DMA runs on a silent host clock.
void set_audio_output(AudioOutput* output);

// The device rate for an AI sample-rate selector: the console's 32 kHz and
// 48 kHz rates are 32028.5 Hz and 48043 Hz, rounded to whole hertz.
unsigned ai_output_rate(std::uint32_t selector);

// AIInitDMA with a host pointer (AIInitDMA takes the guest's 32-bit address).
void ai_init_dma(const void* data, std::uint32_t bytes);

struct AiStats {
    bool running;
    unsigned sample_rate;
    std::uint64_t frames;       // Frames pulled while the DMA ran.
    std::uint64_t completions;  // DMA blocks finished (AI interrupts raised).
    // Blocks that found no newly programmed buffer, those that then replayed the
    // previous one, and the time spent waiting for the game.
    std::uint64_t waits, repeats, wait_us;
};
AiStats ai_stats();

}
