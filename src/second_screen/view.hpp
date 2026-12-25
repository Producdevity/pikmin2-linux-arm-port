#pragma once
#include "platform/second_screen_status.hpp"
#include <memory>
#include <string>

namespace p2::second_screen {
// The pause menu's radar page. draw runs on one thread with a GLES 3 context current; touch may come from any
// thread.
class View {
public:
    // gamedata holds files/new_screen and files/message; nothing is read before the first draw.
    explicit View(std::string gamedata);
    ~View();
    // Draws into the bound framebuffer. Without a status the screen stays black.
    void draw(unsigned width, unsigned height, const Status* status);
    // In screen fractions. Drag pans the map, a tap zooms or recentres it.
    void touch(bool down, float x, float y);

private:
    struct Impl;
    std::string gamedata_;
    std::unique_ptr<Impl> impl_;
    bool failed_ = false;
};
}
