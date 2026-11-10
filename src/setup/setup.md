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

File names under `files/` are FST names with every byte outside printable
ASCII, each of `"*:<>?\|%`, and a final `.` or space written as `%XX`
(uppercase hex). The names are then ASCII, valid on FAT, exFAT and APFS, and
map back uniquely. On the USA disc this affects 14 developer files with
Shift-JIS names: 10 under `user/` and four `gameConfig.ini` variants at the
root. `host_name()` and `FileTable::host_path()` in `fst.hpp` define the
mapping; the runtime uses them to open a file by its FST entry.

GAMEFILES_DIR must hold exactly one `.rvz`, `.wia`, `.iso` or `.gcm` image.
NKit, CISO, GCZ, WBFS and TGC images are named in the error. An error for a
missing image names the folder and one file in it. Searching muOS's other card
is the launcher script's job.

WIA and RVZ follow Dolphin's `docs/WiaAndRvz.md`. A GameCube image has no
partitions: everything after the 0x80-byte header copy is raw data, and the
first raw entry starts at 0x80 and is rounded down to 0x8000. The header and
disc-description SHA-1s are checked and `wia_file_size` must equal the file
size, so an incomplete copy fails at once. Groups are stored, Zstandard frames
(RVZ) or empty (zeros); RVZ packing regenerates padding from its seed and the
disc offset modulo 0x8000. WIA images compressed with bzip2, LZMA or PURGE are
rejected. ISO and GCM are read as they are; a trimmed copy works when every file
lies inside it.

Before anything is written, setup checks the GameCube magic at 0x1C (a Wii
disc is named), the ID `GPVE01`, disc 0 and revision 0, and the `main.dol`
SHA-1 against the pinned decomp's `config/GPVE01/build.sha1`, which CMake reads
at configure time. It also checks the FST structure, case-insensitive sibling
collisions after escaping, that every span lies inside the image, and free
space. With a manifest (`tools/assets/GPVE01-gamedata.sha1`, SHA-1 per gamedata
path), each file must match as it is written and the manifest must list nothing
else.

Output goes to `PORT_DIR/.setup-work`, is synced, then renamed over `gamedata`.
A failed run removes `.setup-work` and keeps the previous `gamedata`. Progress
and errors are single stdout lines (`ERROR: ...`, exit status 1), as PortMaster's
patcher shows them. Zstandard decoding uses the pinned `third_party/zstd`
(v1.5.6, BSD-3-Clause) decompressor, linked statically.

`pikmin2_setup_tests` covers SHA-1 vectors, generator skipping, exact Zstandard
bounds, host names, the image search, and one synthetic disc as RVZ (32 KiB
chunks, two raw entries, packed padding, empty groups), Zstandard RVZ (mixed
stored and compressed groups), WIA and ISO: files crossing groups, empty files
and folders, wrong ID, disc and revision, a Wii disc, an unknown `main.dol`, a
short image, damaged and incomplete headers, unsafe and colliding names, a
Shift-JIS name, manifest mismatches, and install, replace and failure cleanup.

The USA RVZ (Zstandard off, 128 KiB chunks) decodes to the Redump ISO SHA-1
`63a68c656d654388e096d27a768e85823dcf3327`. Extraction gives 2,768 files
(958 MiB) plus the five system files; `main.dol` matches the decomp, 27 files
match an independent reader byte for byte, and the RVZ and the decoded ISO give
identical trees.
