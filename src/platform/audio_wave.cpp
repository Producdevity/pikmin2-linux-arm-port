#include "platform/audio_wave.hpp"

#include <algorithm>

namespace p2::platform::audio {

void decode_afc_frame(const std::uint8_t* frame, bool two_bit, const std::uint16_t* coefficients,
                      AfcHistory& history, std::int16_t (&samples)[afc_frame_samples]) {
    const unsigned scale = frame[0] >> 4;
    const unsigned predictor = frame[0] & 15;
    const std::int64_t first = static_cast<std::int16_t>(coefficients[predictor * 2]);
    const std::int64_t second = static_cast<std::int16_t>(coefficients[predictor * 2 + 1]);
    for (unsigned i = 0; i < afc_frame_samples; ++i) {
        int residual;
        if (two_bit) {
            const unsigned bits = (frame[1 + i / 4] >> (6 - 2 * (i % 4))) & 3;
            residual = bits < 2 ? int(bits) : int(bits) - 4;
        } else {
            const unsigned bits = (frame[1 + i / 2] >> (i % 2 ? 0 : 4)) & 15;
            residual = bits < 8 ? int(bits) : int(bits) - 16;
        }
        // The residual and the prediction are summed in Q11; a 2-bit residual
        // carries two more bits of scale. The arithmetic shift floors.
        const std::int64_t delta = std::int64_t(residual) * (std::int64_t{1} << (scale + (two_bit ? 13 : 11)));
        const std::int64_t sum = delta + first * history.newest + second * history.older;
        const auto sample = static_cast<std::int16_t>(std::clamp<std::int64_t>(sum >> 11, -32768, 32767));
        samples[i] = sample;
        history.older = history.newest;
        history.newest = sample;
    }
}

}
