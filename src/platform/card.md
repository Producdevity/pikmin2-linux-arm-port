# Memory card

`card.cpp` implements the SDK's CARD API (`include/Dolphin/card.h`) and replaces
the decompilation's `src/Dolphin/card`. `initialize_card(saves_dir)` inserts the
cards before the game starts.

## Slots

- Slot A: the folder `<saves_dir>/card_a`, created if missing. Without a usable
  folder slot A is empty and the game plays without saving.
- Slot B: empty. Every request returns `CARD_RESULT_NOCARD`.

The card is a Memory Card 251: 16 Mbit, 8 KiB sectors, 251 user blocks and 127
directory entries. Free blocks and entries are what the GCI files leave.

## Folder

- `*.gci`: one file per card file, the card's 64-byte big-endian directory
  entry followed by the file's 8 KiB blocks. This is Dolphin's GCI folder format:
  copy the files to and from Dolphin's `GC/USA/Card A` folder. New files are
  named `<maker>-<game>-<file name>.gci`, as Dolphin names them, for example
  `01-GPVE-Pikmin2_SaveData.gci`.
- `card_state.txt`: the card ID, `serial <16 hex digits>` and `encoding <0|1>`
  (0 ANSI, 1 Shift JIS). A mount writes a new ID with a new serial number when
  the file is missing or damaged.

The first block number in a GCI header is the card's own; a mount assigns new
ones in file name order and ignores the stored value. A mount skips, with one
log line each, files with a wrong size, a second copy of a file, and files that
do not fit in 127 entries or 251 blocks.

## Writes

`CARDCreate`, `CARDWrite` and `CARDSetStatus` write the whole GCI file to
`<name>.gci.tmp`, sync it, rename it over `<name>.gci` and sync the folder. A
power cut leaves the old file or the new one. A failed write returns
`CARD_RESULT_IOERROR` and leaves the file and the card unchanged.

## Format

`CARDFormat` empties the card, as the SDK erases all of it: every `*.gci` file in
the folder moves to `card_a/formatted-<date>-<time>/`, and the card gets a new
ID. Moving the files back restores them. The game formats only after the
player confirms its prompt for a card that mounts as `CARD_RESULT_BROKEN` or
`CARD_RESULT_ENCODING`; here that is a card whose ID says Shift JIS.

## Results and timing

Results and argument checks are the SDK's. A request with invalid arguments
returns the SDK's error and logs one line naming the request. The game opens
only its own files; other games' files count toward the free space, and
`CARDGetStatus` reads them when their public attribute is set.

Requests that move data (mount, check, format, create, read, write, set status)
run in order on one service thread and complete as interrupts; asynchronous
callbacks run on the interrupt thread. The synchronous calls sleep the calling
guest thread until then, as on the console, so the game's card thread waits and
the main thread keeps running. The other calls return at once. The mount reads
the whole card into memory; reads come from memory.
