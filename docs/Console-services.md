# Console services

The game's SDK calls go to Starlet's SDK modules. This port provides the parts that are specific to
Pikmin 2.

| Starlet module | Provides | Starlet docs |
|--|--|--|
| `starlet::os` | Threads, interrupts, time, alarms, cache calls, game memory, routing of `operator new`, crash reports | `OS-and-GX-FIFO.md` |
| `starlet::gx_fifo` | GX write-gather pipe, FIFO, GPU thread, VI retrace | `OS-and-GX-FIFO.md` |
| `starlet::dvd` | The disc's file system over `gamedata/` | `SDK-services.md` |
| `starlet::pad`, `starlet::ar`, `starlet::ai` | Controllers, 16 MiB of ARAM, the audio DMA | `SDK-services.md` |
| `starlet::thp_sdk` | `THPInit`, `THPVideoDecode` and `THPAudioDecode` for the game's THP player | `SDK-services.md` |
| `starlet::card_sdk` | The memory card, slot A in `saves/USA/Card A` | `Discs-and-memory-cards.md` |
| `starlet::dsp` | A model of the game's audio microcode | `DSP-microcode.md` |

The docs are in `third_party/starlet/docs`.

This port's own files:

| File | Provides |
|--|--|
| `src/platform/memory.cpp` | The 52 MiB game arena below 64 MiB, the guest stacks, the boot state for GPVE01 and `OSInitAlloc` |
| `src/platform/audio_dsp.cpp` | The SDK's DSP calls |
| `src/platform/links.cpp` | Serial and Game Boy Advance link calls: a controller in port 1, no Game Boy Advance |
| `src/platform/msl_runtime.cpp` | Metrowerks' `rand()` and `srand()` |
| `src/graphics/gx_port.cpp` | GX calls that write the decompilation's own `__GXData` |
| `src/compat/include/native/` | Starlet's compatibility headers under the names the patches include |

## Audio DSP

JAudio's DSP driver (`src/JSystem/JAudio/dsp/*.c`) uploads the microcode and talks to the DSP through the
SDK's mailbox calls. Starlet picks its model by the hash of the uploaded code (`0x7d3da25c`) and runs it on
the thread that sends the mails.

The structures JAudio shares with the DSP stay in host byte order, and `audio_dsp.cpp` converts each DMA.
The DSP reads big-endian 16-bit words:

- 16-bit fields, samples, tables and the mixed planes are host-order words.
- The 32-bit fields of `JASDsp::TChannel` (`0x068`-`0x077` and `0x10C`-`0x11F`) are two words, high word
  first.
- `JASDsp::Fxline` holds a native pointer to the line's ring buffer. The DSP sees it as a 32-bit physical
  address in words 2 and 3 of a 16-word line.
