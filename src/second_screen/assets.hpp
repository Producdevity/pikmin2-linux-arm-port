#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// The disc's formats are big-endian.
namespace p2::second_screen {
using Bytes = std::vector<std::uint8_t>;

std::uint16_t be16(const std::uint8_t* p);
std::uint32_t be32(const std::uint8_t* p);
float befloat(const std::uint8_t* p);

// Decompresses Yaz0. Empty when the file cannot be read.
Bytes read_file(const std::string& path);
// By lower-case name, directories flattened.
std::map<std::string, Bytes> read_archive(const Bytes& data);

struct Image {
    unsigned width = 0, height = 0;
    // Bits per GX wrap mode: 0 clamp, 1 repeat, 2 mirror.
    std::uint8_t wrap_s = 0, wrap_t = 0;
    std::vector<std::uint8_t> rgba;
};
// I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8 or CMPR.
bool decode_texture(const std::uint8_t* data, std::size_t size, unsigned format, unsigned width, unsigned height, Image& out);
bool decode_bti(const Bytes& data, Image& out);

// Text has its control codes removed.
class Messages {
public:
    bool load(const Bytes& data);
    // A layout tag such as "6202_00" packed big-endian: message 6202, variant 0.
    const std::string* find(std::uint64_t tag) const;

private:
    std::map<std::uint32_t, std::string> text_;
};

// One glyph sheet format, decoded into one RGBA atlas.
struct Font {
    struct Glyph {
        float u0, v0, u1, v1;
        int left, advance;
        bool present;
    };
    int ascent = 0, descent = 0, width = 0, leading = 0, cell_width = 0, cell_height = 0;
    Image atlas;
    Glyph glyphs[256]{};
    bool load(const Bytes& data);
};
}
