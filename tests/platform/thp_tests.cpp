// THP decoding (src/platform/thp.cpp) on synthetic movie data: video frames
// built by a small baseline JPEG encoder here, checked against an exact
// double-precision IDCT and an independent GX I8 tile layout; THP ADPCM packets
// checked against the SDK's arithmetic written as rounded division.
#include "platform/thp.hpp"

#include "Dolphin/os.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

extern "C" {
BOOL THPInit();
s32 THPVideoDecode(void* file, void* tileY, void* tileU, void* tileV, void* work);
u32 THPAudioDecode(s16* audioBuffer, u8* audioFrame, s32 flag);
}

namespace {

int failures = 0;

void expect(bool condition, const char* what) {
    if (!condition) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    }
}

void expect_result(int got, int want, const char* what) {
    if (got != want) {
        std::printf("FAIL: %s: result %d, expected %d\n", what, got, want);
        ++failures;
    }
}

std::uint32_t random_state = 0x2545f491;
std::uint32_t next_random() {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}
int random_in(int low, int high) { return low + int(next_random() % std::uint32_t(high - low + 1)); }

// Zig-zag position k -> row * 8 + column (T.81 figure A.6).
const int zigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                        41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                        30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

struct Table {
    std::vector<std::uint8_t> counts;  // codes of length 1..16
    std::vector<std::uint8_t> values;
    std::vector<std::uint16_t> code;   // by symbol
    std::vector<std::uint8_t> length;  // by symbol, 0 = none

    void assign() {
        code.assign(256, 0);
        length.assign(256, 0);
        unsigned next = 0, index = 0;
        for (unsigned bits = 1; bits <= 16; ++bits) {
            for (unsigned i = 0; i < counts[bits - 1]; ++i, ++next, ++index) {
                code[values[index]] = std::uint16_t(next);
                length[values[index]] = std::uint8_t(bits);
            }
            next <<= 1;
        }
    }
};

// DC tables over categories 0..11; AC tables over EOB, ZRL and run/size symbols with
// sizes 1..10. Codes reach 16 bits, beyond the decoder's 9-bit lookup, and leave the
// all-ones codes unassigned.
Table dc_table(bool chroma) {
    Table t;
    t.counts = chroma ? std::vector<std::uint8_t>{1, 0, 2, 2, 2, 2, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0}
                      : std::vector<std::uint8_t>{0, 1, 3, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 12; ++i) t.values.push_back(std::uint8_t(chroma ? 11 - i : i));
    t.assign();
    return t;
}

Table ac_table(bool chroma) {
    Table t;
    t.counts = {0, 1, 2, 2, 3, 4, 4, 6, 8, 10, 12, 14, 16, 20, 24, 36};
    std::vector<std::uint8_t> symbols{0x00, 0xf0};
    for (int size = 1; size <= 10; ++size)
        for (int run = 0; run < 16; ++run) symbols.push_back(std::uint8_t(run << 4 | size));
    if (chroma) {
        // A different assignment of the same lengths, so table selection matters.
        for (std::size_t i = 2; i + 1 < symbols.size(); i += 2) std::swap(symbols[i], symbols[i + 1]);
        std::swap(symbols[0], symbols[3]);
    }
    t.values = symbols;
    t.assign();
    return t;
}

class BitWriter {
public:
    void put(std::uint32_t bits, unsigned count) {
        for (unsigned i = count; i-- > 0;) {
            current_ = std::uint8_t(current_ << 1 | ((bits >> i) & 1));
            if (++used_ == 8) flush_byte();
        }
    }
    // THP data has no byte stuffing; a byte is completed with one bits.
    void align() {
        while (used_) put(1, 1);
    }
    std::vector<std::uint8_t> bytes;

private:
    void flush_byte() {
        bytes.push_back(current_);
        current_ = 0;
        used_ = 0;
    }
    std::uint8_t current_ = 0;
    unsigned used_ = 0;
};

unsigned category(int value) {
    unsigned magnitude = unsigned(value < 0 ? -value : value), bits = 0;
    while (magnitude) {
        ++bits;
        magnitude >>= 1;
    }
    return bits;
}

void put_value(BitWriter& out, int value, unsigned size) {
    if (size) out.put(std::uint32_t(value >= 0 ? value : value + (1 << size) - 1), size);
}

void put_symbol(BitWriter& out, const Table& table, unsigned symbol) {
    if (!table.length[symbol]) {
        std::printf("encoder: symbol 0x%02x has no code\n", symbol);
        ++failures;
        return;
    }
    out.put(table.code[symbol], table.length[symbol]);
}

// A block of quantized coefficients in natural order.
using Block = std::vector<int>;

void encode_block(BitWriter& out, const Block& block, int& prediction, const Table& dc, const Table& ac) {
    const int difference = block[0] - prediction;
    prediction = block[0];
    const unsigned dc_size = category(difference);
    put_symbol(out, dc, dc_size);
    put_value(out, difference, dc_size);
    int last = 0;
    for (int k = 1; k < 64; ++k)
        if (block[zigzag[k]]) last = k;
    int run = 0;
    for (int k = 1; k <= last; ++k) {
        const int value = block[zigzag[k]];
        if (!value) {
            ++run;
            continue;
        }
        while (run >= 16) {
            put_symbol(out, ac, 0xf0);
            run -= 16;
        }
        const unsigned size = category(value);
        put_symbol(out, ac, unsigned(run << 4) | size);
        put_value(out, value, size);
        run = 0;
    }
    if (last < 63) put_symbol(out, ac, 0x00);
}

Block random_block(int kind, bool chroma) {
    Block b(64, 0);
    b[0] = random_in(-60, 60);
    switch (kind) {
    case 0:  // DC only
        break;
    case 1:  // long zero runs (ZRL), ending at the last coefficient
        b[zigzag[random_in(1, 3)]] = random_in(-20, 20) | 1;
        b[zigzag[random_in(21, 40)]] = random_in(-9, 9) | 1;
        b[zigzag[63]] = -3;
        break;
    case 2:  // every coefficient
        for (int k = 1; k < 64; ++k) b[zigzag[k]] = random_in(1, 6) * (random_in(0, 1) ? 1 : -1);
        break;
    case 3:  // sparse, ends with EOB
        for (int k = 1; k < 30; ++k)
            if (random_in(0, 3) == 0) b[zigzag[k]] = random_in(-30, 30);
        break;
    case 4:  // large values: long codes, saturated samples
        b[0] = random_in(-1000, 1000);
        b[zigzag[1]] = random_in(400, 1023);
        b[zigzag[random_in(2, 10)]] = -random_in(400, 1023);
        break;
    }
    if (chroma) b[0] /= 2;
    return b;
}

std::vector<int> quantization(int id) {
    std::vector<int> q(64);
    for (int i = 0; i < 64; ++i) q[i] = id == 0 ? 1 + (i * 7) % 9 : 2 + (i * 5) % 7;  // natural order
    return q;
}

// The exact inverse DCT of a dequantized block, level-shifted (T.81 A.3.3).
void reference_samples(const Block& block, const std::vector<int>& q, double* out) {
    const double pi = 3.14159265358979323846;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            double sum = 0;
            for (int v = 0; v < 8; ++v)
                for (int u = 0; u < 8; ++u) {
                    const double cu = u ? 1 : std::sqrt(0.5), cv = v ? 1 : std::sqrt(0.5);
                    sum += cu * cv * block[v * 8 + u] * q[v * 8 + u] * std::cos((2 * x + 1) * u * pi / 16) *
                           std::cos((2 * y + 1) * v * pi / 16);
                }
            out[y * 8 + x] = sum / 4 + 128;
        }
}

std::size_t tile_index(unsigned x, unsigned y, unsigned width) {
    return ((y / 4) * (width / 8) + x / 8) * 32 + (y % 4) * 8 + x % 8;
}

void segment(std::vector<std::uint8_t>& frame, std::uint8_t marker, const std::vector<std::uint8_t>& payload) {
    frame.push_back(0xff);
    frame.push_back(marker);
    frame.push_back(std::uint8_t((payload.size() + 2) >> 8));
    frame.push_back(std::uint8_t(payload.size() + 2));
    frame.insert(frame.end(), payload.begin(), payload.end());
}

std::vector<std::uint8_t> huffman_payload(const Table& t, std::uint8_t kind) {
    std::vector<std::uint8_t> p{kind};
    p.insert(p.end(), t.counts.begin(), t.counts.end());
    p.insert(p.end(), t.values.begin(), t.values.end());
    return p;
}

struct Movie {
    unsigned width, height, restart = 0;
    std::vector<std::uint8_t> frame;
    std::vector<double> expected[3];  // linear, whole MCU rows
};

Movie make_frame(unsigned width, unsigned height, unsigned restart) {
    Movie m{width, height, restart, {}, {}};
    const Table dc[2] = {dc_table(false), dc_table(true)};
    const Table ac[2] = {ac_table(false), ac_table(true)};
    const std::vector<int> q[2] = {quantization(0), quantization(1)};
    auto& f = m.frame;
    f = {0xff, 0xd8, 0xff};  // SOI and a fill byte before the next marker
    segment(f, 0xe0, {'J', 'F', 'I', 'F', 0});
    std::vector<std::uint8_t> dqt;
    for (int id = 0; id < 2; ++id) {
        dqt.push_back(std::uint8_t(id));
        for (int k = 0; k < 64; ++k) dqt.push_back(std::uint8_t(q[id][zigzag[k]]));
    }
    segment(f, 0xdb, dqt);
    std::vector<std::uint8_t> dht = huffman_payload(dc[0], 0x00);
    for (auto b : huffman_payload(ac[0], 0x10)) dht.push_back(b);
    segment(f, 0xc4, dht);
    segment(f, 0xc4, huffman_payload(dc[1], 0x01));
    segment(f, 0xc4, huffman_payload(ac[1], 0x11));
    segment(f, 0xfe, {'t', 'e', 's', 't'});
    segment(f, 0xc0, {8, std::uint8_t(height >> 8), std::uint8_t(height), std::uint8_t(width >> 8), std::uint8_t(width), 3,
                      1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1});
    if (restart) segment(f, 0xdd, {std::uint8_t(restart >> 8), std::uint8_t(restart)});
    segment(f, 0xda, {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0});

    const unsigned rows = (height + 15) / 16, columns = width / 16;
    m.expected[0].assign(std::size_t(width) * rows * 16, 0);
    m.expected[1].assign(std::size_t(width / 2) * rows * 8, 0);
    m.expected[2].assign(m.expected[1].size(), 0);
    BitWriter bits;
    int prediction[3] = {};
    unsigned until_restart = restart;
    unsigned block_number = 0;
    for (unsigned row = 0; row < rows; ++row)
        for (unsigned column = 0; column < columns; ++column) {
            for (int b = 0; b < 6; ++b) {
                const int component = b < 4 ? 0 : b - 3;
                const bool chroma = component != 0;
                const Block block = random_block(int(block_number++ % 5), chroma);
                encode_block(bits, block, prediction[component], dc[chroma], ac[chroma]);
                double samples[64];
                reference_samples(block, q[chroma], samples);
                const unsigned plane_width = chroma ? width / 2 : width;
                const unsigned x0 = chroma ? column * 8 : column * 16 + (b & 1) * 8;
                const unsigned y0 = chroma ? row * 8 : row * 16 + (b >> 1) * 8;
                for (unsigned y = 0; y < 8; ++y)
                    for (unsigned x = 0; x < 8; ++x)
                        m.expected[component][std::size_t(y0 + y) * plane_width + x0 + x] = samples[y * 8 + x];
            }
            if (restart && !--until_restart) {
                bits.align();
                prediction[0] = prediction[1] = prediction[2] = 0;
                until_restart = restart;
            }
        }
    bits.align();
    f.insert(f.end(), bits.bytes.begin(), bits.bytes.end());
    return m;
}

// The decoder stores trunc(x) of the level-shifted sample, saturated; near an integer
// the float IDCT may land on either side.
bool sample_matches(int got, double reference) {
    const auto saturate = [](double v) { return v < 0 ? 0 : v > 255 ? 255 : int(std::floor(v)); };
    return got == saturate(reference) || got == saturate(reference - 0.02) || got == saturate(reference + 0.02);
}

struct Planes {
    std::vector<std::uint8_t> plane[3];
    std::size_t size[3];
    Planes(unsigned width, unsigned height) {
        size[0] = std::size_t(width) * height;
        size[1] = size[2] = size[0] / 4;
        for (int i = 0; i < 3; ++i) plane[i].assign(size[i] + 64, 0xcd);  // 64 guard bytes
    }
};

void check_planes(const Movie& m, const Planes& p, const char* what) {
    int mismatches = 0;
    for (int c = 0; c < 3; ++c) {
        const unsigned w = c ? m.width / 2 : m.width, h = c ? m.height / 2 : m.height;
        for (unsigned y = 0; y < h; ++y)
            for (unsigned x = 0; x < w; ++x) {
                const int got = p.plane[c][tile_index(x, y, w)];
                const double reference = m.expected[c][std::size_t(y) * w + x];
                if (!sample_matches(got, reference) && mismatches++ < 5)
                    std::printf("  %s: plane %d (%u, %u) = %d, reference %.3f\n", what, c, x, y, got, reference);
            }
        for (std::size_t i = p.size[c]; i < p.plane[c].size(); ++i)
            if (p.plane[c][i] != 0xcd) {
                std::printf("  %s: plane %d written past its end\n", what, c);
                ++mismatches;
                break;
            }
    }
    expect(mismatches == 0, what);
}

int decode(const std::vector<std::uint8_t>& frame, Planes& p) {
    return p2::platform::decode_thp_video(frame.data(), frame.size(), p.plane[0].data(), p.plane[1].data(),
                                          p.plane[2].data());
}

void test_video() {
    {
        const Movie m = make_frame(32, 16, 0);
        Planes p(32, 16);
        expect_result(decode(m.frame, p), 0, "32x16 frame decodes");
        check_planes(m, p, "32x16 frame samples and tile layout");
    }
    {
        // Partial last MCU row, restart every two MCUs.
        const Movie m = make_frame(48, 40, 2);
        Planes p(48, 40);
        expect_result(decode(m.frame, p), 0, "48x40 frame with restarts decodes");
        check_planes(m, p, "48x40 frame with restarts: samples, tile layout, plane bounds");
    }
    {
        const Movie m = make_frame(64, 32, 3);
        Planes p(64, 32);
        void* work = p.plane[0].data();
        // Without a length the decoder may read up to 8 bytes past the frame, as
        // into the audio data that follows it in the player's read buffers.
        std::vector<std::uint8_t> frame = m.frame;
        frame.resize(frame.size() + 8, 0);
        expect_result(THPVideoDecode(frame.data(), p.plane[0].data(), p.plane[1].data(), p.plane[2].data(), work), 0,
                      "THPVideoDecode decodes a frame");
        check_planes(m, p, "THPVideoDecode samples");
        expect_result(THPVideoDecode(nullptr, work, work, work, work), 25, "THPVideoDecode without input");
        expect_result(THPVideoDecode(work, nullptr, work, work, work), 27, "THPVideoDecode without output");
        expect_result(THPVideoDecode(work, work, work, work, nullptr), 26, "THPVideoDecode without work area");
    }

    const Movie m = make_frame(32, 16, 0);
    const auto find_marker = [&](std::uint8_t marker) {
        for (std::size_t i = 0; i + 1 < m.frame.size(); ++i)
            if (m.frame[i] == 0xff && m.frame[i + 1] == marker) return i;
        return std::size_t(0);
    };
    const std::size_t sof = find_marker(0xc0), sos = find_marker(0xda);
    Planes p(32, 16);
    {
        auto f = m.frame;
        f[sof + 1] = 0xc2;  // progressive
        expect_result(decode(f, p), 11, "progressive frame is an unsupported marker");
    }
    {
        auto f = m.frame;
        f[sof + 4] = 12;
        expect_result(decode(f, p), 10, "12-bit samples are rejected");
    }
    {
        auto f = m.frame;
        f[sof + 11] = 0x11;  // luma sampled 1x1
        expect_result(decode(f, p), 19, "4:4:4 sampling is rejected");
    }
    {
        auto f = m.frame;
        f[sos + 10] = 0x22;  // V selects DC 2 and AC 2, never defined
        expect_result(decode(f, p), 15, "a missing Huffman table is rejected");
    }
    {
        auto f = m.frame;
        f.resize(sos + 14 + (f.size() - sos - 14) / 2);
        expect_result(decode(f, p), 3, "truncated entropy data is rejected");
    }
    {
        auto f = std::vector<std::uint8_t>(m.frame.begin(), m.frame.begin() + std::ptrdiff_t(sos + 14));
        for (int i = 0; i < 8; ++i) f.push_back(0xff);  // 16 one bits match no DC code
        expect_result(decode(f, p), 3, "an invalid Huffman code is rejected");
    }
    {
        auto f = m.frame;
        f[0] = 0x00;
        expect_result(decode(f, p), 3, "a frame must start with a marker");
    }
}

// THP audio packet: header, then 8-byte ADPCM frames per channel.
struct AudioPacket {
    std::vector<std::uint8_t> bytes;
    void be16(std::size_t at, int v) {
        bytes[at] = std::uint8_t(unsigned(v) >> 8);
        bytes[at + 1] = std::uint8_t(v);
    }
    void be32(std::size_t at, std::uint32_t v) {
        for (int i = 0; i < 4; ++i) bytes[at + std::size_t(i)] = std::uint8_t(v >> (24 - 8 * i));
    }
};

struct Channel {
    int coefficients[8][2];
    int yn1, yn2;
    std::vector<int> predictor, scale, nibbles;  // per frame, per frame, per sample
};

int floor_div(long long a, long long b) {
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return int(q);
}

std::vector<int> reference_audio(const Channel& c) {
    std::vector<int> out;
    long long yn1 = c.yn1, yn2 = c.yn2;
    for (std::size_t i = 0; i < c.nibbles.size(); ++i) {
        const int frame = int(i / 14);
        const int p = c.predictor[std::size_t(frame)];
        const int sample = c.nibbles[i] >= 8 ? c.nibbles[i] - 16 : c.nibbles[i];
        const long long x =
            c.coefficients[p][0] * yn1 + c.coefficients[p][1] * yn2 + sample * (1ll << c.scale[std::size_t(frame)]) * 2048;
        int value = floor_div(x + 1024, 2048);
        value = value < -32768 ? -32768 : value > 32767 ? 32767 : value;
        out.push_back(value);
        yn2 = yn1;
        yn1 = value;
    }
    return out;
}

std::vector<std::uint8_t> encode_channel(const Channel& c) {
    std::vector<std::uint8_t> data;
    for (std::size_t i = 0; i < c.nibbles.size(); ++i) {
        if (i % 14 == 0) {
            data.push_back(std::uint8_t(c.predictor[i / 14] << 4 | c.scale[i / 14]));
        }
        if (i % 2 == 0)
            data.push_back(std::uint8_t(c.nibbles[i] << 4));
        else
            data.back() |= std::uint8_t(c.nibbles[i]);
    }
    while (data.size() % 8) data.push_back(0);
    return data;
}

Channel random_channel(unsigned samples) {
    Channel c{};
    for (auto& pair : c.coefficients) {
        pair[0] = random_in(-4096, 4095);
        pair[1] = random_in(-2048, 2047);
    }
    c.coefficients[0][0] = c.coefficients[0][1] = 0;
    c.coefficients[1][0] = 2048;  // 1.0: accumulate
    c.coefficients[1][1] = 0;
    c.coefficients[2][0] = 1024;  // 0.5: rounding
    c.coefficients[2][1] = 0;
    c.yn1 = random_in(-3000, 3000);
    c.yn2 = random_in(-3000, 3000);
    for (unsigned f = 0; f < (samples + 13) / 14; ++f) {
        c.predictor.push_back(random_in(0, 7));
        c.scale.push_back(random_in(0, 12));
    }
    c.predictor[0] = 1;
    c.scale[0] = 12;  // saturates after a few samples
    for (unsigned i = 0; i < samples; ++i) c.nibbles.push_back(i < 14 ? 7 : random_in(0, 15));
    return c;
}

AudioPacket audio_packet(const Channel& left, const Channel* right) {
    const auto l = encode_channel(left);
    const auto r = right ? encode_channel(*right) : std::vector<std::uint8_t>{};
    AudioPacket p;
    p.bytes.assign(0x50, 0);
    p.be32(0, right ? std::uint32_t(l.size()) : 0);
    p.be32(4, std::uint32_t(left.nibbles.size()));
    for (int i = 0; i < 8; ++i)
        for (int j = 0; j < 2; ++j) {
            p.be16(0x08 + std::size_t(i * 4 + j * 2), left.coefficients[i][j]);
            if (right) p.be16(0x28 + std::size_t(i * 4 + j * 2), right->coefficients[i][j]);
        }
    p.be16(0x48, left.yn1);
    p.be16(0x4a, left.yn2);
    if (right) {
        p.be16(0x4c, right->yn1);
        p.be16(0x4e, right->yn2);
    }
    p.bytes.insert(p.bytes.end(), l.begin(), l.end());
    p.bytes.insert(p.bytes.end(), r.begin(), r.end());
    return p;
}

void test_audio() {
    const unsigned samples = 100;  // not a multiple of 14
    const Channel left = random_channel(samples), right = random_channel(samples);
    const auto want_left = reference_audio(left), want_right = reference_audio(right);
    expect(want_left[13] == 32767 || want_left[13] == -32768, "test data saturates");

    {
        AudioPacket p = audio_packet(left, &right);
        std::vector<s16> out(samples * 2 + 2, 0x5555);
        expect_result(int(THPAudioDecode(out.data(), p.bytes.data(), 0)), int(samples), "stereo packet sample count");
        bool ok = true;
        for (unsigned i = 0; i < samples; ++i)
            ok = ok && out[i * 2] == want_right[i] && out[i * 2 + 1] == want_left[i];
        expect(ok, "stereo, flag 0: interleaved right, left, SDK rounding and saturation");
        expect(out[samples * 2] == 0x5555, "stereo, flag 0: nothing written past the samples");
    }
    {
        AudioPacket p = audio_packet(left, &right);
        std::vector<s16> out(samples * 2, 0);
        THPAudioDecode(out.data(), p.bytes.data(), 1);
        bool ok = true;
        for (unsigned i = 0; i < samples; ++i) ok = ok && out[i] == want_right[i] && out[samples + i] == want_left[i];
        expect(ok, "stereo, flag 1: right channel, then left");
    }
    {
        AudioPacket p = audio_packet(left, nullptr);
        std::vector<s16> out(samples * 2, 0);
        THPAudioDecode(out.data(), p.bytes.data(), 0);
        bool ok = true;
        for (unsigned i = 0; i < samples; ++i) ok = ok && out[i * 2] == want_left[i] && out[i * 2 + 1] == want_left[i];
        expect(ok, "mono: both channels");
    }
    {
        // Closed forms: half of +-1 rounds up to 1 and 0; sample << scale without history.
        Channel c{};
        c.coefficients[2][0] = 1024;
        c.yn1 = 1;
        c.predictor = {2, 0};
        c.scale = {0, 5};
        c.nibbles = {0, 0, 15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8, 7};
        const std::vector<int> want{1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -256, 224};
        AudioPacket p = audio_packet(c, nullptr);
        std::vector<s16> out(c.nibbles.size() * 2, 0);
        THPAudioDecode(out.data(), p.bytes.data(), 0);
        bool ok = true;
        for (std::size_t i = 0; i < want.size(); ++i) ok = ok && out[i * 2] == want[i];
        expect(ok, "rounding of halves, signed nibbles and scale");
    }
    expect_result(int(THPAudioDecode(nullptr, nullptr, 0)), 0, "THPAudioDecode without buffers");
}

}

int main() {
    {
        std::vector<std::uint8_t> frame{0xff, 0xd8};
        std::uint8_t plane[64];
        expect_result(THPVideoDecode(frame.data(), plane, plane, plane, plane), 29, "THPVideoDecode before THPInit");
    }
    expect(THPInit() == TRUE, "THPInit");
    test_video();
    test_audio();
    if (failures) {
        std::printf("%d failures\n", failures);
        return 1;
    }
    std::printf("thp tests passed\n");
    return 0;
}
