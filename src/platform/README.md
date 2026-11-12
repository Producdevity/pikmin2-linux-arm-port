# Console services

The game's SDK calls land in Starlet's SDK-level modules (Starlet's `src/os/os.md`
and the module notes beside it); this port provides what is Pikmin 2's own.

From Starlet:

- `starlet::os`: OS threads, messages, mutexes, conditions, interrupts, time,
  alarms, reports, cache maintenance, reset, game memory, the routing of
  `operator new` to the game's heap, and crash reports.
- `starlet::dvd`: the disc's file system over `gamedata/`, reads completing as
  interrupts from a drive thread.
- `starlet::gx_fifo`: the GX write-gather pipe, FIFO and synchronization on a GPU
  thread with Starlet's renderer, and the VI retrace.
- `starlet::pad`, `starlet::ar`, `starlet::ai`: controller state published by the
  application's input sampling, 16 MiB of ARAM and its DMA, the audio DMA.
- `starlet::card_sdk`: the memory card (Starlet's `src/card/card.md`), slot A in
  `saves/USA/Card A`.

Here:

- `memory`: the game arena (52 MiB of the executable's zero-initialized data below
  the GX's 64 MiB), the guest stack pool and the boot state for GPVE01, handed to
  `starlet::os`; and `OSInitAlloc` as JKRHeap uses it.
- `audio_dsp`, `audio_wave`: the DSP running JAudio's microcode (`audio.md`).
- `thp`: the SDK's THP movie decoder: baseline JPEG video frames into the GX I8
  Y/U/V tiles the player draws, and THP ADPCM audio.
- `links`: the serial and Game Boy Advance link calls (a controller in port 1, no
  Game Boy Advance).
- `msl_runtime`: C library behaviour the game depends on where the host's differs.
- `../graphics/gx_port.cpp`: the GX calls that write through the decompilation's
  own `__GXData`, which `starlet::gx_fifo` leaves to the port.
- `../compat/include/native/`: Starlet's compat headers under the names the
  patches include.
