# Audio

The console's audio hardware, as JAudio drives it: the DSP running the game's microcode
(Starlet's `starlet::dsp`, through `audio_dsp.cpp`), the AI DMA (`starlet::ai`) and the
handheld's output device (`starlet::host::AudioOutput`).

## DSP

JAudio's own DSP driver (`src/JSystem/JAudio/dsp/*.c`) uploads the microcode and talks to
the DSP through the SDK's mailbox calls, which `audio_dsp.cpp` implements. Starlet picks
its model of that microcode by the hash of the uploaded code (`0x7d3da25c`) and runs it
inline on the thread that sends the mails; DSP interrupts reach `__DSPHandler` through
`starlet::os`. The model is checked word for word against the microcode in Dolphin's
DSP LLE (Starlet's `docs/DSP-microcode.md`).

The structures JAudio shares with the DSP stay in host byte order; `audio_dsp.cpp`
converts each DMA. The DSP reads big-endian 16-bit words: 16-bit fields are host words,
and the 32-bit fields of `JASDsp::TChannel` (`0x068`-`0x077`, `0x10C`-`0x11F`) are two
words, high first. `JASDsp::Fxline` holds a native pointer to the line's ring buffer,
which the DSP sees as the 32-bit physical address in words 2 and 3 of a 16-word line.
Samples, tables and the mixed planes are host-order words.

Development: `P2_DSP_RECORD=file` records what the CPU hands the model, for Starlet's
`tools/dsp_replay`; `P2_AUDIO_DSP_STATS=1` logs the model's CPU time every 10 s.

## AI and output

The audio DMA is Starlet's `starlet::ai` (Starlet's `src/ai/ai.md`): a block finishing
latches the programmed one and raises the AI interrupt, an unprogrammed block replays
after 12 ms, selector 0 plays at 32028 Hz and 1 at 48043 Hz, and AIInit opens
Starlet's SDL output in pull mode (5 ms slices on a steady clock). Without a device a
silent clock paces the DMA and `log.txt` says why. System volume, mute and mixer
settings stay as the firmware has them. Development: `P2_AUDIO_STATS` prints the
DMA's blocks, waits and repeats every 5 s; `P2_AUDIO_CAPTURE=path` records what it
plays.

## Build

`cmake/Audio.cmake` builds `pikmin2_audio`; the game links it with
`pikmin2_platform`.
