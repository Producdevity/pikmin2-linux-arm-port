#include "second_screen/layout.hpp"
#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace p2::second_screen {
namespace {
const char* const vertex_source = R"(#version 300 es
layout(location = 0) in vec2 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
uniform vec2 u_screen;
out vec2 v_uv;
out vec4 v_color;
void main() {
    v_uv = a_uv;
    v_color = a_color;
    gl_Position = vec4(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0, 0.0, 1.0);
}
)";

const char* const fragment_head = R"(#version 300 es
precision highp float;
precision highp int;
)";
const char* const any_setup = R"(uniform int u_stages;
uniform ivec4 u_color_in[4];
uniform ivec4 u_alpha_in[4];
uniform ivec4 u_color_mode[4];
uniform ivec4 u_alpha_mode[4];
uniform ivec4 u_tex_map;
)";
// GX TEV: each stage writes d +- lerp(a, b, c), with bias and scale, into one of four registers.
const char* const fragment_body = R"(uniform sampler2D u_tex0;
uniform sampler2D u_tex1;
uniform vec4 u_reg[4];
uniform vec4 u_konst[4];
in vec2 v_uv;
in vec4 v_color;
out vec4 o_color;

vec3 color_in(int i, vec4 r[4], vec4 tex, vec4 k) {
    if (i < 8) {
        vec4 v = r[i / 2];
        return (i % 2 == 0) ? v.rgb : vec3(v.a);
    }
    if (i == 8) return tex.rgb;
    if (i == 9) return vec3(tex.a);
    if (i == 10) return v_color.rgb;
    if (i == 11) return vec3(v_color.a);
    if (i == 12) return vec3(1.0);
    if (i == 13) return vec3(0.5);
    if (i == 14) return k.rgb;
    return vec3(0.0);
}
float alpha_in(int i, vec4 r[4], vec4 tex, vec4 k) {
    if (i < 4) return r[i].a;
    if (i == 4) return tex.a;
    if (i == 5) return v_color.a;
    if (i == 6) return k.a;
    return 0.0;
}
float bias(int b) { return b == 1 ? 0.5 : (b == 2 ? -0.5 : 0.0); }
float scale(int s) { return s == 1 ? 2.0 : (s == 2 ? 4.0 : (s == 3 ? 0.5 : 1.0)); }

void main() {
    vec4 r[4];
    r[0] = u_reg[0]; r[1] = u_reg[1]; r[2] = u_reg[2]; r[3] = u_reg[3];
    for (int s = 0; s < 4; ++s) {
        if (s >= u_stages) break;
        vec4 tex = vec4(1.0);
        int map = u_tex_map[s];
        if (map == 0) tex = texture(u_tex0, v_uv);
        else if (map == 1) tex = texture(u_tex1, v_uv);
        vec4 k = u_konst[s];
        ivec4 ci = u_color_in[s];
        ivec4 cm = u_color_mode[s];
        vec3 ca = clamp(color_in(ci.x, r, tex, k), 0.0, 1.0);
        vec3 cb = clamp(color_in(ci.y, r, tex, k), 0.0, 1.0);
        vec3 cc = clamp(color_in(ci.z, r, tex, k), 0.0, 1.0);
        vec3 cd = color_in(ci.w, r, tex, k);
        vec3 cl = mix(ca, cb, cc);
        vec3 cv = ((cm.x == 1 ? cd - cl : cd + cl) + bias(cm.y)) * scale(cm.z);
        cv = (cm.w / 4 != 0) ? clamp(cv, 0.0, 1.0) : clamp(cv, -4.0, 4.0);
        ivec4 ai = u_alpha_in[s];
        ivec4 am = u_alpha_mode[s];
        float aa = clamp(alpha_in(ai.x, r, tex, k), 0.0, 1.0);
        float ab = clamp(alpha_in(ai.y, r, tex, k), 0.0, 1.0);
        float ac = clamp(alpha_in(ai.z, r, tex, k), 0.0, 1.0);
        float ad = alpha_in(ai.w, r, tex, k);
        float al = mix(aa, ab, ac);
        float av = ((am.x == 1 ? ad - al : ad + al) + bias(am.y)) * scale(am.z);
        av = (am.w / 4 != 0) ? clamp(av, 0.0, 1.0) : clamp(av, -4.0, 4.0);
        r[cm.w % 4].rgb = cv;
        r[am.w % 4].a = av;
    }
    o_color = clamp(r[0], 0.0, 1.0);
}
)";

GLuint compile(GLenum type, const char* source) {
    const GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint ok = 0;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {};
        glGetShaderInfoLog(shader, sizeof log, nullptr, log);
        std::printf("Second screen: shader not compiled: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

std::uint64_t be64(const std::uint8_t* p) { return std::uint64_t(be32(p)) << 32 | be32(p + 4); }
float s16(const std::uint8_t* p) { return float(std::int16_t(be16(p))); }

std::uint64_t name_tag(const char* name) {
    std::uint64_t value = 0;
    for (; *name; ++name) value = value << 8 | std::uint8_t(*name);
    return value;
}

std::string lower(std::string text) {
    for (char& c : text) c = char(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

void raster(const Material& m, const std::uint8_t vertex[4], std::uint8_t alpha, float out[4]) {
    for (int i = 0; i < 3; ++i) out[i] = (m.color_from_vertex ? vertex[i] : m.mat_color[i]) / 255.f;
    const float a =
        m.alpha_from_vertex ? vertex[3] * (m.alpha_calc == 1 ? alpha / 255.f : 1.f) : m.mat_color[3] * alpha / 255.f;
    out[3] = a / 255.f;
}
}

Affine Affine::operator*(const Affine& o) const {
    return {a * o.a + c * o.b, b * o.a + d * o.b,        a * o.c + c * o.d,
            b * o.c + d * o.d, a * o.tx + c * o.ty + tx, b * o.tx + d * o.ty + ty};
}
void Affine::apply(float x, float y, float& ox, float& oy) const {
    ox = a * x + c * y + tx;
    oy = b * x + d * y + ty;
}
Affine Affine::translate(float x, float y) { return {1, 0, 0, 1, x, y}; }
Affine Affine::scale(float x, float y) { return {x, 0, 0, y, 0, 0}; }
Affine Affine::rotate(float degrees) {
    // PSMTXRotRad(Z, -angle): y runs down, so a positive angle turns counter-clockwise.
    const float r = -degrees * 3.14159265f / 180.f, cs = std::cos(r), sn = std::sin(r);
    return {cs, sn, -sn, cs, 0, 0};
}

Material Material::black_white(const Texture* texture, const float black[4], const float white[4]) {
    Material m;
    m.stages = 2;
    Material::Stage& s = m.stage[0];
    s = {};
    s.color[0] = 2;
    s.color[1] = 4;
    s.color[2] = 8;
    s.color[3] = 15;
    s.alpha[0] = 1;
    s.alpha[1] = 2;
    s.alpha[2] = 4;
    s.alpha[3] = 7;
    s.color_clamp = s.alpha_clamp = 1;
    s.texture = 0;
    Material::Stage& t = m.stage[1];
    t = {};
    t.color[0] = 15;
    t.color[1] = 0;
    t.color[2] = 10;
    t.color[3] = 15;
    t.alpha[0] = 7;
    t.alpha[1] = 0;
    t.alpha[2] = 5;
    t.alpha[3] = 7;
    t.color_clamp = t.alpha_clamp = 1;
    t.texture = 0xff;
    for (int i = 0; i < 4; ++i) {
        m.reg[1][i] = black[i];
        m.reg[2][i] = white[i];
    }
    m.texture[0] = texture;
    return m;
}

Renderer::Setup::Setup(const Material& m) {
    stages = GLint(std::min(m.stages, 4u));
    for (int s = 0; s < 4; ++s) tex_map[s] = -1;
    for (int s = 0; s < stages; ++s) {
        const Material::Stage& st = m.stage[s];
        for (int i = 0; i < 4; ++i) {
            color_in[s * 4 + i] = st.color[i];
            alpha_in[s * 4 + i] = st.alpha[i];
        }
        color_mode[s * 4 + 0] = st.color_op;
        color_mode[s * 4 + 1] = st.color_bias;
        color_mode[s * 4 + 2] = st.color_scale;
        color_mode[s * 4 + 3] = (st.color_clamp ? 4 : 0) + (st.color_reg & 3);
        alpha_mode[s * 4 + 0] = st.alpha_op;
        alpha_mode[s * 4 + 1] = st.alpha_bias;
        alpha_mode[s * 4 + 2] = st.alpha_scale;
        alpha_mode[s * 4 + 3] = (st.alpha_clamp ? 4 : 0) + (st.alpha_reg & 3);
        tex_map[s] = st.texture < 2 ? st.texture : -1;
    }
}

std::string Renderer::Setup::constants() const {
    const auto vec = [](const GLint* v) {
        return "ivec4(" + std::to_string(v[0]) + "," + std::to_string(v[1]) + "," + std::to_string(v[2]) + "," +
               std::to_string(v[3]) + ")";
    };
    const auto array = [&](const char* name, const GLint* v) {
        return std::string("const ivec4 ") + name + "[4] = ivec4[4](" + vec(v) + "," + vec(v + 4) + "," + vec(v + 8) +
               "," + vec(v + 12) + ");\n";
    };
    return "const int u_stages = " + std::to_string(stages) + ";\n" + array("u_color_in", color_in) +
           array("u_alpha_in", alpha_in) + array("u_color_mode", color_mode) + array("u_alpha_mode", alpha_mode) +
           "const ivec4 u_tex_map = " + vec(tex_map) + ";\n";
}

Renderer::Program Renderer::link(const std::string& setup) {
    Program p;
    const std::string fragment = fragment_head + setup + fragment_body;
    const GLuint vs = compile(GL_VERTEX_SHADER, vertex_source), fs = compile(GL_FRAGMENT_SHADER, fragment.c_str());
    if (vs && fs) {
        p.id = glCreateProgram();
        glAttachShader(p.id, vs);
        glAttachShader(p.id, fs);
        glLinkProgram(p.id);
    }
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (!p.id) return p;
    GLint ok = 0;
    glGetProgramiv(p.id, GL_LINK_STATUS, &ok);
    if (!ok) {
        std::printf("Second screen: shader not linked\n");
        glDeleteProgram(p.id);
        p.id = 0;
        return p;
    }
    p.screen = glGetUniformLocation(p.id, "u_screen");
    p.stages = glGetUniformLocation(p.id, "u_stages");
    p.color_in = glGetUniformLocation(p.id, "u_color_in");
    p.alpha_in = glGetUniformLocation(p.id, "u_alpha_in");
    p.color_mode = glGetUniformLocation(p.id, "u_color_mode");
    p.alpha_mode = glGetUniformLocation(p.id, "u_alpha_mode");
    p.tex_map = glGetUniformLocation(p.id, "u_tex_map");
    p.reg = glGetUniformLocation(p.id, "u_reg");
    p.konst = glGetUniformLocation(p.id, "u_konst");
    glUseProgram(p.id);
    glUniform1i(glGetUniformLocation(p.id, "u_tex0"), 0);
    glUniform1i(glGetUniformLocation(p.id, "u_tex1"), 1);
    return p;
}

Renderer::Program Renderer::program(const Setup& setup) {
    for (const auto& known : programs_)
        if (!std::memcmp(&known.first, &setup, sizeof setup)) return known.second;
    Program p = link(setup.constants());
    bound_ = 0;
    if (!p.id) {
        std::printf("Second screen: using the general shader for a color setup of %d stages\n", int(setup.stages));
        p = general_;
    }
    programs_.emplace_back(setup, p);
    return p;
}

Renderer::Renderer() {
    general_ = link(any_setup);
    if (!general_.id) return;
    glGenVertexArrays(1, &array_);
    glGenBuffers(1, &buffer_);
    glBindVertexArray(array_);
    glBindBuffer(GL_ARRAY_BUFFER, buffer_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(Vertex) * 4, nullptr, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, x)));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, u)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), reinterpret_cast<void*>(offsetof(Vertex, color)));
    glBindVertexArray(0);
    const std::uint8_t white[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

Renderer::~Renderer() {
    if (buffer_) glDeleteBuffers(1, &buffer_);
    if (array_) glDeleteVertexArrays(1, &array_);
    for (const auto& known : programs_)
        if (known.second.id != general_.id) glDeleteProgram(known.second.id);
    if (general_.id) glDeleteProgram(general_.id);
    if (white_) glDeleteTextures(1, &white_);
}

void Renderer::begin(unsigned width, unsigned height) {
    width_ = width;
    height_ = height;
    glViewport(0, 0, GLsizei(width), GLsizei(height));
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    bound_ = 0;
    glBindVertexArray(array_);
    glBindBuffer(GL_ARRAY_BUFFER, buffer_);
}

void Renderer::scissor(bool enable, float x0, float y0, float x1, float y1) {
    if (!enable) {
        glDisable(GL_SCISSOR_TEST);
        return;
    }
    glEnable(GL_SCISSOR_TEST);
    const GLint left = GLint(std::floor(x0)), top = GLint(std::floor(y0));
    glScissor(left, GLint(height_) - GLint(std::ceil(y1)), GLint(std::ceil(x1)) - left, GLint(std::ceil(y1)) - top);
}

void Renderer::quad(const Material& m, const Vertex corners[4]) {
    if (!general_.id) return;
    const Setup setup(m);
    const Program p = program(setup);
    if (bound_ != p.id) {
        glUseProgram(p.id);
        glUniform2f(p.screen, float(width_), float(height_));
        bound_ = p.id;
    }
    if (p.id == general_.id) {
        glUniform1i(p.stages, setup.stages);
        glUniform4iv(p.color_in, 4, setup.color_in);
        glUniform4iv(p.alpha_in, 4, setup.alpha_in);
        glUniform4iv(p.color_mode, 4, setup.color_mode);
        glUniform4iv(p.alpha_mode, 4, setup.alpha_mode);
        glUniform4iv(p.tex_map, 1, setup.tex_map);
    }
    float konst[16];
    for (int s = 0; s < 4; ++s)
        for (int i = 0; i < 4; ++i) konst[s * 4 + i] = m.stage[s].konst[i];
    glUniform4fv(p.reg, 4, &m.reg[0][0]);
    glUniform4fv(p.konst, 4, konst);
    for (int i = 0; i < 2; ++i) {
        glActiveTexture(GLenum(GL_TEXTURE0 + i));
        glBindTexture(GL_TEXTURE_2D, m.texture[i] ? m.texture[i]->id : white_);
    }
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(Vertex) * 4, corners);
    glDrawArrays(GL_TRIANGLE_FAN, 0, 4);
}

TextureCache::~TextureCache() {
    for (auto& entry : textures_)
        if (entry.second && entry.second->id) glDeleteTextures(1, &entry.second->id);
}

const Texture* TextureCache::find(const std::string& name) const {
    const auto found = textures_.find(name);
    return found == textures_.end() ? nullptr : found->second.get();
}

const Texture* TextureCache::image(const std::string& name, const Image& image) {
    if (const Texture* known = find(name)) return known;
    auto texture = std::make_unique<Texture>();
    texture->width = image.width;
    texture->height = image.height;
    glGenTextures(1, &texture->id);
    glBindTexture(GL_TEXTURE_2D, texture->id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, GLsizei(image.width), GLsizei(image.height), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                 image.rgba.data());
    const auto wrap = [](std::uint8_t mode) {
        return mode == 1 ? GL_REPEAT : (mode == 2 ? GL_MIRRORED_REPEAT : GL_CLAMP_TO_EDGE);
    };
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap(image.wrap_s));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap(image.wrap_t));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    return (textures_[name] = std::move(texture)).get();
}

const Texture* TextureCache::get(const std::string& name, const Bytes& bti) {
    if (const Texture* known = find(name)) return known;
    Image decoded;
    if (!decode_bti(bti, decoded)) return nullptr;
    return image(name, decoded);
}

bool Layout::load(const Bytes& d, const std::map<std::string, Bytes>& files, TextureCache& textures) {
    panes_.clear();
    materials_.clear();
    if (d.size() < 0x20 || std::memcmp(d.data(), "SCRNblo2", 8) != 0) return false;
    std::vector<std::string> names;
    std::vector<int> parents{-1};
    int last = -1;
    for (std::size_t at = 0x20; at + 8 <= d.size();) {
        const std::uint8_t* b = &d[at];
        const std::uint32_t size = be32(b + 4);
        if (size < 8 || at + size > d.size()) break;
        if (!std::memcmp(b, "TEX1", 4)) {
            const unsigned count = be16(b + 8);
            const std::uint8_t* table = b + be32(b + 12);
            for (unsigned i = 0; i < count; ++i) {
                const std::uint8_t* entry = table + be16(table + 2 + i * 2);
                names.emplace_back(reinterpret_cast<const char*>(entry + 2), entry[1]);
            }
        } else if (!std::memcmp(b, "MAT1", 4)) {
            const unsigned count = be16(b + 8);
            const auto table = [&](int k) { return b + be32(b + 0x0c + 4 * k); };
            for (unsigned i = 0; i < count; ++i) {
                const std::uint8_t* init = table(0) + std::size_t(be16(table(1) + i * 2)) * 0xe8;
                Material m;
                m.alpha_calc = init[6];
                m.stages = table(16)[init[4]];
                if (be16(init + 8) != 0xffff) std::memcpy(m.mat_color, table(5) + be16(init + 8) * 4, 4);
                if (be16(init + 0x0c) != 0xffff) m.color_from_vertex = table(7)[be16(init + 0x0c) * 4 + 1] & 1;
                if (be16(init + 0x0e) != 0xffff) m.alpha_from_vertex = table(7)[be16(init + 0x0e) * 4 + 1] & 1;
                for (int t = 0; t < 2; ++t) {
                    const std::uint16_t no = be16(init + 0x38 + t * 2);
                    if (no == 0xffff) continue;
                    const std::uint16_t index = be16(table(11) + no * 2);
                    if (index >= names.size()) continue;
                    const std::string name = lower(names[index]);
                    const auto file = files.find(name);
                    if (file != files.end()) m.texture[t] = textures.get(name, file->second);
                }
                for (int r = 0; r < 4; ++r) {
                    const std::uint16_t index = be16(init + 0x92 + r * 2);
                    const int reg = r == 3 ? 0 : r + 1;
                    for (int c = 0; c < 4; ++c)
                        m.reg[reg][c] = index == 0xffff ? 1.f : s16(table(14) + index * 8 + c * 2) / 255.f;
                }
                float kcolor[4][4];
                for (int k = 0; k < 4; ++k) {
                    const std::uint16_t index = be16(init + 0x4a + k * 2);
                    for (int c = 0; c < 4; ++c) kcolor[k][c] = index == 0xffff ? 1.f : table(15)[index * 4 + c] / 255.f;
                }
                for (unsigned s = 0; s < 4 && s < m.stages; ++s) {
                    Material::Stage& st = m.stage[s];
                    const std::uint16_t info = be16(init + 0x9a + s * 2);
                    if (info != 0xffff) {
                        const std::uint8_t* e = table(17) + info * 0x14;
                        for (int k = 0; k < 4; ++k) {
                            st.color[k] = e[1 + k];
                            st.alpha[k] = e[0x0a + k];
                        }
                        st.color_op = e[5];
                        st.color_bias = e[6];
                        st.color_scale = e[7];
                        st.color_clamp = e[8];
                        st.color_reg = e[9];
                        st.alpha_op = e[0x0e];
                        st.alpha_bias = e[0x0f];
                        st.alpha_scale = e[0x10];
                        st.alpha_clamp = e[0x11];
                        st.alpha_reg = e[0x12];
                    } else {
                        st.color[0] = 15;
                        st.color[1] = 15;
                        st.color[2] = 15;
                        st.color[3] = 10;
                        st.alpha[0] = 7;
                        st.alpha[1] = 7;
                        st.alpha[2] = 7;
                        st.alpha[3] = 5;
                        st.color_clamp = st.alpha_clamp = 1;
                    }
                    const std::uint16_t order = be16(init + 0x72 + s * 2);
                    st.texture = order == 0xffff ? 0xff : table(13)[order * 4 + 1];
                    const std::uint8_t ksel = init[0x52 + s], kasel = init[0x62 + s];
                    const auto konst = [&](std::uint8_t sel, int channel) -> float {
                        if (sel == 0xff) return 1.f;
                        if (sel < 8) return float(8 - sel) / 8.f;
                        if (sel >= 0x0c && sel <= 0x0f) return kcolor[sel - 0x0c][channel];
                        if (sel >= 0x10 && sel <= 0x1f) return kcolor[(sel - 0x10) % 4][(sel - 0x10) / 4];
                        return 1.f;
                    };
                    for (int c = 0; c < 3; ++c) st.konst[c] = konst(ksel, c);
                    st.konst[3] = konst(kasel, 3);
                }
                materials_.push_back(m);
            }
        } else if (!std::memcmp(b, "BGN1", 4)) {
            parents.push_back(last);
        } else if (!std::memcmp(b, "END1", 4)) {
            if (parents.size() > 1) parents.pop_back();
        } else if (!std::memcmp(b, "PAN2", 4) || !std::memcmp(b, "PIC2", 4) || !std::memcmp(b, "WIN2", 4) ||
                   !std::memcmp(b, "TBX2", 4)) {
            const bool plain = !std::memcmp(b, "PAN2", 4);
            const std::uint8_t* p = plain ? b : b + 8;
            const std::uint8_t* trailer = p + be32(p + 4);
            Pane pane;
            pane.kind = plain ? Plain : (b[0] == 'P' ? Picture : (b[0] == 'W' ? Window : TextBox));
            pane.visible = p[0x0c] != 0;
            pane.base = p[0x0d];
            pane.tag = be64(p + 0x10);
            pane.message = be64(p + 0x18);
            pane.width = befloat(p + 0x20);
            pane.height = befloat(p + 0x24);
            pane.scale_x = befloat(p + 0x28);
            pane.scale_y = befloat(p + 0x2c);
            pane.angle = befloat(p + 0x38);
            pane.x = befloat(p + 0x3c);
            pane.y = befloat(p + 0x40);
            if (pane.kind == Picture) {
                pane.material = be16(trailer + 4);
                for (int i = 0; i < 4; ++i) {
                    pane.uv[i][0] = s16(trailer + 0x10 + i * 4) / 256.f;
                    pane.uv[i][1] = s16(trailer + 0x12 + i * 4) / 256.f;
                    std::memcpy(pane.corner[i], trailer + 0x20 + i * 4, 4);
                }
            } else if (pane.kind == Window) {
                for (int i = 0; i < 4; ++i) {
                    const std::uint16_t id = be16(trailer + 0x10 + i * 2);
                    pane.frame[i] = id == 0xffff ? -1 : id;
                    std::memcpy(pane.content_color[i], trailer + 0x30 + i * 4, 4);
                }
                pane.wrap = trailer[0x18];
                pane.area[0] = be16(trailer + 0x1a);
                pane.area[1] = be16(trailer + 0x1c);
                pane.area[2] = pane.area[0] + be16(trailer + 0x1e);
                pane.area[3] = pane.area[1] + be16(trailer + 0x20);
                const std::uint16_t contents = be16(trailer + 0x24);
                pane.material = contents == 0xffff ? -1 : contents;
            } else if (pane.kind == TextBox) {
                const std::uint16_t material = be16(trailer + 4);
                pane.material = material == 0xffff ? -1 : material;
                pane.char_spacing = s16(trailer + 6);
                pane.line_spacing = s16(trailer + 8);
                pane.font_width = be16(trailer + 0x0a);
                pane.font_height = be16(trailer + 0x0c);
                pane.hbind = trailer[0x0e];
                pane.vbind = trailer[0x0f];
                std::memcpy(pane.char_color, trailer + 0x10, 4);
                std::memcpy(pane.gradient_color, trailer + 0x14, 4);
                const unsigned length =
                    std::min<unsigned>(be16(trailer + 0x1e), unsigned(d.data() + d.size() - (trailer + 0x20)));
                for (unsigned i = 0; i < length && trailer[0x20 + i]; ++i) pane.text.push_back(char(trailer[0x20 + i]));
            }
            pane.parent = parents.back();
            last = int(panes_.size());
            if (pane.parent >= 0) panes_[std::size_t(pane.parent)].children.push_back(last);
            panes_.push_back(std::move(pane));
            reshape(last);
        }
        at += size;
    }
    return !panes_.empty();
}

int Layout::find(const char* tag) const {
    const std::uint64_t wanted = name_tag(tag);
    for (std::size_t i = 0; i < panes_.size(); ++i)
        if (panes_[i].tag == wanted) return int(i);
    return -1;
}

void Layout::reshape(int index) {
    Pane& p = pane(index);
    const float ox = p.width * (p.base % 3) / 2.f, oy = p.height * (p.base / 3) / 2.f;
    p.bounds[0] = -ox;
    p.bounds[1] = -oy;
    p.bounds[2] = p.width - ox;
    p.bounds[3] = p.height - oy;
}

Affine Layout::local(int index) const {
    const Pane& p = pane(index);
    return Affine::translate(p.x, p.y) * Affine::rotate(p.angle) * Affine::scale(p.scale_x, p.scale_y);
}

Affine Layout::global(int index) const {
    Affine m = local(index);
    for (int at = pane(index).parent; at >= 0; at = pane(at).parent) m = local(at) * m;
    return m;
}

const Material* Layout::material(int index) const {
    return index >= 0 && std::size_t(index) < materials_.size() ? &materials_[std::size_t(index)] : nullptr;
}

void Layout::draw(Renderer& renderer, const Affine& transform, const TextStyle& text, const Messages& messages,
                  int index) const {
    const Pane& p = pane(index);
    if (!p.visible) return;
    const Affine m = transform * local(index);
    draw_self(renderer, index, transform, text, messages, p.alpha);
    for (const int child : p.children) draw(renderer, m, text, messages, child);
}

void Layout::draw_self(Renderer& renderer, int index, const Affine& transform, const TextStyle& text,
                       const Messages& messages, std::uint8_t alpha) const {
    const Pane& p = pane(index);
    const Affine m = transform * local(index);
    switch (p.kind) {
    case Picture: draw_picture(renderer, p, m, alpha); break;
    case Window: draw_window(renderer, p, m, alpha); break;
    case TextBox: draw_text(renderer, p, m, text, messages, alpha); break;
    case Plain: break;
    }
}

void Layout::draw_picture(Renderer& renderer, const Pane& p, const Affine& m, std::uint8_t alpha) const {
    const Material* material = this->material(p.material);
    if (!material) return;
    const float x[4] = {p.bounds[0], p.bounds[2], p.bounds[2], p.bounds[0]};
    const float y[4] = {p.bounds[1], p.bounds[1], p.bounds[3], p.bounds[3]};
    // The quad goes TL, TR, BR, BL; the pane stores TL, TR, BL, BR.
    const int corner[4] = {0, 1, 3, 2};
    Vertex v[4];
    for (int i = 0; i < 4; ++i) {
        m.apply(x[i], y[i], v[i].x, v[i].y);
        v[i].u = p.uv[corner[i]][0];
        v[i].v = p.uv[corner[i]][1];
        raster(*material, p.corner[corner[i]], alpha, v[i].color);
    }
    renderer.quad(*material, v);
}

void Layout::draw_window(Renderer& renderer, const Pane& p, const Affine& m, std::uint8_t alpha) const {
    const float bx0 = p.bounds[0], by0 = p.bounds[1], bx1 = p.bounds[2], by1 = p.bounds[3];
    if (const Material* contents = material(p.material)) {
        const float x0 = bx0 + p.area[0], y0 = by0 + p.area[1], x1 = bx0 + p.area[2], y1 = by0 + p.area[3];
        float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
        if (const Texture* t = contents->texture[0]) {
            const float w = (x1 - x0) / float(t->width), h = (y1 - y0) / float(t->height);
            u0 = -(w - 1) / 2;
            v0 = -(h - 1) / 2;
            u1 = u0 + w;
            v1 = v0 + h;
        }
        const float px[4] = {x0, x1, x1, x0}, py[4] = {y0, y0, y1, y1}, pu[4] = {u0, u1, u1, u0},
                    pv[4] = {v0, v0, v1, v1};
        // A (TL), B (TR), C (BL), D (BR).
        const int corner[4] = {0, 1, 3, 2};
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            m.apply(px[i], py[i], v[i].x, v[i].y);
            v[i].u = pu[i];
            v[i].v = pv[i];
            raster(*contents, p.content_color[corner[i]], alpha, v[i].color);
        }
        renderer.quad(*contents, v);
    }
    const Material* frames[4];
    for (int i = 0; i < 4; ++i) {
        frames[i] = material(p.frame[i]);
        if (!frames[i] || !frames[i]->texture[0]) return;
    }
    const Texture* t0 = frames[0]->texture[0];
    const Texture* t3 = frames[3]->texture[0];
    const float left = bx0, top = by0, right = bx1 - float(t3->width), bottom = by1 - float(t3->height);
    const float inner_x = left + float(t0->width), inner_y = top + float(t0->height);
    const auto piece = [&](const Material* mat, float x, float y, float w, float h, unsigned s0, unsigned t0_,
                           unsigned s1, unsigned t1) {
        std::uint8_t a = 255;
        if (mat->alpha_from_vertex && mat->alpha_calc == 1) a = std::uint8_t(mat->mat_color[3] * alpha / 255);
        const float px[4] = {x, x + w, x + w, x}, py[4] = {y, y, y + h, y + h};
        const float pu[4] = {s1 / 32768.f, s0 / 32768.f, s0 / 32768.f, s1 / 32768.f};
        const float pv[4] = {t1 / 32768.f, t1 / 32768.f, t0_ / 32768.f, t0_ / 32768.f};
        const std::uint8_t white[4] = {255, 255, 255, a};
        Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            m.apply(px[i], py[i], v[i].x, v[i].y);
            v[i].u = pu[i];
            v[i].v = pv[i];
            raster(*mat, white, 255, v[i].color);
        }
        renderer.quad(*mat, v);
    };
    const unsigned w = p.wrap;
    const auto bit = [w](unsigned mask, unsigned set, unsigned clear) { return (w & mask) ? set : clear; };
    unsigned s, t;
    s = bit(0x80, 0, 0x8000);
    t = bit(0x40, 0, 0x8000);
    piece(frames[0], left, top, float(t0->width), float(t0->height), s, t, 0x8000 - s, 0x8000 - t);
    s = bit(0x20, 0, 0x8000);
    t = bit(0x10, 0, 0x8000);
    piece(frames[1], right, top, float(t3->width), float(t0->height), s, t, 0x8000 - s, 0x8000 - t);
    s = bit(0x20, 0x8000, 0);
    t = bit(0x10, 0, 0x8000);
    piece(frames[1], inner_x, top, right - inner_x, float(t0->height), s, t, s, t ^ 0x8000);
    s = bit(2, 0, 0x8000);
    t = bit(1, 0, 0x8000);
    piece(frames[3], right, bottom, float(t3->width), float(t3->height), s, t, 0x8000 - s, 0x8000 - t);
    s = bit(2, 0x8000, 0);
    t = bit(1, 0, 0x8000);
    piece(frames[3], inner_x, bottom, right - inner_x, float(t3->height), s, t, s, t ^ 0x8000);
    s = bit(2, 0, 0x8000);
    t = bit(1, 0x8000, 0);
    piece(frames[3], right, inner_y, float(t3->width), bottom - inner_y, s, t, s ^ 0x8000, t);
    s = bit(8, 0, 0x8000);
    t = bit(4, 0, 0x8000);
    piece(frames[2], left, bottom, float(t0->width), float(t3->height), s, t, 0x8000 - s, 0x8000 - t);
    s = bit(8, 0, 0x8000);
    t = bit(4, 0x8000, 0);
    piece(frames[2], left, inner_y, float(t0->width), bottom - inner_y, s, t, s ^ 0x8000, t);
}

void Layout::draw_text(Renderer& renderer, const Pane& p, const Affine& m, const TextStyle& style,
                       const Messages& messages, std::uint8_t alpha) const {
    const std::string* text = &p.text;
    if (p.message)
        if (const std::string* found = messages.find(p.message)) text = found;
    if (text->empty()) return;
    Material material;
    if (const Material* own = this->material(p.material)) {
        material = *own;
    } else {
        const float black[4] = {0, 0, 0, 0}, white[4] = {1, 1, 1, 1};
        material = Material::black_white(nullptr, black, white);
    }
    second_screen::TextBox box{p.bounds[0],    p.bounds[1],    p.bounds[2], p.bounds[3], p.font_width, p.font_height,
                               p.char_spacing, p.line_spacing, p.hbind,     p.vbind,     {},           {}};
    std::memcpy(box.top, p.char_color, 4);
    std::memcpy(box.bottom, p.gradient_color, 4);
    second_screen::draw_text(renderer, material, style, *text, box, m, alpha);
}

void draw_text(Renderer& renderer, const Material& base, const TextStyle& style, const std::string& text,
               const TextBox& box, const Affine& transform, std::uint8_t alpha) {
    const Font* font = style.font;
    if (!font || !style.atlas || font->cell_width <= 0) return;
    Material material = base;
    material.texture[0] = style.atlas;
    for (unsigned s = 0; s < material.stages && s < 4; ++s)
        if (material.stage[s].texture == 0xff && (material.stage[s].color[0] == 8 || material.stage[s].color[1] == 8 ||
                                                  material.stage[s].color[2] == 8 || material.stage[s].alpha[2] == 4))
            material.stage[s].texture = 0;
    const float sx = box.font_width / float(font->cell_width);
    const float height = float(font->ascent + font->descent);
    const float ascent = height > 0 ? font->ascent * box.font_height / height : box.font_height;
    const float descent = height > 0 ? font->descent * box.font_height / height : 0;
    std::vector<std::string> lines(1);
    for (const char c : text) {
        if (c == '\n') lines.emplace_back();
        else lines.back().push_back(c);
    }
    const auto line_width = [&](const std::string& line) {
        float w = 0;
        for (std::size_t i = 0; i < line.size(); ++i) {
            const Font::Glyph& g = font->glyphs[static_cast<unsigned char>(line[i])];
            w += (g.present ? g.advance : font->width) * sx + (i + 1 < line.size() ? box.char_spacing : 0);
        }
        return w;
    };
    const float total = float(lines.size() - 1) * box.line_spacing + ascent + descent;
    float baseline = box.y0 + ascent;
    if (box.vbind == 0) baseline += (box.y1 - box.y0 - total) / 2;
    else if (box.vbind == 1) baseline += box.y1 - box.y0 - total;
    for (const std::string& line : lines) {
        float pen = box.x0;
        const float w = line_width(line);
        if (box.hbind == 0) pen += (box.x1 - box.x0 - w) / 2;
        else if (box.hbind == 1) pen += box.x1 - box.x0 - w;
        for (const char c : line) {
            const Font::Glyph& g = font->glyphs[static_cast<unsigned char>(c)];
            if (g.present) {
                const float x0 = pen - g.left * sx, x1 = x0 + box.font_width, y0 = baseline - ascent,
                            y1 = baseline + descent;
                const float px[4] = {x0, x1, x1, x0}, py[4] = {y0, y0, y1, y1};
                const float pu[4] = {g.u0, g.u1, g.u1, g.u0}, pv[4] = {g.v0, g.v0, g.v1, g.v1};
                Vertex v[4];
                for (int i = 0; i < 4; ++i) {
                    transform.apply(px[i], py[i], v[i].x, v[i].y);
                    v[i].u = pu[i];
                    v[i].v = pv[i];
                    raster(material, i < 2 ? box.top : box.bottom, alpha, v[i].color);
                }
                renderer.quad(material, v);
            }
            pen += (g.present ? g.advance : font->width) * sx + box.char_spacing;
        }
        baseline += box.line_spacing;
    }
}
}
