## Notes

Thanks to [projectPiki](https://github.com/projectPiki/pikmin2) and everyone who worked on the Pikmin 2
decompilation (CC0) this port is built on. It runs on [Starlet](https://github.com/Producdevity/starlet)
(GPL-3.0) and reads RVZ images with [Zstandard](https://github.com/facebook/zstd) (BSD).

This is an unofficial fan project, not affiliated with Nintendo. Report problems as a
[GitHub issue](https://github.com/Producdevity/pikmin2-linux-arm-port/issues) and attach `pikmin2/log.txt` and
`pikmin2/setup.log` from the run where it happened.

The port needs OpenGL ES 3.1 and glibc 2.27 or newer.

## Installation

1. Dump your own Pikmin 2 disc (USA, game ID `GPVE01`) as `.rvz`, `.wia`, `.iso` or `.gcm`. Convert other
   formats (NKit, GCZ, CISO, WBFS) first, for example with Dolphin.
2. Install the port, then copy the disc image into `pikmin2/gamefiles/`. Any filename works. The `pikmin2`
   folder is in your ports folder, next to `Pikmin 2.sh`. On muOS it is `ports/pikmin2` at the top of the
   card. With two cards, PortMaster uses the second one.
3. Start Pikmin 2 from the Ports list. The first launch prepares the game files. This takes a few minutes
   and needs about 1.1 GB of free space. You can delete the disc image afterwards.

## Saves

Saves are `.gci` files in `pikmin2/saves/USA/Card A`. Copy the folder to back them up.

To move a save from Dolphin:

1. Pikmin 2 keeps all three save slots in one file. Move the port's own
   `01-GPVE-Pikmin2_SaveData.gci` out of `pikmin2/saves/USA/Card A` first. With two copies, the game only
   uses the first by name, and `log.txt` names the one it skipped.
2. Copy the `.gci` file from Dolphin's `GC/USA/Card A` folder into `pikmin2/saves/USA/Card A`.
3. Start the game.

To move a save to Dolphin, copy the `.gci` file into Dolphin's `GC/USA/Card A` folder.

## Controls

| Button | GameCube control |
|--|--|
| A, B, X, Y | A, B, X, Y (printed labels) |
| L1 / R1 | L / R |
| L2 / R2 | Z |
| Left stick | Control stick |
| Right stick | C stick |
| D-pad | D-pad |
| Start | Start |
| Select + Start | Exit |
| Menu (Guide) | Settings menu and performance overlay |

## Compile

Source and build instructions:
[pikmin2-linux-arm-port](https://github.com/Producdevity/pikmin2-linux-arm-port) (GPL-3.0).
