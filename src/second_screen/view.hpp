#pragma once
#include "platform/second_screen_status.hpp"
#include <memory>
#include <string>

namespace p2::second_screen {
// The pause menu's radar page. draw runs on one thread with a GLES 3 context current; touch may come from any
// thread.
class View {
public:
    explicit View(std::string gamedata);
    ~View();
    void draw(unsigned width, unsigned height, const Status* status);
    void touch(bool down, float x, float y);

private:
    struct Impl;
    std::string gamedata_;
    std::unique_ptr<Impl> impl_;
    bool failed_ = false;
};
}
