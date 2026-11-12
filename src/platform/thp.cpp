// The SDK's THP library (THPDec): THPInit, THPVideoDecode and THPAudioDecode.
// Movie data stays big-endian, as read from the disc.
//
// Video frames are baseline JPEG with 4:2:0 sampling. As in the SDK decoder,
// the entropy-coded data has no 0xFF00 byte stuffing and no restart markers: a
// restart interval only realigns the bit stream to a byte and resets the DC
// predictions. Samples go straight into the GX I8 textures THPDraw reads: 8x4
// texel tiles in row-major tile order, so an 8x8 block is two 32-byte runs one
// tile row apart. Dequantization and the inverse DCT follow the SDK: AAN-scaled
// float quantization tables and the AAN float IDCT, rows first, with a 1024
// level shift before the truncating, saturating store to u8.
#include "platform/thp.hpp"

#include "starlet/os/guest_cpu.hpp"
#include "starlet/os/os_core.hpp"

#include "Dolphin/os.h"
#include "native/big_endian.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>

namespace p2::platform {
namespace {

// THPVideoDecode's error codes. The player only tests for non-zero.
enum : std::int32_t {
    bad_syntax = 3,
    bad_precision = 10,
    unsupported_marker = 11,
    bad_component_count = 12,
    missing_huffman_table = 15,
    bad_sampling = 19,
    no_input = 25,
    no_work_area = 26,
    no_output = 27,
    not_initialized = 29,
};

struct Failure {
    std::int32_t code;
    const char* reason;
};

// Position k of the coding order holds the coefficient at natural_order[k]
// (row * 8 + column; ITU-T T.81 figure A.6).
constexpr std::array<std::uint8_t, 64> natural_order{
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
    41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
    30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// sqrt(2) cos(k pi / 16) with 1 for k = 0, as the SDK's single-precision constants.
constexpr std::array<float, 8> aan_scale{1.0f,         1.387039845f, 1.306562965f, 1.175875602f,
                                         1.0f,         0.785694958f, 0.541196100f, 0.275899379f};

// The IDCT's output is eight times too large; the SDK adds 128 << 3 and stores x / 8.
constexpr float level_shift = 1024.0f;

// One-dimensional AAN inverse DCT of eight scaled coefficients, eight times too large.
inline void idct8(float* v, std::size_t stride) {
    const float x0 = v[0], x1 = v[stride], x2 = v[2 * stride], x3 = v[3 * stride];
    const float x4 = v[4 * stride], x5 = v[5 * stride], x6 = v[6 * stride], x7 = v[7 * stride];
    const float sum04 = x0 + x4, difference04 = x0 - x4;
    const float sum26 = x2 + x6, rotation26 = (x2 - x6) * 1.414213562f - sum26;
    const float e0 = sum04 + sum26, e3 = sum04 - sum26;
    const float e1 = difference04 + rotation26, e2 = difference04 - rotation26;
    const float z13 = x5 + x3, z10 = x5 - x3, z11 = x1 + x7, z12 = x1 - x7;
    const float o7 = z11 + z13, o11 = (z11 - z13) * 1.414213562f;
    const float z5 = (z10 + z12) * 1.847759065f;
    const float o10 = z5 - z12 * 1.082392200f, o12 = z5 - z10 * 2.613125930f;
    const float o6 = o12 - o7, o5 = o11 - o6, o4 = o10 - o5;
    v[0] = e0 + o7;
    v[7 * stride] = e0 - o7;
    v[stride] = e1 + o6;
    v[6 * stride] = e1 - o6;
    v[2 * stride] = e2 + o5;
    v[5 * stride] = e2 - o5;
    v[3 * stride] = e3 + o4;
    v[4 * stride] = e3 - o4;
}

// psq_st to u8 with a 2^-3 scale: a saturating, truncating conversion.
inline std::uint8_t store_sample(float scaled) {
    const float value = scaled * 0.125f;
    return value <= 0.0f ? 0 : value >= 255.0f ? 255 : std::uint8_t(value);
}

constexpr unsigned lookup_bits = 9;

// A symbol that a lookup_bits prefix resolves. When its code and the coefficient
// bits that follow both fit, value holds that coefficient and skip covers both.
struct FastSymbol {
    std::int16_t value;
    std::uint8_t skip;
    std::uint8_t symbol;
};

// Canonical Huffman table (T.81 annex C), decoded as in F.2.2.3.
struct Huffman {
    std::array<std::int32_t, 17> max_code{};
    std::array<std::int32_t, 17> offset{};
    std::array<std::uint8_t, 256> values{};
    std::array<FastSymbol, 1 << lookup_bits> fast{};
};

int extend(unsigned bits, unsigned size) {
    return bits < (1u << (size - 1)) ? int(bits) - (1 << size) + 1 : int(bits);
}

// Entropy-coded data, most significant bit first, in a 64-bit cache.
class BitReader {
public:
    BitReader(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) { refill(); }
    // Keeps at least 32 bits cached, enough for one coefficient. Bytes past the end
    // read as zero; overrun() then reports a frame that used them.
    void refill() {
        if (available_ < 32) load();
    }
    unsigned peek(unsigned count) const { return unsigned(buffer_ >> (64 - count)); }
    void skip(unsigned count) {
        buffer_ <<= count;
        available_ -= count;
    }
    void align() { skip(available_ % 8); }
    bool overrun() const { return available_ < padding_; }

private:
    void load() {
        if (size_ - position_ >= 8) {
            std::uint64_t word = 0;
            for (unsigned i = 0; i < 8; ++i) word = word << 8 | data_[position_ + i];
            buffer_ |= word >> available_;
            const unsigned bytes = (63 - available_) / 8;
            position_ += bytes;
            available_ += bytes * 8;
            return;
        }
        while (available_ <= 56) {
            if (position_ < size_)
                buffer_ |= std::uint64_t(data_[position_++]) << (56 - available_);
            else
                padding_ += 8;
            available_ += 8;
        }
    }

    const std::uint8_t* data_;
    std::size_t size_, position_ = 0;
    std::uint64_t buffer_ = 0;
    unsigned available_ = 0, padding_ = 0;
};

struct Coefficient {
    unsigned symbol;
    int value;
};

// Reads a run/size symbol and the coefficient its size announces; a symbol above
// 255 marks an invalid code. The cache must hold at least 31 bits.
inline Coefficient next_coefficient(BitReader& bits, const Huffman& table) {
    unsigned symbol;
    const FastSymbol entry = table.fast[bits.peek(lookup_bits)];
    if (entry.skip) {
        bits.skip(entry.skip);
        if (entry.value) return {entry.symbol, entry.value};
        symbol = entry.symbol;
    } else {
        unsigned length = lookup_bits + 1;
        while (length <= 16 && std::int32_t(bits.peek(length)) > table.max_code[length]) ++length;
        if (length > 16) return {256, 0};
        symbol = table.values[std::size_t(table.offset[length] + std::int32_t(bits.peek(length)))];
        bits.skip(length);
    }
    const unsigned size = symbol & 15;
    if (!size) return {symbol, 0};
    const int value = extend(bits.peek(size), size);
    bits.skip(size);
    return {symbol, value};
}

// A marker segment's payload; its length field counts itself.
class Segment {
public:
    Segment(const std::uint8_t* frame, std::size_t size, std::size_t& position) {
        if (size - position < 2) return;
        const std::size_t length = std::size_t(frame[position]) << 8 | frame[position + 1];
        if (length < 2 || size - position < length) return;
        data_ = frame + position + 2;
        size_ = length - 2;
        valid_ = true;
        position += length;
    }
    bool valid() const { return valid_; }
    bool read(std::uint8_t& value) {
        if (at_ >= size_) return false;
        value = data_[at_++];
        return true;
    }
    bool read16(unsigned& value) {
        std::uint8_t high, low;
        if (!read(high) || !read(low)) return false;
        value = unsigned(high) << 8 | low;
        return true;
    }
    bool done() const { return at_ == size_; }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0, at_ = 0;
    bool valid_ = false;
};

// Decoder state. Only the player's video decode thread decodes, one frame at a time.
struct Decoder {
    std::array<std::array<float, 64>, 4> quantization{};
    std::array<bool, 4> quantization_valid{};
    std::array<Huffman, 4> huffman{};  // DC table n at 2n, AC table n at 2n + 1, as in the SDK
    std::array<bool, 4> huffman_valid{};
    std::array<std::uint8_t, 3> quantization_selector{};
    std::array<const Huffman*, 3> dc{}, ac{};
    unsigned restart_interval = 0;
    unsigned width = 0, height = 0;
    bool have_frame = false;
    std::array<std::uint8_t*, 3> plane{};

    const char* read_quantization(Segment& segment) {
        do {
            std::uint8_t id;
            if (!segment.read(id)) return "THP quantization table is truncated";
            if (id >= 4) return "THP quantization tables are 8-bit, ids 0 to 3";
            std::array<float, 64> natural;
            for (unsigned k = 0; k < 64; ++k) {
                std::uint8_t q;
                if (!segment.read(q)) return "THP quantization table is truncated";
                natural[natural_order[k]] = float(q);
            }
            for (unsigned i = 0; i < 64; ++i)
                quantization[id][i] = float(double(natural[i]) * double(aan_scale[i / 8]) * double(aan_scale[i % 8]));
            quantization_valid[id] = true;
        } while (!segment.done());
        return nullptr;
    }

    const char* read_huffman(Segment& segment) {
        do {
            std::uint8_t kind;
            if (!segment.read(kind)) return "THP Huffman table is truncated";
            if ((kind >> 4) > 1 || (kind & 15) > 1) return "THP Huffman tables are classes 0-1, ids 0-1";
            const unsigned index = (kind & 15) * 2 + (kind >> 4);
            Huffman& table = huffman[index];
            huffman_valid[index] = false;
            std::array<std::uint8_t, 16> counts;
            for (auto& count : counts)
                if (!segment.read(count)) return "THP Huffman table is truncated";
            std::int32_t code = 0, values = 0;
            for (unsigned length = 1; length <= 16; ++length) {
                const std::uint8_t count = counts[length - 1];
                if (count) {
                    table.offset[length] = values - code;
                    code += count;
                    table.max_code[length] = code - 1;
                    values += count;
                    if (code > (1 << length) || values > 256) return "invalid THP Huffman code lengths";
                } else {
                    table.max_code[length] = -1;
                }
                code <<= 1;
            }
            for (std::int32_t i = 0; i < values; ++i)
                if (!segment.read(table.values[std::size_t(i)])) return "THP Huffman table is truncated";
            table.fast = {};
            for (unsigned length = 1; length <= lookup_bits; ++length) {
                const std::int32_t last = table.max_code[length];
                for (std::int32_t prefix = last + 1 - counts[length - 1]; prefix <= last; ++prefix) {
                    const std::uint8_t symbol = table.values[std::size_t(table.offset[length] + prefix)];
                    const unsigned size = symbol & 15, spare = lookup_bits - length;
                    for (unsigned suffix = 0; suffix < 1u << spare; ++suffix) {
                        FastSymbol entry{0, std::uint8_t(length), symbol};
                        if (size && size <= spare) {
                            entry.value = std::int16_t(extend(suffix >> (spare - size), size));
                            entry.skip = std::uint8_t(length + size);
                        }
                        table.fast[(std::size_t(prefix) << spare) | suffix] = entry;
                    }
                }
            }
            huffman_valid[index] = true;
        } while (!segment.done());
        return nullptr;
    }

    Failure read_frame(Segment& segment) {
        std::uint8_t precision, components;
        unsigned frame_height, frame_width;
        if (!segment.read(precision) || !segment.read16(frame_height) || !segment.read16(frame_width) ||
            !segment.read(components))
            return {bad_syntax, "THP frame header is truncated"};
        if (precision != 8) return {bad_precision, "THP video samples are 8-bit"};
        if (components != 3) return {bad_component_count, "THP video has three components"};
        for (unsigned i = 0; i < 3; ++i) {
            std::uint8_t id, sampling, selector;
            if (!segment.read(id) || !segment.read(sampling) || !segment.read(selector))
                return {bad_syntax, "THP frame header is truncated"};
            if (sampling != (i ? 0x11 : 0x22)) return {bad_sampling, "THP video is sampled 4:2:0"};
            if (selector >= 4) return {bad_syntax, "invalid THP quantization table selector"};
            quantization_selector[i] = selector;
        }
        // Whole MCU columns and whole chroma tile rows.
        if (!frame_width || !frame_height || frame_width % 16 || frame_height % 8)
            return {bad_syntax, "THP frame size is not a multiple of 16 x 8"};
        width = frame_width;
        height = frame_height;
        have_frame = true;
        return {0, nullptr};
    }

    Failure read_scan(Segment& segment) {
        std::uint8_t components;
        if (!segment.read(components)) return {bad_syntax, "THP scan header is truncated"};
        if (components != 3) return {bad_component_count, "THP scans cover all three components"};
        for (unsigned i = 0; i < 3; ++i) {
            std::uint8_t id, tables;
            if (!segment.read(id) || !segment.read(tables)) return {bad_syntax, "THP scan header is truncated"};
            const unsigned dc_index = (tables >> 4) * 2, ac_index = (tables & 15) * 2 + 1;
            if (dc_index >= 4 || ac_index >= 4 || !huffman_valid[dc_index] || !huffman_valid[ac_index])
                return {missing_huffman_table, "THP scan selects a missing Huffman table"};
            dc[i] = &huffman[dc_index];
            ac[i] = &huffman[ac_index];
        }
        for (unsigned i = 0; i < 3; ++i)
            if (!quantization_valid[quantization_selector[i]])
                return {bad_syntax, "THP frame selects a missing quantization table"};
        return {0, nullptr};
    }

    // Decodes one block into the 8x8 area at (x, y) of the component's plane.
    const char* block(BitReader& bits, unsigned component, std::int16_t& prediction, unsigned x, unsigned y) {
        const std::array<float, 64>& q = quantization[quantization_selector[component]];
        bits.refill();
        const Coefficient difference = next_coefficient(bits, *dc[component]);
        if (difference.symbol >= 16) return "invalid THP DC difference";
        prediction = std::int16_t(prediction + difference.value);
        alignas(16) std::array<float, 64> c{};
        c[0] = float(prediction) * q[0] + level_shift;
        unsigned rows_with_detail = 0;  // bit r: row r has a non-zero AC coefficient
        for (unsigned k = 1; k < 64;) {
            bits.refill();
            const Coefficient coefficient = next_coefficient(bits, *ac[component]);
            if (coefficient.symbol > 255) return "invalid THP Huffman code";
            if (!(coefficient.symbol & 15)) {
                if (coefficient.symbol != 0xf0) break;
                k += 16;
                continue;
            }
            k += coefficient.symbol >> 4;
            if (k >= 64) return "THP block has more than 64 coefficients";
            const unsigned at = natural_order[k++];
            c[at] = float(coefficient.value) * q[at];
            rows_with_detail |= 1u << (at / 8);
        }
        if (bits.overrun()) return "THP video data ends inside the frame";

        const unsigned plane_width = component ? width / 2 : width;
        const unsigned plane_height = component ? height / 2 : height;
        std::uint8_t* out = plane[component] + std::size_t(y) * plane_width + x * 4;
        alignas(16) std::array<std::uint8_t, 64> samples;
        if (!rows_with_detail) {
            // Every sample of a DC-only block's AAN IDCT equals the DC term.
            samples.fill(store_sample(c[0]));
        } else {
            for (unsigned row = 0; row < 8; ++row)
                if (row == 0 || rows_with_detail & (1u << row)) idct8(c.data() + row * 8, 1);
            for (unsigned column = 0; column < 8; ++column) idct8(c.data() + column, 8);
            for (unsigned i = 0; i < 64; ++i) samples[i] = store_sample(c[i]);
        }
        if (y < plane_height) std::memcpy(out, samples.data(), 32);
        if (y + 4 < plane_height) std::memcpy(out + plane_width * 4, samples.data() + 32, 32);
        return nullptr;
    }

    const char* scan(BitReader bits) {
        const unsigned columns = width / 16, rows = (height + 15) / 16;
        std::int16_t prediction[3] = {};
        unsigned until_restart = restart_interval;
        for (unsigned row = 0; row < rows; ++row) {
            for (unsigned column = 0; column < columns; ++column) {
                const unsigned x = column * 16, y = row * 16;
                const char* failure = nullptr;
                if ((failure = block(bits, 0, prediction[0], x, y)) ||
                    (failure = block(bits, 0, prediction[0], x + 8, y)) ||
                    (failure = block(bits, 0, prediction[0], x, y + 8)) ||
                    (failure = block(bits, 0, prediction[0], x + 8, y + 8)) ||
                    (failure = block(bits, 1, prediction[1], x / 2, y / 2)) ||
                    (failure = block(bits, 2, prediction[2], x / 2, y / 2)))
                    return failure;
                if (restart_interval && !--until_restart) {
                    bits.align();
                    prediction[0] = prediction[1] = prediction[2] = 0;
                    until_restart = restart_interval;
                }
            }
            // Interrupts preempt the console's decoder thread.
            starlet::os::checkpoint();
        }
        return nullptr;
    }

    Failure decode(const std::uint8_t* frame, std::size_t size) {
        quantization_valid = {};
        huffman_valid = {};
        restart_interval = 0;
        have_frame = false;
        // Markers as the SDK reads them: fill bytes are skipped, and the frame ends
        // with its scan, whose entropy-coded data runs to the end of the frame.
        for (std::size_t at = 0;;) {
            if (at >= size || frame[at] != 0xff) return {bad_syntax, "THP video frame lacks a marker"};
            while (at < size && frame[at] == 0xff) ++at;
            if (at >= size) return {bad_syntax, "THP video frame ends after a fill byte"};
            const std::uint8_t marker = frame[at++];
            if (marker == 0xd8) continue;
            const bool skipped = (marker >= 0xe0 && marker <= 0xef) || marker == 0xfe;
            if (!skipped && marker != 0xc4 && marker != 0xdb && marker != 0xc0 && marker != 0xdd && marker != 0xda)
                return {unsupported_marker, "unsupported THP video marker"};
            Segment segment(frame, size, at);
            if (!segment.valid()) return {bad_syntax, "THP marker segment exceeds the frame"};
            const char* failure = nullptr;
            if (marker == 0xdb) {
                failure = read_quantization(segment);
            } else if (marker == 0xc4) {
                failure = read_huffman(segment);
            } else if (marker == 0xc0) {
                const Failure result = read_frame(segment);
                if (result.code) return result;
            } else if (marker == 0xdd) {
                if (!segment.read16(restart_interval)) failure = "THP restart interval is truncated";
            } else if (marker == 0xda) {
                if (!have_frame) return {bad_syntax, "THP scan precedes its frame header"};
                const Failure result = read_scan(segment);
                if (result.code) return result;
                if ((failure = scan(BitReader(frame + at, size - at)))) return {bad_syntax, failure};
                return {0, nullptr};
            }
            if (failure) return {bad_syntax, failure};
        }
    }
};

Decoder decoder;
bool initialized = false;

}

std::int32_t decode_thp_video(const std::uint8_t* frame, std::size_t size, std::uint8_t* y, std::uint8_t* u,
                              std::uint8_t* v, const char** reason) {
    decoder.plane = {y, u, v};
    const Failure result = decoder.decode(frame, size);
    if (reason) *reason = result.reason;
    return result.code;
}

}

using namespace p2::platform;

extern "C" {

BOOL THPInit() {
    initialized = true;
    return TRUE;
}

s32 THPVideoDecode(void* file, void* tileY, void* tileU, void* tileV, void* work) {
    if (!file) return no_input;
    if (!tileY || !tileU || !tileV) return no_output;
    if (!work) return no_work_area;
    if (!initialized) return not_initialized;
    // Like the SDK, the decoder gets no frame length: the frame ends with its scan.
    const auto* frame = static_cast<const std::uint8_t*>(file);
    const char* reason = nullptr;
    const s32 result = decode_thp_video(frame, std::numeric_limits<std::uintptr_t>::max() - std::uintptr_t(frame),
                                        static_cast<std::uint8_t*>(tileY), static_cast<std::uint8_t*>(tileU),
                                        static_cast<std::uint8_t*>(tileV), &reason);
    if (result) {
        std::printf("p2: THP video frame not decoded (error %d: %s)\n", int(result), reason);
        return result;
    }
    // The SDK's locked-cache DMA wrote the planes to memory, behind the data cache.
    const std::size_t luma = std::size_t(decoder.width) * decoder.height;
    starlet::os::report_cpu_write(tileY, luma);
    starlet::os::report_cpu_write(tileU, luma / 4);
    starlet::os::report_cpu_write(tileV, luma / 4);
    return 0;
}

// THP ADPCM: a 0x50-byte header (offset of the right channel's data, samples per
// channel, left and right predictor coefficients, left and right history), then
// the left channel's 8-byte frames and, at the offset, the right channel's.
// Output is interleaved right, left (flag 0) or the right channel followed by the
// left (flag 1); mono data (offset 0) fills both.
u32 THPAudioDecode(s16* audioBuffer, u8* audioFrame, s32 flag) {
    if (!audioBuffer || !audioFrame) return 0;
    const u32 right_offset = read_be<u32>(audioFrame);
    const u32 samples = read_be<u32>(audioFrame + 4);
    s16* right_out = audioBuffer;
    s16* left_out = flag == 1 ? audioBuffer + samples : audioBuffer + 1;
    const std::ptrdiff_t step = flag == 1 ? 1 : 2;

    const auto decode_channel = [&](const u8* data, const u8* coefficients, const u8* history, s16* out, s16* copy) {
        s16 yn1 = read_be<s16>(history), yn2 = read_be<s16>(history + 2);
        u32 nibble = 2;
        u8 predictor = (*data & 0x70) >> 4, scale = *data & 0xf;
        ++data;
        for (u32 i = 0; i < samples; ++i) {
            if (!(nibble & 0xf)) {
                predictor = (*data & 0x70) >> 4;
                scale = *data & 0xf;
                ++data;
                nibble += 2;
            }
            int sample;
            if (nibble & 1) {
                sample = *data & 0xf;
                ++data;
            } else {
                sample = *data >> 4;
            }
            sample = (sample ^ 8) - 8;
            ++nibble;
            s64 yn = read_be<s16>(coefficients + predictor * 4 + 2) * yn2;
            yn += read_be<s16>(coefficients + predictor * 4) * yn1;
            yn += s64(sample) * (1 << scale) * 2048;
            yn = yn * 32 + 0x8000;
            yn = std::clamp<s64>(yn, std::numeric_limits<s32>::min(), std::numeric_limits<s32>::max());
            const s16 value = s16(yn >> 16);
            *out = value;
            out += step;
            if (copy) {
                *copy = value;
                copy += step;
            }
            yn2 = yn1;
            yn1 = value;
        }
    };

    const u8* left = audioFrame + 0x50;
    if (right_offset == 0) {
        decode_channel(left, audioFrame + 0x08, audioFrame + 0x48, left_out, right_out);
    } else {
        decode_channel(left, audioFrame + 0x08, audioFrame + 0x48, left_out, nullptr);
        decode_channel(left + right_offset, audioFrame + 0x28, audioFrame + 0x4c, right_out, nullptr);
    }
    return samples;
}

}
