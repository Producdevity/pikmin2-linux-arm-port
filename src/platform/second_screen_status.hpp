#pragma once
#include <cstdint>

// Published by the game thread and read by the screen thread. Every call is thread-safe and none allocates.
namespace p2::second_screen {
constexpr unsigned max_icons = 160, max_units = 160, unit_name_size = 32;

// Copied and compared byte for byte: the publisher clears the whole struct before filling it.
struct Status {
    // Radar::cRadarType at world x and z. label is the BMG tag of a cave's name.
    struct Icon {
        std::uint64_t label;
        float x, z;
        std::uint32_t type;
        std::uint32_t reserved;
    };
    // A visited cave unit, in map cells of 8 texels (RandMapDraw).
    struct Unit {
        char name[unit_name_size];
        std::int16_t x, y, width, height;
        std::uint32_t rotation;
    };
    struct Captain {
        float x, z, face;
        std::uint32_t present;
    };
    // 0 Valley of Repose, 1 Awakening Wood, 2 Perplexing Pool, 3 Wistful Wild.
    std::uint32_t in_cave, course;
    // Bits 0-4: Red, Yellow, Blue, White and Purple Pikmin found.
    std::uint32_t unlocked;
    // 0 Olimar, 1 Louie or the President, else none.
    std::uint32_t active;
    std::uint32_t debt_paid;
    std::int32_t day, pokos;
    // Onion red, yellow, blue; ship white, purple; with the leader red, yellow, blue, white, purple; free in
    // the field.
    std::int32_t onion[3], ship[2], leader[5], free;
    std::uint64_t title;
    // The camera's heading in degrees.
    float angle;
    Captain captains[2];
    std::uint32_t icon_count, unit_count;
    Icon icons[max_icons];
    Unit units[max_units];
};

// The game publishes only while this is true.
bool wanted() noexcept;
// changed runs on whichever thread changes what the screen shows.
void open(void (*changed)()) noexcept;
void publish(const Status& status) noexcept;
// False leaves the screen blank.
bool current(Status& status) noexcept;
// Once per presented frame: drops a status older than max_age_ns, as after leaving an area.
void expire(std::uint64_t max_age_ns) noexcept;
}
