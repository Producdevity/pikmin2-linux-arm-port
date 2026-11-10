#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace JASDsp {
struct Fxline;
}

namespace p2::platform {

// The DSP running JAudio's microcode, implemented on the CPU (src/platform/audio.md).
// JAudio's DSP driver (DspBoot, DSPSendCommands2, DsetupTable, DsyncFrame,
// DSPReleaseHalt2, ...) and the SDK mailbox reads are defined in audio_dsp.cpp.

// The tables JAudio registers with the setup command.
struct DspTables {
    void* channels = nullptr;  // JASDsp::TChannel[voices]
    std::uint32_t voices = 0;
    // DSPRES_FILTER: 64 phases of 4 resampling taps, then oscillator waves and,
    // from entry 512, the 128-entry quarter sine the automatic mixer pans with.
    const std::uint16_t* resample = nullptr;
    const std::uint16_t* adpcm = nullptr;  // DSPADPCM_FILTER: 16 Q11 predictor pairs.
    JASDsp::Fxline* effects = nullptr;     // Four effect lines.
};

// The mailbox commands with host pointers, as the driver sends them after
// converting guest addresses. They run in order on the DSP's host thread;
// completions are DSP interrupts that call the DspBoot callback with one mail.
void dsp_setup(const DspTables& tables, void (*acknowledged)(std::uint16_t));
void dsp_sync_frame(std::uint32_t subframes, std::int16_t* left, std::int16_t* right, std::uint16_t mixer_level);
void dsp_release(std::uint32_t group, std::uint16_t active_map);

struct DspStats {
    std::uint64_t frames, subframes, mails;
};
DspStats dsp_stats();

namespace dsp {

constexpr unsigned subframe_samples = 80;
constexpr unsigned group_voices = 16;
constexpr std::size_t channel_bytes = 0x180;

// The microcode's mixing, run synchronously. A subframe is begin_subframe, the
// four voice groups in order, then end_subframe.
class Mixer {
public:
    void setup(const DspTables& tables);
    // Once per frame command, before its subframes.
    void begin_frame();
    void begin_subframe();
    void mix_group(unsigned group, std::uint16_t active_map);
    void end_subframe(std::int16_t* left, std::int16_t* right, std::uint16_t mixer_level);

private:
    struct EffectLine {
        std::int16_t* history = nullptr;
        unsigned blocks = 0;
        unsigned position = 0;
        bool active = false;
        std::array<std::int16_t, 8> tail{};
    };
    using Bus = std::array<std::int64_t, subframe_samples>;

    void mix_voice(unsigned index);
    void effect_returns();
    void effect_writes();

    DspTables tables_;
    // Main left and right, then the inputs of effect lines 0-3, in Q15.
    std::array<Bus, 6> buses_{};
    std::array<EffectLine, 4> lines_{};
    // Oscillator pattern 2 (type 11), rewritten every frame.
    std::array<std::int16_t, 64> evolving_{};
};

}

}
