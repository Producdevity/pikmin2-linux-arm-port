# Game file setup

`pikmin2-setup GAMEFILES_DIR PORT_DIR [MANIFEST]` extracts the user's Pikmin 2 disc image into
`PORT_DIR/gamedata`. Starlet's `starlet::disc` does the disc work
(`third_party/starlet/docs/Discs-and-memory-cards.md`). `src/setup/prepare.cpp` names the supported disc:
GPVE01, disc 0, revision 0, with the `main.dol` SHA-1 from the decompilation's
`config/GPVE01/build.sha1`.

| Path in `gamedata` | Source on the disc |
|--|--|
| `sys/boot.bin` | 0x440 bytes at 0 |
| `sys/bi2.bin` | 0x2000 bytes at 0x440 |
| `sys/apploader.img` | At 0x2440: a 0x20-byte header, then the code and trailer, whose sizes are at 0x14 and 0x18 |
| `sys/fst.bin` | Offset at 0x424, size at 0x428 |
| `sys/main.dol` | Offset at 0x420, up to the end of its last section |
| `files/...` | The FST tree, with unshifted GameCube offsets |
| `.prepared` | `GPVE01 revision 0, setup 1`. When present, setup exits at once |

## Checks

`GAMEFILES_DIR` must hold exactly one `.rvz`, `.wia`, `.iso` or `.gcm` image. Before writing anything, setup
checks the disc ID, disc number and revision, the `main.dol` SHA-1, the FST, that every file lies inside
the image, and the free space.

With a manifest, each file must match its SHA-1 as it is written, and the manifest must list nothing else.
The package ships `tools/assets/GPVE01-gamedata.sha1` as `pikmin2-gamedata.sha1`.

Setup writes to `PORT_DIR/.setup-work`, then renames that folder to `gamedata`. If it fails, it removes
`.setup-work` and keeps the previous `gamedata`.

`pikmin2-prepare` runs setup through PortMaster's patcher, which shows its output line by line. An error is
one line that starts with `ERROR:`, and the exit status is 1.

## File names

Bytes outside printable ASCII, the characters `"*:<>?\|%`, and a final `.` or space are written as `%XX`
(uppercase hex). The names are then valid on FAT, exFAT and APFS and map back to one FST name. On the USA
disc this affects 14 developer files with Shift-JIS names.

The runtime's DVD module uses the same mapping (`FileTable::host_path()`).
