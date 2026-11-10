// Pikmin 2 executable: SDL window and OpenGL ES context, Starlet's renderer on
// the GPU thread, controller sampling on this thread, and the game's main() on
// the guest CPU.
#include "application/host_app.hpp"
#include "application/profiler.hpp"
#include "game/game_heap.hpp"
#include "graphics/gx_bridge.hpp"
#include "platform/audio_ai.hpp"
#include "platform/card.hpp"
#include "platform/crash_report.hpp"
#include "platform/dvd.hpp"
#include "platform/guest_cpu.hpp"
#include "platform/os_core.hpp"
#include "platform/pad.hpp"
#include "platform/sdl_audio_output.hpp"
#include "platform/video.hpp"
#include "platform/thread_name.hpp"

#include "starlet/gx/gles/renderer.hpp"

#include <GLES3/gl31.h>
#include <SDL.h>

#include <dlfcn.h>
#include <execinfo.h>
#include <link.h>
#include <ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

extern const char pikmin2_port_version[];

namespace {

// A fatal signal logs where it happened as offsets into each module and the function
// names the package's symbol table gives, with the executable's build ID, so a player's
// log.txt names the failure and maps onto the unstripped build.
char build_id[41];

using p2::platform::report_hex;
using p2::platform::report_text;

void report_frame(const char* label, std::uintptr_t address) { p2::platform::report_frames(label, &address, 1); }

std::atomic<bool> reporting{false};

void fatal_signal(int signal, siginfo_t* info, void* context) {
    // One report: a thread that faults while another reports waits for the process to end.
    if (reporting.exchange(true))
        for (;;) pause();
    const char number[] = {char('0' + signal / 10 % 10), char('0' + signal % 10), 0};
    report_text("pikmin2: fatal signal ");
    report_text(number[0] == '0' ? number + 1 : number);
    report_text(" at 0x");
    report_hex(reinterpret_cast<std::uintptr_t>(info->si_addr));
    report_text(", build ");
    report_text(build_id);
    report_text("\n");
#if defined(__aarch64__)
    const auto& registers = static_cast<ucontext_t*>(context)->uc_mcontext;
    // brk #0x550b is -fsanitize-trap=return: decompiled code with no return statement.
    if (signal == SIGTRAP && *reinterpret_cast<const std::uint32_t*>(registers.pc) == 0xd42aa160u)
        report_text("  a decompiled function ended without returning its value\n");
    report_frame("  pc ", registers.pc);
    report_frame("  lr ", registers.regs[30]);
#else
    (void)context;
#endif
    void* frames[48];
    const int count = backtrace(frames, 48);
    std::uintptr_t addresses[48];
    for (int i = 0; i < count; ++i) addresses[i] = reinterpret_cast<std::uintptr_t>(frames[i]);
    p2::platform::report_frames("  at ", addresses, std::size_t(count));
    p2::platform::report_game_messages();
    // The default action, so the launcher still sees the signal.
    std::signal(signal, SIG_DFL);
    raise(signal);
}

__attribute__((constructor(101))) void report_fatal_signals() {
    dl_iterate_phdr([](dl_phdr_info* module, std::size_t, void*) {
        for (int i = 0; i < module->dlpi_phnum; ++i) {
            const auto& header = module->dlpi_phdr[i];
            if (header.p_type != PT_NOTE) continue;
            auto* note = reinterpret_cast<const unsigned char*>(module->dlpi_addr + header.p_vaddr);
            const auto* end = note + header.p_memsz;
            while (note + sizeof(ElfW(Nhdr)) <= end) {
                const auto* entry = reinterpret_cast<const ElfW(Nhdr)*>(note);
                const auto* desc = note + sizeof(*entry) + ((entry->n_namesz + 3) & ~3u);
                if (entry->n_type == NT_GNU_BUILD_ID && entry->n_namesz == 4 && !std::memcmp(note + sizeof(*entry), "GNU", 4))
                    for (unsigned j = 0; j < entry->n_descsz && j < 20; ++j) std::snprintf(build_id + 2 * j, 3, "%02x", desc[j]);
                note = desc + ((entry->n_descsz + 3) & ~3u);
            }
        }
        return 1;  // The executable comes first.
    }, nullptr);
    void* warm[1];
    backtrace(warm, 1);  // Loads the unwinder now rather than inside the handler.
    static char alternate[65536];
    stack_t stack{};
    stack.ss_sp = alternate;
    stack.ss_size = sizeof(alternate);
    sigaltstack(&stack, nullptr);
    struct sigaction action{};
    action.sa_sigaction = fatal_signal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int signal : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE, SIGABRT}) sigaction(signal, &action, nullptr);
}

struct Display {
    SDL_Window* window = nullptr;
    SDL_GLContext gl = nullptr;
    Display() {
        if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMECONTROLLER)) throw std::runtime_error(SDL_GetError());
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
        // Created at the desktop's size: without a window manager (an X11 session with none)
        // a fullscreen-desktop window keeps its creation size, and 0x0 becomes 1x1.
        SDL_DisplayMode desktop{};
        if (SDL_GetDesktopDisplayMode(0, &desktop) != 0) desktop.w = desktop.h = 0;
        window = SDL_CreateWindow("Pikmin 2", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, desktop.w, desktop.h,
                                  SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN_DESKTOP);
        if (window) gl = SDL_GL_CreateContext(window);
        if (!gl) throw std::runtime_error(SDL_GetError());
        // SDL's default of 0 flips mid-scanout on KMS, so a frame shows torn across a line.
        if (SDL_GL_SetSwapInterval(1) != 0) std::printf("Display: no vsync (%s)\n", SDL_GetError());
    }
};

std::atomic<int> drawable_width{0}, drawable_height{0};

// Development captures: P2_CAPTURE_FRAMES lists swap numbers whose presented
// image is written as P2_CAPTURE_DIR/pikmin2-frame-N.ppm.
class Captures {
public:
    Captures() {
        const char* frames = std::getenv("P2_CAPTURE_FRAMES");
        const char* dir = std::getenv("P2_CAPTURE_DIR");
        directory_ = dir ? dir : "/tmp";
        for (const char* p = frames; p && *p;) {
            char* end = nullptr;
            const unsigned long n = std::strtoul(p, &end, 10);
            if (end == p) break;
            if (count_ < sizeof frames_ / sizeof frames_[0]) frames_[count_++] = n;
            p = *end ? end + 1 : end;
        }
    }
    // Submission thread, context current, before the swap.
    void before_swap() {
        ++swaps_;
        for (unsigned i = 0; i < count_; ++i)
            if (frames_[i] == swaps_) write(swaps_);
    }

private:
    void write(unsigned long frame) {
        const int w = drawable_width, h = drawable_height;
        std::string pixels(std::size_t(w) * h * 4, '\0');
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, &pixels[0]);
        const std::string path = directory_ + "/pikmin2-frame-" + std::to_string(frame) + ".ppm";
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fprintf(f, "P6\n%d %d\n255\n", w, h);
            for (int y = h - 1; y >= 0; --y)
                for (int x = 0; x < w; ++x) std::fwrite(&pixels[(std::size_t(y) * w + x) * 4], 1, 3, f);
            std::fclose(f);
            std::printf("capture: frame %lu -> %s\n", frame, path.c_str());
        }
    }
    std::string directory_;
    unsigned long frames_[16] = {};
    unsigned count_ = 0;
    unsigned long swaps_ = 0;
};

// GameCube controller from the handheld's pad. Face buttons follow the printed
// Nintendo layout (A right, B below, X above, Y left); SDL names them by the
// Xbox positions, so label A reads SDL B, label B SDL A, label X SDL Y, label Y SDL X.
class Controller {
public:
    // Development: P2_PRESS="seconds:INPUT[:milliseconds],..." holds each input at
    // that time since start, for 150 ms unless given. Inputs: A B X Y Z L R START
    // UP DOWN LEFT RIGHT (D-pad), STICK_UP/DOWN/LEFT/RIGHT and C_UP/DOWN/LEFT/RIGHT
    // (full deflection).
    Controller() {
        start_ = SDL_GetTicks();
        const char* script = std::getenv("P2_PRESS");
        for (const char* p = script; p && *p;) {
            char* end = nullptr;
            const double seconds = std::strtod(p, &end);
            if (end == p || *end != ':') break;
            p = end + 1;
            const char* name_end = p;
            while (*name_end && *name_end != ',' && *name_end != ':') ++name_end;
            const std::string name(p, name_end);
            Uint32 hold = 150;
            if (*name_end == ':') {
                hold = Uint32(std::strtoul(name_end + 1, &end, 10));
                name_end = end;
            }
            static const struct { const char* name; std::uint16_t bits; std::int8_t sx, sy, cx, cy; } names[] = {
                {"A", 0x0100}, {"B", 0x0200}, {"X", 0x0400}, {"Y", 0x0800}, {"START", 0x1000}, {"Z", 0x0010},
                {"R", 0x0020}, {"L", 0x0040}, {"UP", 0x0008}, {"DOWN", 0x0004}, {"LEFT", 0x0001}, {"RIGHT", 0x0002},
                {"STICK_UP", 0, 0, 72}, {"STICK_DOWN", 0, 0, -72}, {"STICK_LEFT", 0, -72, 0}, {"STICK_RIGHT", 0, 72, 0},
                {"C_UP", 0, 0, 0, 0, 59}, {"C_DOWN", 0, 0, 0, 0, -59}, {"C_LEFT", 0, 0, 0, -59, 0}, {"C_RIGHT", 0, 0, 0, 59, 0}};
            for (const auto& n : names)
                if (name == n.name) script_.push_back({Uint32(seconds * 1000), hold, n.bits, n.sx, n.sy, n.cx, n.cy});
            while (*name_end && *name_end != ',') ++name_end;
            p = *name_end ? name_end + 1 : name_end;
        }
        if (std::getenv("P2_PAD_TRACE"))
            std::printf("controller: %zu scripted presses\n", script_.size());
        attach_virtual_pad();
    }
    void sample() {
        if (pad_ && !SDL_GameControllerGetAttached(pad_)) {
            SDL_GameControllerClose(pad_);
            pad_ = nullptr;
        }
        if (!pad_) {
            for (int i = 0; i < SDL_NumJoysticks() && !pad_; ++i)
                if (SDL_IsGameController(i)) pad_ = SDL_GameControllerOpen(i);
            if (pad_) {
                char* mapping = SDL_GameControllerMapping(pad_);
                std::printf("Controller: %s\n", mapping ? mapping : SDL_GameControllerName(pad_));
                SDL_free(mapping);
                reported_missing_ = false;
            } else if (!reported_missing_) {
                // GUID and name of each, for an SDL_GAMECONTROLLERCONFIG line. Mappings carry
                // GUIDs without their CRC field (bytes 2 and 3).
                std::string unmapped;
                for (int i = 0; i < SDL_NumJoysticks(); ++i) {
                    SDL_JoystickGUID id = SDL_JoystickGetDeviceGUID(i);
                    id.data[2] = id.data[3] = 0;
                    char guid[33];
                    SDL_JoystickGetGUIDString(id, guid, sizeof guid);
                    const char* name = SDL_JoystickNameForIndex(i);
                    unmapped += std::string(i ? ", " : ": ") + guid + " " + (name ? name : "unnamed");
                }
                std::printf("Controller: none of %d joysticks has an SDL mapping%s\n", SDL_NumJoysticks(), unmapped.c_str());
                reported_missing_ = true;
            }
            std::fflush(stdout);
        }
        drive_virtual_pad();
        p2::platform::PadState state;
        if (pad_) {
            state.connected = true;
            const struct { SDL_GameControllerButton input; std::uint16_t output; } buttons[] = {
                {SDL_CONTROLLER_BUTTON_B, 0x0100},            // A
                {SDL_CONTROLLER_BUTTON_A, 0x0200},            // B
                {SDL_CONTROLLER_BUTTON_Y, 0x0400},            // X
                {SDL_CONTROLLER_BUTTON_X, 0x0800},            // Y
                {SDL_CONTROLLER_BUTTON_START, 0x1000},        // Start
                {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 0x0001},
                {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 0x0002},
                {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 0x0004},
                {SDL_CONTROLLER_BUTTON_DPAD_UP, 0x0008},
                {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 0x0040},  // L
                {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 0x0020}, // R
            };
            for (const auto& b : buttons)
                if (SDL_GameControllerGetButton(pad_, b.input)) state.buttons |= b.output;
            if (trigger(SDL_CONTROLLER_AXIS_TRIGGERLEFT) || trigger(SDL_CONTROLLER_AXIS_TRIGGERRIGHT)) state.buttons |= 0x0010;  // Z
            state.trigger_left = (state.buttons & 0x0040) ? 255 : 0;
            state.trigger_right = (state.buttons & 0x0020) ? 255 : 0;
            stick(SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY, 72, state.stick_x, state.stick_y);
            stick(SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY, 59, state.substick_x, state.substick_y);
        }
        const Uint32 now = SDL_GetTicks() - start_;
        static const bool trace = std::getenv("P2_PAD_TRACE") != nullptr;
        if (trace && now / 10000 != heartbeat_) {
            heartbeat_ = now / 10000;
            std::printf("controller: %u ms sampled\n", now);
            std::fflush(stdout);
        }
        for (const Press& press : script_)
            if (now >= press.at && now < press.at + press.hold) {
                state.connected = true;
                state.buttons |= press.buttons;
                if (press.stick_x || press.stick_y) {
                    state.stick_x = press.stick_x;
                    state.stick_y = press.stick_y;
                }
                if (press.c_x || press.c_y) {
                    state.substick_x = press.c_x;
                    state.substick_y = press.c_y;
                }
            }
        p2::platform::publish_pad(0, state);
        for (unsigned channel = 1; channel < 4; ++channel) p2::platform::publish_pad(channel, {});
    }

private:
    // Development: P2_VIRTUAL_PAD attaches an SDL virtual joystick laid out like the
    // handhelds' (16 buttons, 4 axes, 1 hat) of generic type, so SDL gives it no mapping of
    // its own: only an SDL_GAMECONTROLLERCONFIG line for its GUID (logged when missing)
    // makes it a controller, as on a device. P2_VIRTUAL_PRESS="seconds:INPUT[:milliseconds],..."
    // holds its raw inputs, 150 ms unless given: bN (button N), hN.M (hat N at value M),
    // aN+ and aN- (axis N at full deflection).
    void attach_virtual_pad() {
        if (!std::getenv("P2_VIRTUAL_PAD")) return;
        // SDL 2.0.14 API; the build's SDL headers are older, the devices' libraries newer.
        using Attach = int (*)(SDL_JoystickType, int, int, int);
        const auto attach = reinterpret_cast<Attach>(dlsym(RTLD_DEFAULT, "SDL_JoystickAttachVirtual"));
        set_button_ = reinterpret_cast<SetValue>(dlsym(RTLD_DEFAULT, "SDL_JoystickSetVirtualButton"));
        set_axis_ = reinterpret_cast<SetValue>(dlsym(RTLD_DEFAULT, "SDL_JoystickSetVirtualAxis"));
        set_hat_ = reinterpret_cast<SetValue>(dlsym(RTLD_DEFAULT, "SDL_JoystickSetVirtualHat"));
        if (!attach || !set_button_ || !set_axis_ || !set_hat_) {
            std::printf("Virtual pad: this SDL has no virtual joysticks\n");
            return;
        }
        const int index = attach(SDL_JOYSTICK_TYPE_UNKNOWN, 4, 16, 1);
        virtual_ = index >= 0 ? SDL_JoystickOpen(index) : nullptr;
        if (!virtual_) {
            std::printf("Virtual pad: %s\n", SDL_GetError());
            return;
        }
        const char* script = std::getenv("P2_VIRTUAL_PRESS");
        for (const char* p = script; p && *p;) {
            char* end = nullptr;
            const double seconds = std::strtod(p, &end);
            if (end == p || *end != ':') break;
            p = end + 1;
            RawPress press{Uint32(seconds * 1000), 150, *p, 0, 0};
            if (*p) ++p;
            press.index = int(std::strtol(p, &end, 10));
            p = end;
            if (press.kind == 'h' && *p == '.') press.value = int(std::strtol(p + 1, &end, 10)), p = end;
            if (press.kind == 'a') press.value = *p == '-' ? -32768 : 32767, p += (*p == '+' || *p == '-');
            if (*p == ':') press.hold = Uint32(std::strtoul(p + 1, &end, 10)), p = end;
            if (press.kind == 'b' || press.kind == 'h' || press.kind == 'a') raw_.push_back(press);
            while (*p && *p != ',') ++p;
            if (*p) ++p;
        }
        std::printf("Virtual pad: %zu raw presses\n", raw_.size());
    }
    void drive_virtual_pad() {
        if (!virtual_) return;
        const Uint32 now = SDL_GetTicks() - start_;
        bool buttons[16] = {};
        Sint16 axes[4] = {};
        Uint8 hat = SDL_HAT_CENTERED;
        for (const RawPress& press : raw_) {
            if (now < press.at || now >= press.at + press.hold) continue;
            if (press.kind == 'b' && press.index < 16) buttons[press.index] = true;
            if (press.kind == 'a' && press.index < 4) axes[press.index] = Sint16(press.value);
            if (press.kind == 'h' && press.index == 0) hat = Uint8(press.value);
        }
        for (int i = 0; i < 16; ++i) set_button_(virtual_, i, buttons[i]);
        for (int i = 0; i < 4; ++i) set_axis_(virtual_, i, axes[i]);
        set_hat_(virtual_, 0, hat);
    }
    using SetValue = int (*)(SDL_Joystick*, int, int);
    struct RawPress {
        Uint32 at, hold;
        char kind;
        int index, value;
    };
    SDL_Joystick* virtual_ = nullptr;
    SetValue set_button_ = nullptr, set_axis_ = nullptr, set_hat_ = nullptr;
    std::vector<RawPress> raw_;
    bool trigger(SDL_GameControllerAxis axis) { return SDL_GameControllerGetAxis(pad_, axis) > 16000; }
    void stick(SDL_GameControllerAxis ax, SDL_GameControllerAxis ay, int range, std::int8_t& x, std::int8_t& y) {
        constexpr float deadzone = 8000.f;
        float fx = SDL_GameControllerGetAxis(pad_, ax), fy = -float(SDL_GameControllerGetAxis(pad_, ay));
        const float length = std::hypot(fx, fy);
        if (length <= deadzone) {
            x = y = 0;
            return;
        }
        const float scale = std::min(1.f, (length - deadzone) / (32767.f - deadzone)) / length;
        x = static_cast<std::int8_t>(std::lround(fx * scale * range));
        y = static_cast<std::int8_t>(std::lround(fy * scale * range));
    }
    SDL_GameController* pad_ = nullptr;
    bool reported_missing_ = false;
    Uint32 heartbeat_ = 0;
    struct Press {
        Uint32 at, hold;
        std::uint16_t buttons;
        std::int8_t stick_x, stick_y, c_x, c_y;
    };
    std::vector<Press> script_;
    Uint32 start_ = 0;
};

// Development: P2_AUDIO_STATS prints, every 5 s, the DMA blocks finished, those
// the game had not refilled in time (waits) and replayed (repeats), and how often
// the device queue ran dry.
class AudioStats {
public:
    void sample(const p2::platform::SdlAudioOutput& output) {
        if (!enabled_) return;
        const Uint32 now = SDL_GetTicks();
        if (now - last_ < 5000) return;
        last_ = now;
        const auto ai = p2::platform::ai_stats();
        const auto device = output.stats();
        std::printf("audio: %us blocks +%llu waits +%llu repeats +%llu waited %llu ms device empty +%llu\n", now / 1000,
                    (unsigned long long)(ai.completions - ai_.completions), (unsigned long long)(ai.waits - ai_.waits),
                    (unsigned long long)(ai.repeats - ai_.repeats), (unsigned long long)((ai.wait_us - ai_.wait_us) / 1000),
                    (unsigned long long)(device.late - late_));
        std::fflush(stdout);
        ai_ = ai;
        late_ = device.late;
    }

private:
    const bool enabled_ = std::getenv("P2_AUDIO_STATS") != nullptr;
    Uint32 last_ = 0;
    p2::platform::AiStats ai_{};
    std::uint64_t late_ = 0;
};

// The program list shipped beside the executable.
std::string shipped_program_list() {
    char path[4096];
    const auto size = readlink("/proc/self/exe", path, sizeof path - 1);
    if (size <= 0) return {};
    const std::string exe(path, static_cast<std::size_t>(size));
    return exe.substr(0, exe.rfind('/') + 1) + "programs.list";
}

// Builds the listed programs the cache lacks before the game starts, behind a
// progress bar (first launch, new lists, driver updates). A Mali link takes up to
// about a second; beside the running game it stalls the GL thread, the GPU thread
// waiting on it and the game's draw-done waits. Programs missing from every list
// then build in the background while their draws are skipped.
void prepare_programs(starlet::gx::GlesRenderer& renderer, SDL_Window* window) {
    auto s = renderer.program_builder();
    while (s.running && !s.planned) {
        SDL_Delay(10);
        s = renderer.program_builder();
    }
    if (s.running && s.to_build) {
        const Uint32 started = SDL_GetTicks();
        std::printf("Preparing %zu shaders\n", s.to_build);
        std::fflush(stdout);
        int width = 0, height = 0;
        SDL_GL_GetDrawableSize(window, &width, &height);
        const int bar_width = width * 3 / 4, bar_height = std::max(height / 40, 4);
        const int x = (width - bar_width) / 2, y = (height - bar_height) / 2;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, width, height);
        for (; s.running && !s.lists_done; s = renderer.program_builder()) {
            for (SDL_Event event; SDL_PollEvent(&event);)
                if (event.type == SDL_QUIT) {
                    std::printf("Exit requested by the frontend\n");
                    std::fflush(nullptr);
                    std::_Exit(0);
                }
            const int done = static_cast<int>(std::int64_t(bar_width) * s.finished / s.to_build);
            glDisable(GL_SCISSOR_TEST);
            glClearColor(0, 0, 0, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glEnable(GL_SCISSOR_TEST);
            glScissor(x, y, bar_width, bar_height);
            glClearColor(0.25f, 0.25f, 0.25f, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (done > 0) {
                glScissor(x, y, done, bar_height);
                glClearColor(1, 1, 1, 1);
                glClear(GL_COLOR_BUFFER_BIT);
            }
            glDisable(GL_SCISSOR_TEST);
            SDL_GL_SwapWindow(window);
            SDL_Delay(30);
        }
        std::printf("Prepared %zu shaders in %.1f s (%zu failed)\n", s.built, (SDL_GetTicks() - started) / 1000.0, s.failed);
        std::fflush(stdout);
    }
    renderer.build_programs_in_background();
}

// A debugger breakpoint for the end of a timed run (thread backtraces of a hang).
__attribute__((noinline)) void run_time_over() { asm volatile(""); }

std::string argument(int argc, char** argv, int index, const char* fallback) {
    return index < argc ? argv[index] : fallback;
}

}

namespace p2::application {

int run_checked(int argc, char** argv, int (*guest_main)());

int run(int argc, char** argv, int (*guest_main)()) {
    try {
        return run_checked(argc, argv, guest_main);
    } catch (const std::exception& error) {
        // Threads still hold the renderer and the display: report and leave without
        // running their destructors.
        std::fprintf(stderr, "pikmin2: %s\n", error.what());
        std::fflush(nullptr);
        std::_Exit(1);
    }
}

int run_checked(int argc, char** argv, int (*guest_main)()) {
    const std::string gamedata = argument(argc, argv, 1, "gamedata");
    const std::string saves = argument(argc, argv, 2, "saves");
    const std::string shadercache = argument(argc, argv, 3, "shadercache");
    // The arena goes first, before the GPU driver and SDL map anything low.
    p2::platform::initialize_os(0);
    Display display;
    std::printf("GL renderer: %s, %s\n", glGetString(GL_RENDERER), glGetString(GL_VERSION));
    int width = 0, height = 0;
    SDL_GL_GetDrawableSize(display.window, &width, &height);
    drawable_width = width;
    drawable_height = height;
    std::printf("Display: %dx%d\n", width, height);

    starlet::gx::GlesLimits limits;
    limits.efb.height = 448;
    limits.aspect_width = 4;
    limits.aspect_height = 3;
    limits.direct.shading = starlet::gx::DirectShading::fast;
    // 2D screens (2-Player Battle's menus) scissor past their viewport: draw them clipped to
    // the viewport instead of refusing them.
    limits.direct.guard_band = starlet::gx::GuardBand::clip_to_viewport;
    // The pod's treasure collection movie moves its viewport by 47.2 rows; refused, the
    // treasure model would not draw.
    limits.direct.fractional_viewport = starlet::gx::FractionalViewport::round;
    limits.direct.program_cache = shadercache;
    // Programs missing during play (Starlet GlesDirectLimits). On muos_35-h from an empty cache,
    // two normal-priority workers and a GL-thread link after 50 ms, at most every 250 ms, skipped
    // 4.5 times fewer draws than Starlet's defaults with similar long frames.
    limits.direct.unready_link_ms = 50;
    limits.direct.unready_link_interval_ms = 250;
    limits.direct.builder_policy.request_workers = 2;
    limits.direct.builder_policy.normal_priority = true;
    // Development: the P2_ switches below override that policy.
    if (const char* ms = std::getenv("P2_UNREADY_LINK_MS")) limits.direct.unready_link_ms = unsigned(std::atoi(ms));
    if (const char* ms = std::getenv("P2_UNREADY_LINK_INTERVAL_MS")) limits.direct.unready_link_interval_ms = unsigned(std::atoi(ms));
    if (const char* n = std::getenv("P2_REQUEST_WORKERS")) limits.direct.builder_policy.request_workers = unsigned(std::atoi(n));
    if (const char* on = std::getenv("P2_REQUEST_NORMAL_PRIORITY")) limits.direct.builder_policy.normal_priority = on[0] != '0';
    limits.direct.builder_policy.newest_first = std::getenv("P2_REQUEST_NEWEST_FIRST") != nullptr;
    // Development: P2_GEOMETRY_MIN keeps smaller indexed draws resident (instanceable).
    if (const char* n = std::getenv("P2_GEOMETRY_MIN")) limits.direct.geometry_min_vertices = unsigned(std::atoi(n));
    // Recorded draws go to the GL thread every 256 KiB, so it submits while the game still
    // builds the frame; the game's draw-done wait then covers less GL work (Dweevil Nest:
    // late frames halved). Development: P2_SEGMENT_KB sets another size.
    limits.direct.segment_bytes = 256 * 1024;
    if (const char* kb = std::getenv("P2_SEGMENT_KB")) limits.direct.segment_bytes = std::size_t(std::atoi(kb)) * 1024;
    // This device's own list first: what its player has already reached.
    limits.direct.program_lists = {shadercache + "/programs.list", shipped_program_list()};
    starlet::gx::GlesRenderer renderer(limits);
    prepare_programs(renderer, display.window);
    static Captures captures;
    renderer.set_swap([&display] {
        captures.before_swap();
        SDL_GL_SwapWindow(display.window);
        profile_frame();
    });
    SDL_GL_MakeCurrent(display.window, nullptr);

    p2::graphics::GpuSetup gpu;
    gpu.renderer = &renderer;
    gpu.efb_height = limits.efb.height;
    // Development: P2_INLINE_GL runs GL on the GPU thread itself instead of a submission thread.
    static const bool inline_gl = std::getenv("P2_INLINE_GL") != nullptr;
    gpu.start = [&] {
        if (inline_gl) {
            SDL_GL_MakeCurrent(display.window, display.gl);
            renderer.adopt_thread();
            return;
        }
        renderer.adopt_thread();
        renderer.start_submission([] {},
                                  [&display] {
                                      p2::platform::name_thread("p2-gl");
                                      SDL_GL_MakeCurrent(display.window, display.gl);
                                  },
                                  [&display] { SDL_GL_MakeCurrent(display.window, nullptr); });
    };
    gpu.stop = [&renderer] {
        if (!inline_gl) renderer.stop_submission();
    };
    gpu.drawable_size = [](int& w, int& h) {
        w = drawable_width;
        h = drawable_height;
    };
    p2::graphics::start_gpu(gpu);

    // MEM1: 24 MiB on the console. Native objects are larger, so the arena takes
    // what lies between the executable and the GX's 64 MiB limit.
    p2::game::install_game_heap();
    p2::platform::initialize_dvd(gamedata);
    p2::platform::initialize_card(saves);
    p2::platform::set_video_presenter(p2::graphics::present);
    static p2::platform::SdlAudioOutput audio;
    p2::platform::set_audio_output(&audio);

    start_profiler();
    AudioStats audio_stats;
    Controller controller;
    controller.sample();
    std::atomic<bool> game_returned{false};
    std::thread guest([&] {
        p2::platform::name_thread("p2-guest-main");
        p2::platform::run_main_thread(guest_main);
        game_returned = true;
    });
    guest.detach();
    // Development: P2_RUN_SECONDS ends a timed run as the frontend would.
    const char* run_seconds = std::getenv("P2_RUN_SECONDS");
    const Uint32 deadline = run_seconds ? SDL_GetTicks() + Uint32(std::atoi(run_seconds)) * 1000 : 0;
    // The session's shader misses, for tester logs: draws skipped while their program built,
    // and programs the GL thread linked itself (each a hitch of that link's length).
    auto summarize = [&renderer] {
        const auto s = renderer.stats().direct;
        std::printf("Shaders during play: %llu draws skipped while building, %llu linked on the GL thread (longest %llu ms)\n",
                    (unsigned long long)s.unready_draws, (unsigned long long)s.fallback_links,
                    (unsigned long long)s.fallback_link_max_ms);
    };
    while (!game_returned) {
        if (deadline && SDL_TICKS_PASSED(SDL_GetTicks(), deadline)) {
            std::printf("Run time over\n");
            summarize();
            run_time_over();
            write_profile();
            std::fflush(nullptr);
            std::_Exit(0);
        }
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                std::printf("Exit requested by the frontend\n");
                summarize();
                write_profile();
                std::fflush(nullptr);
                std::_Exit(0);
            }
        }
        controller.sample();
        audio_stats.sample(audio);
        SDL_Delay(4);
    }
    std::printf("The game's main() returned\n");
    return 0;
}

const char* build_id() { return ::build_id; }

}
