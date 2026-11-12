# On-device game preparation

`pikmin2-setup GAMEFILES_DIR PORT_DIR [MANIFEST]` turns the user's own Pikmin 2
(USA) disc image into the runtime's data contract under `PORT_DIR/gamedata`:

| Path | Source on the disc |
|--|--|
| `sys/boot.bin` | 0x440 bytes at 0 |
| `sys/bi2.bin` | 0x2000 bytes at 0x440 |
| `sys/apploader.img` | 0x2440: 0x20-byte header plus the code and trailer sizes at 0x14 and 0x18 |
| `sys/fst.bin` | offset and size at 0x424 and 0x428 |
| `sys/main.dol` | offset at 0x420; ends at its furthest section |
| `files/...` | the FST tree, with unshifted GameCube offsets |
| `.prepared` | `GPVE01 revision 0, setup 1`; when present, setup exits at once |

Starlet's `starlet::disc` (`src/disc/disc.md` in the Starlet tree) does the
disc work: the image search, ISO, WIA and RVZ reading with Zstandard, disc
identification, FST checks, extraction, the free-space check, manifest checks
and the atomic install with its marker. Zstandard is the decoder Starlet links
statically from its pinned `third_party/zstd` (v1.5.6, BSD-3-Clause).

`prepare.cpp` holds what is Pikmin 2's own: `supported_game()` names the game
"Pikmin 2 (USA)" and accepts GPVE01 disc 0 revision 0 with the `main.dol` SHA-1
from the pinned decomp's `config/GPVE01/build.sha1`, which CMake reads at
configure time. `pikmin2_setup.cpp` accepts RVZ, WIA, ISO and GCM images.

File names under `files/` are FST names with every byte outside printable
ASCII, each of `"*:<>?\|%`, and a final `.` or space written as `%XX`
(uppercase hex). The names are then ASCII, valid on FAT, exFAT and APFS, and
map back uniquely. On the USA disc this affects 14 developer files with
Shift-JIS names: 10 under `user/` and four `gameConfig.ini` variants at the
root. Starlet's `host_name()` and `FileTable::host_path()` define the mapping;
the runtime's DVD services (Starlet's `starlet::dvd`) use the same `FileTable`
to open a file by its FST entry.

GAMEFILES_DIR must hold exactly one `.rvz`, `.wia`, `.iso` or `.gcm` image.
NKit, CISO, GCZ, WBFS, WDF and TGC images are named in the error. An error for
a missing image names the folder and one file in it, because users see it on
the device and can't check anything else. `pikmin2-prepare` passes the port's
own `gamefiles` by absolute path, so a missing-image error names the exact
folder. PortMaster requires CFW-agnostic scripts, so it does not search other
cards; on muOS with two cards, PortMaster installs to the second card and the
README says so.

Before anything is written, setup checks the disc header (a GameCube or Wii
magic word), the ID `GPVE01`, disc 0 and revision 0, then the `main.dol`
SHA-1; the errors name what was found ("this is not Pikmin 2 (USA): found
GPVP01 revision 0", "main.dol of GPVE01 revision 0 is not a supported
release"). It also checks the FST structure, case-insensitive sibling
collisions after escaping, that every span lies inside the image, and free
space. With a manifest (`tools/assets/GPVE01-gamedata.sha1`, shipped as
`pikmin2-gamedata.sha1`, SHA-1 per gamedata path), each file must match as it is
written and the manifest must list nothing else.

Output goes to `PORT_DIR/.setup-work`, is synced, then renamed over `gamedata`.
A failed run removes `.setup-work` and keeps the previous `gamedata`. The
marker bytes are what `Pikmin 2.sh` checks, so installed copies stay prepared.
Progress and errors are single stdout lines (`ERROR: ...`, exit status 1), as
PortMaster's patcher shows them.

`pikmin2_setup_tests` covers Pikmin 2's side: the supported disc and its
marker, host names, the image search with Pikmin 2's formats and title, and one
synthetic disc as RVZ (32 and 128 KiB chunks, one and two raw entries, packed
padding, empty groups), WIA and ISO: files crossing groups, empty files and
folders, wrong ID, disc and revision, a Wii disc, an unknown `main.dol`, a short
image, damaged and incomplete headers, unsafe and colliding names, a Shift-JIS
name, manifest mismatches, and install, replace and failure cleanup. Starlet's
`tests/disc`, run in the same `ctest`, covers Zstandard images, hashes, the
padding generator and the FST.

The USA RVZ (Zstandard off, 128 KiB chunks) decodes to the Redump ISO SHA-1
`63a68c656d654388e096d27a768e85823dcf3327`. Extraction gives 2,768 files
(958 MiB) plus the five system files; `main.dol` matches the decomp, 27 files
match an independent reader byte for byte, and the RVZ and the decoded ISO give
identical trees. After setup moved to Starlet, the same RVZ produced the same
file list, SHA-1s and marker as the earlier Pikmin 2-only setup.
