#pragma once

#include <cstddef>
#include <cstdint>

namespace p2::platform {

// Crash reports for log.txt, which players send without access to the device.
// Every function here is async-signal-safe.

// Writes text to stderr.
void report_text(const char* text);
void report_hex(std::uintptr_t value);

// One line per address: module+offset, and for the executable the function from its
// own symbol table (the package keeps .symtab and strips the debug information).
void report_frames(const char* label, const std::uintptr_t* addresses, std::size_t count);

// The game's OSReport text goes to this ring instead of the log (retail consoles
// discard it); a crash report ends with the last lines, as ASCII.
void keep_game_message(const char* text);
void report_game_messages();

}
