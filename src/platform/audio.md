# Audio

The console's audio hardware, as JAudio drives it: the AI DMA (`audio_ai.cpp`),
the DSP running JAudio's microcode (`audio_dsp.cpp`, decoding in `audio_wave.cpp`)
and the handheld's output device (Starlet's `starlet::host::AudioOutput`). Behaviour comes from
the decompilation's callers (JASDSPInterface, JASDSPChannel, JASChannel,
JASAramStream, JASAiCtrl, JASAudioThread, dsp/*.c) and the user's JAudio2 DSP in
the Galaxy port; the CPU does what the microcode does.

## DSP protocol

`audio_dsp.cpp` replaces JAudio's DSP driver (`src/JSystem/JAudio/dsp/*.c`) and
the SDK's DSP mailbox reads. Commands go through a mailbox: a word count, then
the words; a count of zero means one release word.

| Command | Words | Reply |
|---|---|---|
| Setup `0x81000000 \| voices` | channel blocks, `DSPRES_FILTER`, `DSPADPCM_FILTER`, effect lines | mail `F3558100`, which completes the driver's work entry |
| Frame `0x82 << 24 \| subframes << 16 \| mixer level` | left plane, right plane | none |
| Release (count 0) | `group << 16 \| active map` (voice 0 of the group in bit 15) | after group 3: mail `F355FF00` |

A frame has `subframes` subframes of 80 samples. Each subframe releases groups 0
to 3 in order; group 3 ends it. The DSP runs on its own host thread and mixes a
group as soon as it is released, while JASDSPChannel updates the next one; JAudio
does not touch a released group until the subframe's mail. Every mail is a DSP
interrupt (`raise_interrupt`) that calls the DspBoot callback, which reads it.
JAudio's main left bus `0x0D00` is the frame's first plane; JASDriver interleaves
the second plane first into the AI buffer.

## Voices

The channel block (`JASDsp::TChannel`) is the voice's whole state, in native byte
order. playStart sets the start flag (`0x08`); the DSP then positions the voice
and clears the flag after the voice's first subframe. Fields JAudio only clears
hold the DSP's own state (resampler phase and history, filter history, decoder
history and cache).

- Sources: AFC with 4-bit (9-byte frames) and 2-bit (5-byte frames) residuals,
  PCM8 and big-endian PCM16 from ARAM (`aram_memory`), selected by the block-size
  field (`0x100`: 9, 5, 8 or 16). A zero ARAM address (`0x118`) is an oscillator
  whose type is that field.
- Positions count from the wave's first sample. setWaveInfo folds an AFC start
  offset into the address and loop points; the DSP undoes that, so starts and
  loop points inside an AFC frame decode the frame and skip ahead. A loop restores
  the decoder history from `mLast`/`mPenult`; a start at the loop point uses it too.
- Progress for JASAramStream: `0x70` is the ARAM address after the last byte
  read; `0x74` plus `0x64` is the number of samples left before the current end.
  `0x64` counts decoded AFC samples not yet played. Edits to `0x74`, the loop
  start (`0x110`), the end (`0x114`) and the loop flag (`0x102`) take effect on
  the next subframe.
- Pitch is Q12. A voice that only ever played at exactly 4096 passes samples
  through; otherwise the 4-tap, 64-phase table resamples it. After the source
  ends, four zero samples drain the history before the voice finishes.
- Oscillators run at the output rate, one period per 32 samples at unit pitch:
  type 0 square and type 3 quarter-duty square at ±0x4000, type 1 full-scale saw.
  Types 7, 4 and 11 play the 64-sample patterns at `DSPRES_FILTER[256]` (sine),
  `[320]` (triangle) and `[384]`, two entries per sample at unit pitch, without
  interpolation. The DSP rewrites pattern 2 once per frame: each pair of entries
  from the two entries before it (as they were before the rewrite, the last pair
  seeding the first), even `(p2·p1 − x·2¹⁶) >> 16`, odd `2·(p2·p1 + x·2¹⁶) >> 16`
  in wrapping 32-bit arithmetic.
- Filters, in order: distortion `y[n] = y[n-1] + (x[n] - x[n-1]) * c / 128`
  (`0x150`), an FIR of up to 8 taps (`0x120`, mode bits 0-4) and the biquad
  `y[n] = (c0 x[n-1] + c1 x[n-2] + c2 y[n-1] + c3 y[n-2]) >> 15` (`0x148`, mode
  bit 5; `{0x7fff, 0, 0, 0}` passes through).
- Direct mixing: six rows at `0x10` of bus, target volume, current volume (Q15).
  Volumes ramp linearly over the subframe. Buses: main left `0x0D00`, main right
  `0x0D60`, effect line inputs `0x0DC0`, `0x0E20`, `0x0E80`, `0x0EE0`.
- Automatic mixing (`0x58`): pan (`0x50` high byte) over the 128-entry quarter
  sine at `DSPRES_FILTER[512]`, volume ramp from `0x54` to `0x56`, and a Q15 send
  (`0x52`) of the panned signal to effect lines 2 and 3.
- Pause keeps the position. A forced stop fades to zero over one subframe. Both
  a forced stop and the end of a wave set the finish flag; a finished voice is
  skipped until JASDSPChannel acknowledges it.

Effect lines delay their input by their block count in subframes: each subframe
a line reads the block written that long ago, preceded by the previous block's
last eight samples, runs its 8-tap Q15 filter (status bit 0: before its two
weighted outputs, bit 1: after), adds the outputs to their buses and seeds its own
input bus with the result. Voice sends add to that bus, which is written back as
the newest block.

The main buses are scaled by the frame's mixer level in Q14 (JAudio's default
0x4000 passes them unchanged) and saturate to s16.

Reported once each, with the voice or line left out: wave formats other than the
four above, oscillator types other than 0, 1, 3, 4, 7 and 11, ARAM reads past 16 MiB,
invalid loop bounds or remaining counts, FIRs over 8 taps, mixer delays, other
buses (the rear Dolby buses `0x0F40` and `0x0CA0` among them: effect lines send
reverb there as well as to the main buses, and the fold into stereo is unknown), rear (Dolby) automatic positions, gains over Q15, invalid effect lines,
other DSP commands and mails the callback leaves unread. Protocol violations
(commands before DspBoot, groups out of order, a frame inside a frame) abort.

## AI

`AIInitDMA` copies the block it programs. When the playing block finishes, the
DMA latches the programmed block and raises the AI interrupt, which calls the DMA
callback; JASAudioThread then programs the block after it. If nothing new is
programmed within 12 ms of a block's end, the DMA replays the last programmed
block, as the hardware does when software is late; `ai_stats` counts these. DMA
samples are right channel first and are swapped for the device.

Selector 0 plays at 32028 Hz and 1 at 48043 Hz. The application binds an
`AudioOutput` with `set_audio_output` before the game starts AI. Without one, or
when the device fails to open, AIInit reports it and a host clock pulls silent
blocks at the playback rate.

## Output

The application binds `StarletAudio` (`src/application/host_app.cpp`), which plays
the DMA through Starlet's `AudioOutput::open_pull` (Starlet's `src/host/host.md`):
the default device in S16 stereo at the AI rate, one 5 ms slice pulled per tick
on a steady clock, the queue holding the device buffer plus four slices, so DMA
completions stay evenly spaced when the device takes its whole buffer at once.
Without a device a silent clock pulls at the rate. System volume, mute and mixer
settings stay as the firmware has them. `log.txt` gets one `Audio:` line with the
rate and device buffer, or why no device opened.

## Build

`cmake/Audio.cmake` builds `pikmin2_audio`; the game links it with
`pikmin2_platform`. The DSP replaces the decompilation's `dspproc.c`, `dsptask.c`,
`osdsp.c` and `osdsp_task.c`. `pikmin2_audio_tests` checks decoding, resampling,
gains, filters, effect lines, the frame protocol and DMA pacing with synthetic
tables.
