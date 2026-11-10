// GameCube controller reads from the application's input sampling.
#include "platform/pad.hpp"

#if P2_DEV_TOOLS
#include "dev/dev_hooks.hpp"
#endif

#include "Dolphin/os.h"
#include "Dolphin/pad.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace p2::platform {
namespace {

std::mutex mutex;
PADStatus latest[PAD_CHANMAX];
bool connected[PAD_CHANMAX];

}

void publish_pad(unsigned channel, const PadState& state) {
    if (channel >= PAD_CHANMAX) return;
    std::lock_guard<std::mutex> lock(mutex);
    connected[channel] = state.connected;
    PADStatus& s = latest[channel];
    std::memset(&s, 0, sizeof s);
    if (!state.connected) {
        s.err = PAD_ERR_NO_CONTROLLER;
        return;
    }
    s.button = state.buttons;
    s.stickX = state.stick_x;
    s.stickY = state.stick_y;
    s.substickX = state.substick_x;
    s.substickY = state.substick_y;
    s.triggerLeft = state.trigger_left;
    s.triggerRight = state.trigger_right;
    s.err = PAD_ERR_NONE;
}

}

using namespace p2::platform;

extern "C" {

BOOL PADInit() {
    std::lock_guard<std::mutex> lock(mutex);
    for (auto& s : latest) {
        std::memset(&s, 0, sizeof s);
        s.err = PAD_ERR_NO_CONTROLLER;
    }
    return TRUE;
}

BOOL PADReset(u32) { return TRUE; }
BOOL PADRecalibrate(u32) { return TRUE; }
BOOL PADSync() { return TRUE; }
void PADSetAnalogMode(u32) {}
void PADSetSpec(u32) {}
void PADSetSamplingRate(u32) {}
void PADControlMotor(s32, u32) {}
void PADControlAllMotors(u32*) {}

u32 PADRead(PADStatus* status) {
#if P2_DEV_TOOLS
    p2::dev::on_pad_read();
#endif
    std::lock_guard<std::mutex> lock(mutex);
    u32 motor = 0;
    for (int i = 0; i < PAD_CHANMAX; ++i) {
        status[i] = latest[i];
        if (connected[i]) motor |= PAD_CHAN0_BIT >> i;
    }
    // Development: P2_PAD_TRACE prints each change of controller 1 the game reads.
    static const bool trace = std::getenv("P2_PAD_TRACE") != nullptr;
    static u16 traced_buttons = 0xFFFF;
    static s8 traced_err = 0x7F, traced_stick[4] = {};
    static unsigned long long reads = 0;
    if (trace && ++reads % 600 == 0)
        std::printf("pad: %llu ms %llu reads\n", (unsigned long long)(OSTicksToMilliseconds(OSGetTime())), reads);
    const s8 stick[4] = {status[0].stickX, status[0].stickY, status[0].substickX, status[0].substickY};
    if (trace && (status[0].button != traced_buttons || status[0].err != traced_err || std::memcmp(stick, traced_stick, 4))) {
        traced_buttons = status[0].button;
        traced_err = status[0].err;
        std::memcpy(traced_stick, stick, 4);
        std::printf("pad: %llu ms buttons %04x err %d stick %d %d c %d %d\n", (unsigned long long)(OSTicksToMilliseconds(OSGetTime())),
                    traced_buttons, traced_err, stick[0], stick[1], stick[2], stick[3]);
    }
    return motor;
}

// Sticks and triggers already arrive within the console's calibrated ranges,
// with the dead zone applied by the input sampler.
void PADClamp(PADStatus*) {}
void PADClampCircle(PADStatus*) {}

}
