#pragma once
#include "second_screen/assets.hpp"
#include <GLES3/gl3.h>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

// The game's 2D layouts (J2D "SCRNblo2" screens) drawn with OpenGL ES 3: pictures, windows and
// text boxes with their materials' TEV stages, as J2DPictureEx, J2DWindowEx and J2DTextBoxEx draw
// them. Use it on one thread with a GLES 3 context current.
namespace p2::second_screen {
// x' = a x + c y + tx, y' = b x + d y + ty (y down).
struct Affine {
    float a = 1, b = 0, c = 0, d = 1, tx = 0, ty = 0;
    Affine operator*(const Affine& o) const;
    void apply(float x, float y, float& ox, float& oy) const;
    static Affine translate(float x, float y);
    static Affine scale(float x, float y);
    // J2D's angle: positive turns counter-clockwise on screen.
    static Affine rotate(float degrees);
};

struct Texture {
    GLuint id = 0;
    unsigned width = 0, height = 0;
};

struct Material {
    struct Stage {
        std::uint8_t color[4], alpha[4];
        std::uint8_t color_op, color_bias, color_scale, color_clamp, color_reg;
        std::uint8_t alpha_op, alpha_bias, alpha_scale, alpha_clamp, alpha_reg;
        std::uint8_t texture;
        float konst[4];
    };
    unsigned stages = 1;
    Stage stage[4]{};
    // PREV, REG0, REG1, REG2 at the start of the stages.
    float reg[4][4]{};
    const Texture* texture[2]{};
    std::uint8_t mat_color[4] = {255, 255, 255, 255};
    bool color_from_vertex = true, alpha_from_vertex = true;
    std::uint8_t alpha_calc = 0;
    // lerp(black, white, texture) x vertex colour, J2DPicture's default.
    static Material black_white(const Texture* texture, const float black[4], const float white[4]);
};

struct Vertex {
    float x, y, u, v;
    float color[4];
};

class Renderer {
public:
    Renderer();
    ~Renderer();
    bool ready() const { return program_ != 0; }
    // Pixels from the top left of the bound framebuffer.
    void begin(unsigned width, unsigned height);
    // Corners in order top left, top right, bottom right, bottom left.
    void quad(const Material& material, const Vertex corners[4]);
    void scissor(bool enable, float x0 = 0, float y0 = 0, float x1 = 0, float y1 = 0);

private:
    GLuint program_ = 0, buffer_ = 0, array_ = 0;
    GLint u_screen_ = -1, u_tex_[2]{-1, -1}, u_stages_ = -1, u_color_in_ = -1, u_alpha_in_ = -1, u_color_mode_ = -1,
          u_alpha_mode_ = -1, u_tex_map_ = -1, u_reg_ = -1, u_konst_ = -1;
    unsigned height_ = 0;
    GLuint white_ = 0;
};

class TextureCache {
public:
    ~TextureCache();
    // A texture decoded from a BTI file, kept under its name; null when it cannot be decoded.
    const Texture* get(const std::string& name, const Bytes& bti);
    const Texture* find(const std::string& name) const;
    const Texture* image(const std::string& name, const Image& image);

private:
    std::map<std::string, std::unique_ptr<Texture>> textures_;
};

struct TextStyle {
    const Font* font = nullptr;
    const Texture* atlas = nullptr;
};

class Layout {
public:
    enum Kind : std::uint8_t { Plain, Picture, Window, TextBox };
    struct Pane {
        Kind kind = Plain;
        std::uint64_t tag = 0, message = 0;
        bool visible = true;
        std::uint8_t base = 0, alpha = 255;
        float width = 0, height = 0, scale_x = 1, scale_y = 1, angle = 0, x = 0, y = 0;
        int parent = -1;
        std::vector<int> children;
        // Picture: material, texture coordinates and colours TL, TR, BL, BR.
        int material = -1;
        float uv[4][2]{{0, 0}, {1, 0}, {0, 1}, {1, 1}};
        std::uint8_t corner[4][4]{};
        // Window: frame materials TL, TR, BL, BR; contents area and colours TL, TR, BL, BR.
        int frame[4]{-1, -1, -1, -1};
        std::uint8_t wrap = 0;
        float area[4]{};
        std::uint8_t content_color[4][4]{};
        // Text box.
        float char_spacing = 0, line_spacing = 0, font_width = 0, font_height = 0;
        std::uint8_t hbind = 0, vbind = 0;
        std::uint8_t char_color[4]{}, gradient_color[4]{};
        std::string text;
        // Left, top, right, bottom around the anchor.
        float bounds[4]{};
    };

    // files: the archive the layout came from, by lower-case name (textures are timg/name).
    bool load(const Bytes& blo, const std::map<std::string, Bytes>& files, TextureCache& textures);
    int find(const char* tag) const;
    Pane& pane(int index) { return panes_[std::size_t(index)]; }
    const Pane& pane(int index) const { return panes_[std::size_t(index)]; }
    std::size_t size() const { return panes_.size(); }
    // The pane's own transform and the one from layout space.
    Affine local(int index) const;
    Affine global(int index) const;
    // Recomputes the anchor bounds after a size or base change.
    void reshape(int index);
    // The pane and its visible children; transform maps layout space to pixels.
    void draw(Renderer& renderer, const Affine& transform, const TextStyle& text, const Messages& messages, int index = 0) const;
    // Only the pane itself, with transform mapping its parent's space to pixels.
    void draw_self(Renderer& renderer, int index, const Affine& transform, const TextStyle& text, const Messages& messages,
                   std::uint8_t alpha = 255) const;
    const Material* material(int index) const;
    Material* material(int index) {
        return index >= 0 && std::size_t(index) < materials_.size() ? &materials_[std::size_t(index)] : nullptr;
    }

private:
    void draw_picture(Renderer& renderer, const Pane& pane, const Affine& m, std::uint8_t alpha) const;
    void draw_window(Renderer& renderer, const Pane& pane, const Affine& m, std::uint8_t alpha) const;
    void draw_text(Renderer& renderer, const Pane& pane, const Affine& m, const TextStyle& text, const Messages& messages,
                   std::uint8_t alpha) const;
    std::vector<Pane> panes_;
    std::vector<Material> materials_;
};

// Draws text with a font into a box, as J2DTextBox lays it out.
struct TextBox {
    float x0, y0, x1, y1;
    float font_width, font_height, char_spacing, line_spacing;
    std::uint8_t hbind, vbind;
    std::uint8_t top[4], bottom[4];
};
void draw_text(Renderer& renderer, const Material& material, const TextStyle& style, const std::string& text, const TextBox& box,
               const Affine& transform, std::uint8_t alpha);
}
