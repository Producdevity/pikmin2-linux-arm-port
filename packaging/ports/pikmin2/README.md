## Notes

Thanks to [projectPiki](https://github.com/projectPiki/pikmin2) and everyone who
worked on the Pikmin 2 decompilation this port is built on. The game draws through
[Starlet](https://github.com/Producdevity/starlet) (GPL-3.0).

No game data is included. You need your own copy of Pikmin 2.

## Installation

1. Dump your own Pikmin 2 disc (USA, game ID `GPVE01`) on a Wii or GameCube,
   then keep it as RVZ, WIA, ISO or GCM. Other formats (NKit, GCZ, CISO, WBFS)
   need converting first, for example with Dolphin.
2. Install the port, then copy the disc image into `pikmin2/gamefiles/`. The
   `pikmin2` folder sits in your ports folder, next to the `Pikmin 2.sh`
   launcher. On muOS it is `ports/pikmin2` at the top of the card, while the
   launcher is in `ROMS/Ports`, and with two cards PortMaster uses the second
   one. Any filename works.
3. Launch Pikmin 2 from the Ports list. The first launch prepares the game files
   on the device, which takes a few minutes and needs about 1.1 GB of free
   space. You can delete the disc image afterwards.

## Saves

The memory card is the folder `pikmin2/saves/USA/Card A`, laid out like Dolphin's
GCI folder: each save file is one `.gci` file. Back it up by copying the folder.
Saves from earlier versions in `pikmin2/saves/card_a` move there on the first
launch.

To bring a save from Dolphin, copy the `.gci` file from Dolphin's
`GC/USA/Card A` folder (or export it in Tools > Memory Card Manager) into
`pikmin2/saves/USA/Card A` before launching. Pikmin 2 keeps all three save slots
in one file, so remove the port's own `01-GPVE-Pikmin2_SaveData.gci` first: with
two copies the card keeps the first by name and `log.txt` names the one it
skipped. To go back to Dolphin, copy the `.gci` file into its `Card A` folder.

## Troubleshooting

`pikmin2/log.txt` describes the last launch, including the reason when the game
stops; `pikmin2/setup.log` describes the first-launch setup. Include them when
you report a problem.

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
