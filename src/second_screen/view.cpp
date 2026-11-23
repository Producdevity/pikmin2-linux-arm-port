#include "second_screen/view.hpp"
#include "second_screen/layout.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace p2::second_screen {
namespace {
// og::newScreen::ObjSMenuMap: the map opens at this zoom, twice as close in caves.
constexpr float zoom_start = 1.8f, zoom_min = 0.5f, zoom_max = 8.f;
constexpr float icon_scale = 0.7f, navi_scale = 1.05f;
constexpr float drag_threshold = 12.f;

// Radar::cRadarType to the map_icon.blo pane the pause menu copies for it.
const char* const icon_panes[] = {"oniyon_r", "oniyon_b", "oniyon_y", "piki_r", "piki__b", "piki_y", "piki_bl", "piki_w",
                                  "piki_fr",  "piki_me",  "kanketu",  "cave",   "pot",     "luji",   "orima",   "ufo",
                                  "takara",   "takara",   "takara",   "cave",   "comp_c",  "cave"};
constexpr unsigned map_incomplete_cave = 0x0b, map_completed_cave = 0x14, map_hole = 0x15;
const char* const course_maps[] = {"tutorial", "forest", "yakushima", "last"};

std::uint64_t name_tag(const char* name) {
    std::uint64_t value = 0;
    for (; *name; ++name) value = value << 8 | std::uint8_t(*name);
    return value;
}

struct Counter {
    const char* prefix;
    int digits;
};

struct Touch {
    bool down = false, dragging = false;
    float start_x = 0, start_y = 0, last_x = 0, last_y = 0;
    float pan_x = 0, pan_y = 0;
    unsigned taps = 0;
};
}

struct View::Impl {
    Renderer renderer;
    TextureCache textures;
    Layout map, icons, pause;
    int coin = -1;
    Messages messages;
    Font font;
    TextStyle text;
    const Texture* course[4]{};
    const Texture* digit[10]{};
    std::string gamedata;
    std::map<std::string, const Texture*> units;
    float ntairetu_y = 0;
    // Map navigation, owned by the draw thread.
    float zoom = zoom_start, pan_x = 0, pan_y = 0;
    unsigned zoom_level = 0;
    bool panned = false;
    std::uint32_t place = ~0u;
    unsigned taps_seen = 0;
    std::mutex touch_lock;
    Touch touch;

    bool load(const std::string& root);
    const Texture* unit(const char* name);
    void show(const char* tag, bool visible) {
        const int index = map.find(tag);
        if (index >= 0) map.pane(index).visible = visible;
    }
    bool shown(int index) const {
        for (; index >= 0; index = map.pane(index).parent)
            if (!map.pane(index).visible) return false;
        return true;
    }
    void counters(const Status& s);
    void draw_counter(const Affine& fit, const Counter& counter, int value);
    void draw_map(const Affine& fit, unsigned width, unsigned height, const Status& s);
    void draw_footer(const Status& s);
    void draw_coin(const Affine& fit);
};

bool View::Impl::load(const std::string& root) {
    gamedata = root;
    const auto archive = [&](const char* path) { return read_archive(read_file(root + "/files/" + path)); };
    const auto map_files = archive("new_screen/eng/res_s_menu_map.szs");
    const auto pause_files = archive("new_screen/eng/res_s_menu_pause.szs");
    const auto find = [](const std::map<std::string, Bytes>& files, const char* name) -> const Bytes* {
        const auto found = files.find(name);
        return found == files.end() ? nullptr : &found->second;
    };
    const Bytes* layout = find(map_files, "s_menu_map_l.blo");
    const Bytes* icon_layout = find(map_files, "map_icon.blo");
    if (!renderer.ready() || !layout || !icon_layout || !map.load(*layout, map_files, textures) ||
        !icons.load(*icon_layout, map_files, textures))
        return false;
    const auto mes = read_archive(read_file(root + "/files/message/mesRes_eng.szs"));
    if (const Bytes* bmg = find(mes, "pikmin2.bmg")) messages.load(*bmg);
    const auto fonts = read_archive(read_file(root + "/files/message/font_foreign.szs"));
    if (const Bytes* bfn = find(fonts, "pikmin2main.bfn"); bfn && font.load(*bfn)) {
        text.font = &font;
        text.atlas = textures.image("font", font.atlas);
    }
    for (int i = 0; i < 10; ++i) {
        const std::string name = std::to_string(i) + "_28.bti";
        if (const Bytes* bti = find(map_files, name.c_str())) digit[i] = textures.get(name, *bti);
    }
    // The pause menu's Poko coin, with its own gold material.
    if (const Bytes* pause_layout = find(pause_files, "s_menu_pause_l.blo"); pause_layout && pause.load(*pause_layout, pause_files, textures)) {
        coin = pause.find("PICT_013");
        if (coin >= 0) {
            Layout::Pane& pane = pause.pane(coin);
            pane.x = pane.y = 0;
            pane.base = 4;
            pause.reshape(coin);
        }
    }
    for (int i = 0; i < 4; ++i) {
        const std::string name = std::string("map_") + course_maps[i];
        const auto files = archive(("new_screen/cmn/res_map_image_" + std::string(course_maps[i]) + ".szs").c_str());
        if (const Bytes* bti = find(files, (name + ".bti").c_str())) course[i] = textures.get(name, *bti);
    }
    // Icons are drawn at their map point, so each starts at the origin of its own transform.
    for (std::size_t i = 0; i < icons.size(); ++i)
        if (icons.pane(int(i)).parent == 0) {
            icons.pane(int(i)).x = icons.pane(int(i)).y = 0;
            icons.pane(int(i)).angle = 0;
        }
    // The tab header, the stick hints and the animated sparkle stay off this screen.
    for (const char* tag : {"NULL_ALL", "btn_c1", "btnc2", "btn_3d1", "btn_3d2", "Peffect"}) show(tag, false);
    if (const int index = map.find("Ntairetu"); index >= 0) ntairetu_y = map.pane(index).y;
    // The Pokos start after the coin, left-aligned.
    if (const int index = map.find("zoom"); index >= 0) {
        Layout::Pane& pane = map.pane(index);
        pane.x += pane.height + 2;
        pane.hbind = 2;
    }
    return true;
}

const Texture* View::Impl::unit(const char* name) {
    const auto known = units.find(name);
    if (known != units.end()) return known->second;
    const auto files = read_archive(read_file(gamedata + "/files/user/Mukki/mapunits/arc/" + name + "/arc.szs"));
    const auto bti = files.find("texture.bti");
    const Texture* texture = bti == files.end() ? nullptr : textures.get(std::string("unit/") + name, bti->second);
    units[name] = texture;
    return texture;
}

// og::newScreen::ObjSMenuMap::initMapIcon and MapCounter: only what the player has found shows.
void View::Impl::counters(const Status& s) {
    const bool red = s.unlocked & 1, yellow = s.unlocked & 2, blue = s.unlocked & 4, white = s.unlocked & 8,
               purple = s.unlocked & 16;
    const bool found[10] = {red, yellow, blue, white, purple, red, yellow, blue, white, purple};
    char tag[8];
    for (int i = 0; i < 10; ++i) {
        std::snprintf(tag, sizeof tag, "Npk%02d", i + 1);
        show(tag, found[i]);
    }
    show("Npk11", s.unlocked != 0);
    const bool rocket = white || purple;
    show("Nrocket", rocket);
    show("Nrock_1", !s.debt_paid);
    show("Nrock_2", s.debt_paid != 0);
    if (const int index = map.find("Ntairetu"); index >= 0) map.pane(index).y = rocket ? ntairetu_y : ntairetu_y - 50;
    const int onions = red && yellow && blue ? 4 : (red && blue ? 3 : (red && yellow ? 2 : (red ? 1 : 0)));
    for (int i = 1; i <= 4; ++i) {
        std::snprintf(tag, sizeof tag, "Nonyn_%d", i);
        show(tag, i == onions);
    }
    show("Ntai_1", blue);
    show("Ntai_2", yellow);
    if (const int index = map.find("Tmapti"); index >= 0) map.pane(index).message = s.title;
}

// og::Screen::CallBack_CounterRV: digits right to left from the _r pane, squeezed to fit the
// space from _r to _l when there are more of them than panes.
void View::Impl::draw_counter(const Affine& fit, const Counter& counter, int value) {
    char tag[8];
    int pane[3];
    const char suffix[3] = {'r', 'c', 'l'};
    for (int i = 0; i < 3; ++i) {
        std::snprintf(tag, sizeof tag, "%s%c", counter.prefix, suffix[i]);
        pane[i] = map.find(tag);
        if (pane[i] < 0) return;
    }
    Layout::Pane& r = map.pane(pane[0]);
    const Layout::Pane& c = map.pane(pane[1]);
    const Layout::Pane& l = map.pane(pane[2]);
    const float x = r.x, scale_x = r.scale_x, scale_y = r.scale_y;
    const bool visible = r.visible;
    for (int i = 0; i < 3; ++i) map.pane(pane[i]).visible = false;
    if (!shown(r.parent)) return;
    value = std::max(value, 0);
    int digits = 1;
    for (int v = value; v >= 10; v /= 10) ++digits;
    digits = std::min(digits, counter.digits);
    const float width = r.width, step = std::fabs(r.x - c.x), span = width + std::fabs(r.x - l.x);
    float keta = 1, offset = 0;
    if (step * float(digits - 1) + width > span) {
        keta = span / (step * float(digits - 1) + width);
        offset = width / 2 * (1 - keta);
    }
    Material* material = map.material(r.material);
    const Texture* original = material ? material->texture[0] : nullptr;
    const Affine parent = fit * map.global(r.parent);
    r.visible = true;
    for (int i = 0, v = value; i < digits; ++i, v /= 10) {
        r.x = x + offset - float(i) * step * keta;
        r.scale_x = scale_x * keta;
        r.scale_y = scale_y * keta;
        if (material) material->texture[0] = digit[v % 10];
        map.draw_self(renderer, pane[0], parent, text, messages);
    }
    r.x = x;
    r.scale_x = scale_x;
    r.scale_y = scale_y;
    r.visible = visible;
    if (material) material->texture[0] = original;
}

void View::Impl::draw_map(const Affine& fit, unsigned width, unsigned height, const Status& s) {
    const int centre = map.find("map_cent");
    if (centre < 0) return;
    const Affine frame = fit * map.global(centre);
    const Layout::Pane& area = map.pane(centre);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < 4; ++i) {
        float x, y;
        frame.apply(area.bounds[i % 2 ? 2 : 0], area.bounds[i / 2 ? 3 : 1], x, y);
        x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
    }
    x0 = std::max(x0, 0.f); y0 = std::max(y0, 0.f);
    x1 = std::min(x1, float(width)); y1 = std::min(y1, float(height));

    const bool cave = s.in_cave != 0;
    const Texture* ground = !cave && s.course < 4 ? course[s.course] : nullptr;
    // og::newScreen::ObjSMenuMap::calcMapPos and the cave radar capture (RandMapMgr: 8 texels per cell).
    const auto to_map = [&](float x, float z, float& u, float& v) {
        if (cave) {
            u = -0.2f + x * 0.047f;
            v = -0.6f + z * 0.047f;
        } else {
            const float w = ground ? float(ground->width) : 0.f, h = ground ? float(ground->height) : 0.f;
            u = 24.5f + w / 2 + x * 0.058f + (s.course == 3 ? w * 1400.f / 4705.6f : 0.f);
            v = -8.85f + h / 2 + z * 0.058f;
        }
    };
    const unsigned active = s.active < 2 && s.captains[s.active].present ? s.active : (s.captains[0].present ? 0 : 1);
    float focus_x = 0, focus_y = 0;
    if (s.captains[active].present) to_map(s.captains[active].x, s.captains[active].z, focus_x, focus_y);

    const float start = cave ? zoom_start * 2 : zoom_start;
    const std::uint32_t place_now = cave ? 0x100 | std::uint32_t(s.title & 0xffff) : s.course;
    if (place_now != place) {
        place = place_now;
        zoom = start;
        zoom_level = 0;
        pan_x = pan_y = 0;
        panned = false;
    }
    {
        std::lock_guard<std::mutex> guard(touch_lock);
        if (touch.pan_x != 0 || touch.pan_y != 0) {
            // Screen pixels back to map texels: undo the fit, the zoom and the map's turn.
            const float k = fit.a * zoom;
            const Affine back = Affine::rotate(-s.angle);
            float du, dv;
            back.apply(touch.pan_x / k, touch.pan_y / k, du, dv);
            pan_x -= du;
            pan_y -= dv;
            panned = true;
            touch.pan_x = touch.pan_y = 0;
        }
        for (; taps_seen != touch.taps; ++taps_seen) {
            if (panned) {
                pan_x = pan_y = 0;
                panned = false;
            } else {
                // Closer, closer still, then the whole map, then back to where it opened.
                zoom_level = (zoom_level + 1) % 4;
                static const float steps[4] = {1, 2, 4, 0.5f};
                zoom = std::clamp(start * steps[zoom_level], zoom_min, zoom_max);
            }
        }
    }
    focus_x += pan_x;
    focus_y += pan_y;
    const Affine place_map = frame * Affine::rotate(s.angle) * Affine::scale(zoom, zoom) * Affine::translate(-focus_x, -focus_y);

    renderer.scissor(true, x0, y0, x1, y1);
    const float black[4] = {0, 0, 50 / 255.f, 0}, white[4] = {210 / 255.f, 220 / 255.f, 1, 1};
    const auto texture_quad = [&](const Texture* texture, float qx, float qy, float qw, float qh, const float u[4], const float v[4]) {
        const Material material = Material::black_white(texture, black, white);
        const float px[4] = {qx, qx + qw, qx + qw, qx}, py[4] = {qy, qy, qy + qh, qy + qh};
        Vertex vertex[4];
        for (int i = 0; i < 4; ++i) {
            place_map.apply(px[i], py[i], vertex[i].x, vertex[i].y);
            vertex[i].u = u[i];
            vertex[i].v = v[i];
            for (float& c : vertex[i].color) c = 1;
        }
        renderer.quad(material, vertex);
    };
    if (ground) {
        const float u[4] = {0, 1, 1, 0}, v[4] = {0, 0, 1, 1};
        texture_quad(ground, 0, 0, float(ground->width), float(ground->height), u, v);
    }
    if (cave) {
        // RandMapDraw::drawFrameBuffer: texture coordinates turned with the unit.
        static const float us[4][4] = {{0, 1, 1, 0}, {0, 0, 1, 1}, {1, 0, 0, 1}, {1, 1, 0, 0}};
        static const float vs[4][4] = {{0, 0, 1, 1}, {1, 0, 0, 1}, {1, 1, 0, 0}, {0, 1, 1, 0}};
        for (unsigned i = 0; i < s.unit_count && i < max_units; ++i) {
            const Status::Unit& u = s.units[i];
            char name[unit_name_size + 1] = {};
            std::memcpy(name, u.name, unit_name_size);
            if (const Texture* t = unit(name))
                texture_quad(t, u.x * 8.f, u.y * 8.f, u.width * 8.f, u.height * 8.f, us[u.rotation & 3], vs[u.rotation & 3]);
        }
    }

    const float unit_scale = fit.a;
    const auto place_icon = [&](float x, float z, float& px, float& py) {
        float u, v;
        to_map(x, z, u, v);
        place_map.apply(u, v, px, py);
    };
    const float label_alpha = zoom < start ? std::clamp(1 - (start - zoom) / (start - zoom_min), 0.f, 1.f) : 1.f;
    struct Label {
        float x, y;
        std::uint64_t tag;
    };
    Label labels[max_icons];
    unsigned label_count = 0;
    for (unsigned i = 0; i < s.icon_count && i < max_icons; ++i) {
        const Status::Icon& icon = s.icons[i];
        if (icon.type > map_hole) continue;
        const int index = icons.find(icon_panes[icon.type]);
        if (index < 0) continue;
        float px, py;
        place_icon(icon.x, icon.z, px, py);
        icons.draw(renderer, Affine::translate(px, py) * Affine::scale(unit_scale * icon_scale, unit_scale * icon_scale), text,
                   messages, index);
        if ((icon.type == map_incomplete_cave || icon.type == map_completed_cave) && icon.label)
            labels[label_count++] = {px, py, icon.label};
    }
    // Inactive captain first, so the one in control is on top.
    for (int pass = 0; pass < 2; ++pass) {
        const unsigned who = pass == 0 ? 1 - active : active;
        const Status::Captain& captain = s.captains[who];
        if (!captain.present) continue;
        const int index = icons.find(who == 0 ? "orima" : "luji");
        if (index < 0) continue;
        float px, py;
        place_icon(captain.x, captain.z, px, py);
        // og::newScreen::ObjSMenuMap::setMapIcon: the arrow points along the captain's facing.
        const float turn = s.angle + captain.face * 180.f / 3.14159265f + 45.f;
        icons.draw(renderer,
                   Affine::translate(px, py) * Affine::rotate(turn) * Affine::scale(unit_scale * navi_scale, unit_scale * navi_scale),
                   text, messages, index);
    }
    if (label_alpha > 0 && text.font) {
        const float black_text[4] = {0, 0, 0, 0}, white_text[4] = {1, 1, 1, 1};
        const Material material = Material::black_white(nullptr, black_text, white_text);
        for (unsigned i = 0; i < label_count; ++i) {
            const std::string* name = messages.find(labels[i].tag);
            if (!name) continue;
            TextBox box{30, 0, 600, 40, 24, 24, 0, 24, 2, 2, {255, 255, 255, 255}, {255, 255, 255, 255}};
            const Affine at = Affine::translate(labels[i].x, labels[i].y) * Affine::scale(unit_scale * icon_scale, unit_scale * icon_scale);
            draw_text(renderer, material, text, *name, box, at, std::uint8_t(label_alpha * 255));
        }
    }
    renderer.scissor(false);
    if (const int compass = icons.find("compass"), anchor = map.find("Ncompas"); compass >= 0 && anchor >= 0) {
        float cx, cy;
        (fit * map.global(anchor)).apply(0, 0, cx, cy);
        icons.draw(renderer, Affine::translate(cx, cy) * Affine::rotate(s.angle) * Affine::scale(unit_scale, unit_scale), text,
                   messages, compass);
    }
}

// The stick hints' strip shows the day and the Pokos instead.
void View::Impl::draw_footer(const Status& s) {
    const int day = map.find("ido"), pokos = map.find("zoom");
    if (day >= 0) {
        const std::string* word = messages.find(name_tag("5040_00"));
        Layout::Pane& pane = map.pane(day);
        pane.message = 0;
        pane.text = (word ? *word : std::string("Day")) + " " + std::to_string(s.day);
    }
    if (pokos >= 0) {
        Layout::Pane& pane = map.pane(pokos);
        pane.message = 0;
        pane.text = std::to_string(std::max(s.pokos, 0));
    }
}

void View::Impl::draw_coin(const Affine& fit) {
    const int pokos = map.find("zoom");
    if (pokos < 0 || coin < 0 || !shown(pokos)) return;
    const Layout::Pane& pane = map.pane(pokos);
    const float size = pane.bounds[3] - pane.bounds[1];
    float x, y;
    (fit * map.global(pokos)).apply(pane.bounds[0] - size / 2 - 2, (pane.bounds[1] + pane.bounds[3]) / 2, x, y);
    const float scale = fit.a * size / pause.pane(coin).height;
    pause.draw(renderer, Affine::translate(x, y) * Affine::scale(scale, scale), text, messages, coin);
}

View::View(std::string gamedata) : gamedata_(std::move(gamedata)) {}
View::~View() = default;

void View::touch(bool down, float x, float y) {
    if (!impl_) return;
    std::lock_guard<std::mutex> guard(impl_->touch_lock);
    Touch& t = impl_->touch;
    // Fractions to the 640x480 frame the drag is measured in.
    x *= 640;
    y *= 480;
    if (down && !t.down) {
        t.down = true;
        t.dragging = false;
        t.start_x = t.last_x = x;
        t.start_y = t.last_y = y;
        return;
    }
    if (!t.down) return;
    if (!t.dragging && std::hypot(x - t.start_x, y - t.start_y) > drag_threshold) t.dragging = true;
    if (t.dragging) {
        t.pan_x += x - t.last_x;
        t.pan_y += y - t.last_y;
    }
    t.last_x = x;
    t.last_y = y;
    if (!down) {
        if (!t.dragging) ++t.taps;
        t.down = false;
    }
}

void View::draw(unsigned width, unsigned height, const Status* status) {
    glViewport(0, 0, GLsizei(width), GLsizei(height));
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    if (!status || failed_) return;
    if (!impl_) {
        impl_ = std::make_unique<Impl>();
        if (!impl_->load(gamedata_)) {
            std::printf("Second screen: radar layout not loaded from %s/files/new_screen\n", gamedata_.c_str());
            impl_.reset();
            failed_ = true;
            return;
        }
    }
    Impl& v = *impl_;
    v.renderer.begin(width, height);
    const int size = v.map.find("Nsize");
    if (size < 0) return;
    const Affine size_global = v.map.global(size);
    const Layout::Pane& box = v.map.pane(size);
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < 4; ++i) {
        float x, y;
        size_global.apply(box.bounds[i % 2 ? 2 : 0], box.bounds[i / 2 ? 3 : 1], x, y);
        x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
    }
    const float scale = std::min(float(width) / (x1 - x0), float(height) / (y1 - y0));
    const Affine fit = Affine::translate((float(width) - (x1 - x0) * scale) / 2 - x0 * scale,
                                         (float(height) - (y1 - y0) * scale) / 2 - y0 * scale) *
                       Affine::scale(scale, scale);
    v.counters(*status);
    v.draw_footer(*status);
    // The digits are drawn after the layout, from their own panes.
    static const Counter counters[] = {{"or_", 6}, {"oy_", 6}, {"ob_", 6}, {"uw_", 6}, {"ubk", 6}, {"tr_", 3},
                                       {"ty_", 3}, {"tb_", 3}, {"tw_", 3}, {"tbk", 3}, {"fre", 3}};
    char tag[8];
    std::vector<int> hidden;
    for (const Counter& c : counters)
        for (const char suffix : {'r', 'c', 'l'}) {
            std::snprintf(tag, sizeof tag, "%s%c", c.prefix, suffix);
            const int index = v.map.find(tag);
            if (index >= 0 && v.map.pane(index).visible) {
                v.map.pane(index).visible = false;
                hidden.push_back(index);
            }
        }
    v.map.draw(v.renderer, fit, v.text, v.messages);
    for (const int index : hidden) v.map.pane(index).visible = true;
    v.draw_map(fit, width, height, *status);
    v.draw_coin(fit);
    const int values[] = {status->onion[0], status->onion[1],  status->onion[2],  status->ship[0],
                          status->ship[1],  status->leader[0], status->leader[1], status->leader[2],
                          status->leader[3], status->leader[4], status->free};
    for (std::size_t i = 0; i < sizeof counters / sizeof counters[0]; ++i) v.draw_counter(fit, counters[i], values[i]);
}
}
