# Memory card

`card.cpp` implements the SDK's CARD API (`include/Dolphin/card.h`) on Starlet's
memory card (`starlet::card`, Starlet's `src/card/card.md`) and replaces the
decompilation's `src/Dolphin/card`. `initialize_card(saves_dir)` names the saves
folder before the game starts; `CARDInit` inserts the cards.

## Slots

- Slot A: Dolphin's GCI folder for the boot disc's region,
  `<saves_dir>/USA/Card A` for GPVE01, created if missing. The card is a Memory
  Card 251 and always formatted. Without a usable folder slot A is empty and the
  game plays without saving.
- Slot B: empty. Every request returns `CARD_RESULT_NOCARD`.

Earlier releases kept slot A in `<saves_dir>/card_a` with a `card_state.txt`; the
first launch moves that folder to the new place and drops the old state file.
The folder's format (GCI files, `card.txt`, atomic writes, `removed-` and
`formatted-` folders) is Starlet's.

## Results and timing

Results and argument checks are the SDK's, from `starlet::card::Card`. A request
with invalid arguments returns `CARD_RESULT_FATAL_ERROR` and logs one line naming
it. The game opens only its own files; other games' files count toward the free
space, and `CARDGetStatus` reads them when their public attribute is set.

The control-block rules are the SDK's: a slot that is not mounted returns
`CARD_RESULT_NOCARD`, one with a request in flight `CARD_RESULT_BUSY`.
Requests that move data (mount, check, format, create, read, write, set status)
run in order on one service thread (`p2-card`) and complete as interrupts;
asynchronous callbacks run on the interrupt thread. The synchronous calls sleep
the calling guest thread until then, as on the console, so the game's card thread
waits and the main thread keeps running. Guest memory is read when a request is
made and written when it completes. A failed mount leaves the slot; a failed
write returns `CARD_RESULT_IOERROR` and leaves the file and the card unchanged.

On SIGTERM the exit path waits up to 400 ms for requests already made to reach
the folder (`finish_card_writes`).

## Format

The game formats only after the player confirms its prompt, which it shows for a
card that mounts as `CARD_RESULT_BROKEN` or `CARD_RESULT_ENCODING`. Starlet's card
is never broken; a card whose `card.txt` says Shift JIS mounts as
`CARD_RESULT_ENCODING`. Formatting moves every GCI file to
`formatted-<date>-<time>/` in the folder and gives the card a new serial number.
