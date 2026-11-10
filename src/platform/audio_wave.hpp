#pragma once

#include <cstdint>

namespace p2::platform::audio {

// JAudio wave data in ARAM is big-endian file data. AFC frames hold 16 samples:
// a header byte (scale in the high nibble, predictor in the low one) and 4-bit
// (9-byte frame) or 2-bit (5-byte frame) residuals, high bits first.
struct AfcHistory {
    std::int16_t newest = 0;
    std::int16_t older = 0;
};

constexpr unsigned afc_frame_samples = 16;

// coefficients: the 16 Q11 predictor pairs (JASDsp's DSPADPCM_FILTER, native u16).
// Updates history to the frame's last two samples.
void decode_afc_frame(const std::uint8_t* frame, bool two_bit, const std::uint16_t* coefficients,
                      AfcHistory& history, std::int16_t (&samples)[afc_frame_samples]);

inline std::int16_t pcm8_sample(const std::uint8_t* data) {
    return static_cast<std::int16_t>(static_cast<std::int8_t>(data[0]) * 256);
}

inline std::int16_t pcm16_sample(const std::uint8_t* data) {
    return static_cast<std::int16_t>((data[0] << 8) | data[1]);
}

}
