#pragma once
#include "platform/second_screen_status.hpp"
#include <memory>
#include <string>

namespace p2::second_screen {
// Draws the pause menu's radar page from the disc's own layout, icons, fonts and map art
// (docs/Second-screen.md). draw runs on one thread with a GLES 3 context current; touch may come from
// any thread.
class View {
public:
    // gamedata holds files/new_screen and files/message; nothing is read before the first draw.
    explicit View(std::string gamedata);
    ~View();
    // Draws into the bound framebuffer of width x height; with no status the screen stays black.
    void draw(unsigned width, unsigned height, const Status* status);
    // One finger in screen fractions: drag pans the map, a tap zooms or recentres it.
    void touch(bool down, float x, float y);

private:
    struct Impl;
    std::string gamedata_;
    std::unique_ptr<Impl> impl_;
    bool failed_ = false;
};
}
