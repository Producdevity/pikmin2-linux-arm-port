#pragma once

#include <cstddef>
#include <cstdint>

namespace p2::platform {

// Decodes one THP video frame of `size` bytes into the GX I8 tiled Y, U and V
// planes (width x height and half that in both directions). Returns 0 or the
// SDK's THPVideoDecode error code; `reason` (optional) receives a description.
std::int32_t decode_thp_video(const std::uint8_t* frame, std::size_t size, std::uint8_t* y, std::uint8_t* u,
                              std::uint8_t* v, const char** reason = nullptr);

}
