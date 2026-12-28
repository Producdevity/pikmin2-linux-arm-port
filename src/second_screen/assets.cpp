#include "second_screen/assets.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

namespace p2::second_screen {
std::uint16_t be16(const std::uint8_t* p) { return std::uint16_t(p[0] << 8 | p[1]); }
std::uint32_t be32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) << 24 | std::uint32_t(p[1]) << 16 | std::uint32_t(p[2]) << 8 | p[3];
}
float befloat(const std::uint8_t* p) {
    const std::uint32_t bits = be32(p);
    float value;
    std::memcpy(&value, &bits, sizeof value);
    return value;
}

namespace {
Bytes yaz0(const Bytes& in) {
    if (in.size() < 16 || std::memcmp(in.data(), "Yaz0", 4) != 0) return in;
    const std::size_t size = be32(&in[4]);
    Bytes out;
    out.reserve(size);
    std::size_t at = 16;
    while (out.size() < size && at < in.size()) {
        const std::uint8_t code = in[at++];
        for (int bit = 0; bit < 8 && out.size() < size && at < in.size(); ++bit) {
            if (code & (0x80 >> bit)) {
                out.push_back(in[at++]);
                continue;
            }
            if (at + 1 >= in.size()) return {};
            const std::uint8_t b1 = in[at], b2 = in[at + 1];
            at += 2;
            const std::size_t distance = std::size_t((b1 & 0xf) << 8 | b2) + 1;
            std::size_t count = b1 >> 4;
            if (count == 0) {
                if (at >= in.size()) return {};
                count = std::size_t(in[at++]) + 0x12;
            } else {
                count += 2;
            }
            if (distance > out.size()) return {};
            for (std::size_t i = 0; i < count; ++i) out.push_back(out[out.size() - distance]);
        }
    }
    if (out.size() != size) return {};
    return out;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}

struct Rgba {
    std::uint8_t r, g, b, a;
};
Rgba rgb565(std::uint16_t v) {
    const unsigned r = v >> 11 & 31, g = v >> 5 & 63, b = v & 31;
    return {std::uint8_t(r << 3 | r >> 2), std::uint8_t(g << 2 | g >> 4), std::uint8_t(b << 3 | b >> 2), 255};
}
Rgba rgb5a3(std::uint16_t v) {
    if (v & 0x8000) {
        const unsigned r = v >> 10 & 31, g = v >> 5 & 31, b = v & 31;
        return {std::uint8_t(r << 3 | r >> 2), std::uint8_t(g << 3 | g >> 2), std::uint8_t(b << 3 | b >> 2), 255};
    }
    const unsigned a = v >> 12 & 7;
    return {std::uint8_t((v >> 8 & 15) * 17), std::uint8_t((v >> 4 & 15) * 17), std::uint8_t((v & 15) * 17),
            std::uint8_t(a << 5 | a << 2 | a >> 1)};
}
}

Bytes read_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return {};
    Bytes data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return yaz0(data);
}

std::map<std::string, Bytes> read_archive(const Bytes& d) {
    std::map<std::string, Bytes> files;
    if (d.size() < 0x40 || std::memcmp(d.data(), "RARC", 4) != 0) return files;
    const std::size_t header = 0x20;
    const std::uint32_t node_count = be32(&d[header]), node_offset = be32(&d[header + 4]);
    const std::uint32_t entry_offset = be32(&d[header + 12]), string_offset = be32(&d[header + 20]);
    const std::size_t data_offset = std::size_t(be32(&d[12])) + 0x20;
    const std::size_t strings = header + string_offset;
    auto name = [&](std::size_t at) {
        std::string text;
        for (std::size_t i = strings + at; i < d.size() && d[i]; ++i) text.push_back(char(d[i]));
        return text;
    };
    for (std::uint32_t n = 0; n < node_count; ++n) {
        const std::size_t node = header + node_offset + n * 16;
        if (node + 16 > d.size()) break;
        const std::uint16_t count = be16(&d[node + 10]);
        const std::uint32_t first = be32(&d[node + 12]);
        for (std::uint32_t j = first; j < first + count; ++j) {
            const std::size_t entry = header + entry_offset + j * 20;
            if (entry + 20 > d.size()) break;
            const unsigned flags = be16(&d[entry + 4]) >> 8;
            if (flags & 2) continue;
            const std::string file = name(be16(&d[entry + 6]));
            const std::size_t at = data_offset + be32(&d[entry + 8]), size = be32(&d[entry + 12]);
            if (at + size > d.size()) continue;
            files[lower(file)] = yaz0(Bytes(d.begin() + std::ptrdiff_t(at), d.begin() + std::ptrdiff_t(at + size)));
        }
    }
    return files;
}

bool decode_texture(const std::uint8_t* data, std::size_t size, unsigned format, unsigned width, unsigned height,
                    Image& out) {
    unsigned bw, bh, block_bytes;
    switch (format) {
    case 0:
        bw = 8;
        bh = 8;
        block_bytes = 32;
        break;
    case 1:
    case 2:
        bw = 8;
        bh = 4;
        block_bytes = 32;
        break;
    case 3:
    case 4:
    case 5:
        bw = 4;
        bh = 4;
        block_bytes = 32;
        break;
    case 6:
        bw = 4;
        bh = 4;
        block_bytes = 64;
        break;
    case 14:
        bw = 8;
        bh = 8;
        block_bytes = 32;
        break;
    default: return false;
    }
    if (width == 0 || height == 0) return false;
    const unsigned blocks_x = (width + bw - 1) / bw, blocks_y = (height + bh - 1) / bh;
    if (std::size_t(blocks_x) * blocks_y * block_bytes > size) return false;
    out.width = width;
    out.height = height;
    out.rgba.assign(std::size_t(width) * height * 4, 0);
    auto put = [&](unsigned x, unsigned y, Rgba c) {
        if (x >= width || y >= height) return;
        std::uint8_t* p = &out.rgba[(std::size_t(y) * width + x) * 4];
        p[0] = c.r;
        p[1] = c.g;
        p[2] = c.b;
        p[3] = c.a;
    };
    const std::uint8_t* block = data;
    for (unsigned by = 0; by < blocks_y; ++by) {
        for (unsigned bx = 0; bx < blocks_x; ++bx, block += block_bytes) {
            const unsigned x0 = bx * bw, y0 = by * bh;
            switch (format) {
            case 0:
                for (unsigned i = 0; i < 64; ++i) {
                    const std::uint8_t v = (block[i / 2] >> (i % 2 ? 0 : 4) & 15) * 17;
                    put(x0 + i % 8, y0 + i / 8, {v, v, v, v});
                }
                break;
            case 1:
                for (unsigned i = 0; i < 32; ++i) put(x0 + i % 8, y0 + i / 8, {block[i], block[i], block[i], block[i]});
                break;
            case 2:
                for (unsigned i = 0; i < 32; ++i) {
                    const std::uint8_t v = (block[i] & 15) * 17, a = (block[i] >> 4) * 17;
                    put(x0 + i % 8, y0 + i / 8, {v, v, v, a});
                }
                break;
            case 3:
                for (unsigned i = 0; i < 16; ++i) {
                    const std::uint8_t v = block[i * 2 + 1];
                    put(x0 + i % 4, y0 + i / 4, {v, v, v, block[i * 2]});
                }
                break;
            case 4:
                for (unsigned i = 0; i < 16; ++i) put(x0 + i % 4, y0 + i / 4, rgb565(be16(block + i * 2)));
                break;
            case 5:
                for (unsigned i = 0; i < 16; ++i) put(x0 + i % 4, y0 + i / 4, rgb5a3(be16(block + i * 2)));
                break;
            case 6:
                for (unsigned i = 0; i < 16; ++i)
                    put(x0 + i % 4, y0 + i / 4,
                        {block[i * 2 + 1], block[32 + i * 2], block[32 + i * 2 + 1], block[i * 2]});
                break;
            case 14:
                for (unsigned s = 0; s < 4; ++s) {
                    const std::uint8_t* sub = block + s * 8;
                    const std::uint16_t c0 = be16(sub), c1 = be16(sub + 2);
                    Rgba palette[4] = {rgb565(c0), rgb565(c1), {}, {}};
                    const Rgba& a = palette[0];
                    const Rgba& b = palette[1];
                    if (c0 > c1) {
                        palette[2] = {std::uint8_t((2 * a.r + b.r) / 3), std::uint8_t((2 * a.g + b.g) / 3),
                                      std::uint8_t((2 * a.b + b.b) / 3), 255};
                        palette[3] = {std::uint8_t((a.r + 2 * b.r) / 3), std::uint8_t((a.g + 2 * b.g) / 3),
                                      std::uint8_t((a.b + 2 * b.b) / 3), 255};
                    } else {
                        palette[2] = {std::uint8_t((a.r + b.r) / 2), std::uint8_t((a.g + b.g) / 2),
                                      std::uint8_t((a.b + b.b) / 2), 255};
                        palette[3] = {0, 0, 0, 0};
                    }
                    for (unsigned i = 0; i < 16; ++i)
                        put(x0 + (s % 2) * 4 + i % 4, y0 + (s / 2) * 4 + i / 4,
                            palette[sub[4 + i / 4] >> (6 - (i % 4) * 2) & 3]);
                }
                break;
            }
        }
    }
    return true;
}

bool decode_bti(const Bytes& d, Image& out) {
    if (d.size() < 0x20) return false;
    const std::uint32_t at = be32(&d[0x1c]);
    if (at >= d.size()) return false;
    if (!decode_texture(&d[at], d.size() - at, d[0], be16(&d[2]), be16(&d[4]), out)) return false;
    out.wrap_s = d[6];
    out.wrap_t = d[7];
    return true;
}

bool Messages::load(const Bytes& d) {
    text_.clear();
    std::size_t inf = 0, mid = 0, dat = 0;
    for (std::size_t at = 0x20; at + 8 <= d.size();) {
        const std::uint32_t size = be32(&d[at + 4]);
        if (size == 0) break;
        if (!std::memcmp(&d[at], "INF1", 4)) inf = at;
        if (!std::memcmp(&d[at], "MID1", 4)) mid = at;
        if (!std::memcmp(&d[at], "DAT1", 4)) dat = at + 8;
        at += size;
    }
    if (!inf || !mid || !dat) return false;
    const unsigned count = be16(&d[inf + 8]), entry = be16(&d[inf + 10]);
    const unsigned ids = be16(&d[mid + 8]);
    for (unsigned i = 0; i < count && i < ids; ++i) {
        const std::size_t entry_at = inf + 16 + std::size_t(i) * entry, id_at = mid + 16 + std::size_t(i) * 4;
        if (entry_at + 4 > d.size() || id_at + 4 > d.size()) break;
        std::size_t at = dat + be32(&d[entry_at]);
        std::string text;
        while (at < d.size() && d[at]) {
            if (d[at] == 0x1a && at + 1 < d.size()) {
                at += std::max<std::size_t>(d[at + 1], 2);
                continue;
            }
            text.push_back(char(d[at++]));
        }
        text_[be32(&d[id_at])] = std::move(text);
    }
    return true;
}

const std::string* Messages::find(std::uint64_t tag) const {
    char name[9] = {};
    int length = 0;
    for (int shift = 56; shift >= 0; shift -= 8)
        if (const char c = char(tag >> shift & 0xff)) name[length++] = c;
    const char* split = std::strchr(name, '_');
    if (!split) return nullptr;
    const unsigned message = unsigned(std::atoi(name)), variant = unsigned(std::atoi(split + 1));
    const auto found = text_.find(message << 8 | variant);
    return found == text_.end() ? nullptr : &found->second;
}

bool Font::load(const Bytes& d) {
    if (d.size() < 0x20 || std::memcmp(d.data(), "FONTbfn1", 8) != 0) return false;
    std::size_t gly = 0, map = 0, wid = 0;
    for (std::size_t at = 0x20; at + 8 <= d.size();) {
        const std::uint32_t size = be32(&d[at + 4]);
        if (size == 0) break;
        if (!std::memcmp(&d[at], "INF1", 4)) {
            ascent = be16(&d[at + 0x0a]);
            descent = be16(&d[at + 0x0c]);
            width = be16(&d[at + 0x0e]);
            leading = be16(&d[at + 0x10]);
        }
        if (!std::memcmp(&d[at], "GLY1", 4) && !gly) gly = at;
        if (!std::memcmp(&d[at], "MAP1", 4) && !map) map = at;
        if (!std::memcmp(&d[at], "WID1", 4) && !wid) wid = at;
        at += size;
    }
    if (!gly || !map) return false;
    const unsigned first = be16(&d[gly + 8]), last = be16(&d[gly + 0x0a]);
    cell_width = be16(&d[gly + 0x0c]);
    cell_height = be16(&d[gly + 0x0e]);
    const std::uint32_t sheet_bytes = be32(&d[gly + 0x10]);
    const unsigned format = be16(&d[gly + 0x14]), rows = be16(&d[gly + 0x16]), columns = be16(&d[gly + 0x18]);
    const unsigned sheet_w = be16(&d[gly + 0x1a]), sheet_h = be16(&d[gly + 0x1c]);
    const unsigned per_sheet = rows * columns;
    if (!per_sheet || !sheet_w || !sheet_h || last < first) return false;
    const unsigned sheets = (last - first + per_sheet) / per_sheet;
    const unsigned across = 4, down = (sheets + across - 1) / across;
    atlas.width = sheet_w * across;
    atlas.height = sheet_h * down;
    atlas.rgba.assign(std::size_t(atlas.width) * atlas.height * 4, 0);
    for (unsigned s = 0; s < sheets; ++s) {
        const std::size_t at = gly + 0x20 + std::size_t(s) * sheet_bytes;
        if (at + sheet_bytes > d.size()) return false;
        Image sheet;
        if (!decode_texture(&d[at], sheet_bytes, format, sheet_w, sheet_h, sheet)) return false;
        const unsigned ox = (s % across) * sheet_w, oy = (s / across) * sheet_h;
        for (unsigned y = 0; y < sheet_h; ++y)
            std::memcpy(&atlas.rgba[((std::size_t(oy) + y) * atlas.width + ox) * 4],
                        &sheet.rgba[std::size_t(y) * sheet_w * 4], sheet_w * 4);
    }
    const unsigned mapping = be16(&d[map + 8]), map_first = be16(&d[map + 0x0a]), map_last = be16(&d[map + 0x0c]);
    if (mapping != 0) return false;
    const unsigned wid_first = wid ? be16(&d[wid + 8]) : 0;
    for (unsigned code = map_first; code <= map_last && code < 256; ++code) {
        const unsigned index = code - map_first + first;
        if (index > last) break;
        const unsigned local = index - first, sheet = local / per_sheet, cell = local % per_sheet;
        const unsigned px = (sheet % across) * sheet_w + (cell % columns) * unsigned(cell_width);
        const unsigned py = (sheet / across) * sheet_h + (cell / columns) * unsigned(cell_height);
        Glyph& g = glyphs[code];
        g.u0 = float(px) / float(atlas.width);
        g.v0 = float(py) / float(atlas.height);
        g.u1 = float(px + unsigned(cell_width)) / float(atlas.width);
        g.v1 = float(py + unsigned(cell_height)) / float(atlas.height);
        g.left = 0;
        g.advance = cell_width;
        const std::size_t w = wid + 0x0c + std::size_t(index - wid_first) * 2;
        if (wid && index >= wid_first && w + 2 <= d.size()) {
            g.left = d[w];
            g.advance = d[w + 1];
        }
        g.present = true;
    }
    return true;
}
}
