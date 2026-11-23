#pragma once
#include <cstdint>

// What the second screen shows (src/second_screen/second_screen.md). The game thread publishes
// the pause menu's radar figures once per frame; the screen thread reads them. Every call is
// thread-safe and none allocates, so the game thread may call them.
namespace p2::second_screen {
constexpr unsigned max_icons = 160, max_units = 160, unit_name_size = 32;

// Copied and compared byte for byte: the publisher clears the whole struct before filling it.
struct Status {
    // A radar point (Radar::cRadarType) at world x and z; label is the BMG tag of a cave's name.
    struct Icon {
        std::uint64_t label;
        float x, z;
        std::uint32_t type;
        std::uint32_t reserved;
    };
    // A visited cave unit, in map cells (RandMapDraw draws 8 texels per cell).
    struct Unit {
        char name[unit_name_size];
        std::int16_t x, y, width, height;
        std::uint32_t rotation;
    };
    struct Captain {
        float x, z, face;
        std::uint32_t present;
    };
    // Course: 0 Valley of Repose, 1 Awakening Wood, 2 Perplexing Pool, 3 Wistful Wild.
    std::uint32_t in_cave, course;
    // Bits 0-4: Red, Yellow, Blue, White and Purple Pikmin found.
    std::uint32_t unlocked;
    // 0 Olimar, 1 Louie or the President, else none.
    std::uint32_t active;
    std::uint32_t debt_paid;
    std::int32_t day, pokos;
    // Onion red, yellow, blue; ship white, purple; with the leader red, yellow, blue, white,
    // purple; free in the field.
    std::int32_t onion[3], ship[2], leader[5], free;
    std::uint64_t title;
    // The camera's heading in degrees, as the pause menu turns its map.
    float angle;
    Captain captains[2];
    std::uint32_t icon_count, unit_count;
    Icon icons[max_icons];
    Unit units[max_units];
};

// True while a second screen is open; the game publishes only then.
bool wanted() noexcept;
// The screen registers once it opens; changed runs on whichever thread changes what it shows.
void open(void (*changed)()) noexcept;
void publish(const Status& status) noexcept;
// Copies the status when one is current; false leaves the screen blank.
bool current(Status& status) noexcept;
// Once per presented frame: a status nobody republished for max_age_ns goes away (the game left
// the area or cave: title, file select, world map, day end).
void expire(std::uint64_t max_age_ns) noexcept;
}
