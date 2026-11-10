#pragma once

#include "platform/audio_ai.hpp"

#include <cstdint>
#include <memory>

namespace p2::platform {

struct SdlAudioStats {
    unsigned sample_rate;
    unsigned buffer_frames;  // The device buffer SDL granted.
    unsigned peak;           // Largest sample magnitude produced.
    std::uint64_t frames, nonzero_samples;
    std::uint64_t late;  // Times the device queue was found empty: an audible gap.
};

// The firmware's SDL2 audio on its default route, fed through SDL's queue. It
// never changes system volume, mute or mixer settings. Create and destroy it
// outside guest code.
class SdlAudioOutput final : public AudioOutput {
public:
    SdlAudioOutput();
    ~SdlAudioOutput() override;
    void open(unsigned sample_rate, AudioPull pull, void* context) override;
    void close() noexcept override;
    SdlAudioStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
