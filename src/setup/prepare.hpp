#pragma once

#include "setup/disc.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace pikmin2::setup {

// Lowercase SHA-1 by path relative to gamedata ("sys/main.dol", "files/...").
using Manifest = std::map<std::string, std::string>;
Manifest parse_manifest(const std::string& text);

// The one .rvz, .wia, .iso or .gcm image in directory. The errors name the
// folder and what is in it, since users only see this message on the device.
std::string find_disc_image(const std::string& directory);

struct SupportedDisc {
    const char* id;
    std::uint8_t disc, revision;
    const char* dol_sha1;
};
// GPVE01 disc 0 revision 0, with the main.dol digest from the pinned decomp.
extern const SupportedDisc pikmin2_usa;

struct PreparedGame {
    std::uint64_t files = 0, bytes = 0;
};
using Progress = std::function<void(std::uint64_t done, std::uint64_t total)>;

// Checks the disc and its main.dol before writing anything, then writes
// work/gamedata/sys/{boot.bin,bi2.bin,apploader.img,fst.bin,main.dol} and
// work/gamedata/files/<FST tree>. work must not exist. With a manifest, every
// written file must match it and it must list nothing else.
PreparedGame extract_game(DiscImage&, const std::string& work, const Manifest*, const Progress&,
                          const SupportedDisc& = pikmin2_usa);

// Extracts into port/.setup-work, marks it prepared, syncs and renames it to
// port/gamedata. A failed run removes its partial output.
PreparedGame install_game(DiscImage&, const std::string& port, const Manifest*, const Progress&,
                          const SupportedDisc& = pikmin2_usa);

// The text of gamedata/.prepared, which the launcher also checks.
std::string prepared_marker(const SupportedDisc& = pikmin2_usa);
bool is_prepared(const std::string& port, const SupportedDisc& = pikmin2_usa);

} // namespace pikmin2::setup
