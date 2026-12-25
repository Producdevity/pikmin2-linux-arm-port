# Pikmin 2 Linux ARM

A native Linux AArch64 port of Pikmin 2 for handhelds that run
[PortMaster](https://portmaster.games). The game is
[projectPiki/pikmin2](https://github.com/projectPiki/pikmin2), the decompilation
of the GameCube game. This project adds the system services it needs and draws
it with [Starlet](https://github.com/Producdevity/starlet), a GameCube and Wii
compatibility layer. It is not affiliated with Nintendo.

No game data is distributed. You need your own copy of Pikmin 2 (USA, game ID
GPVE01) as an RVZ, WIA or ISO image.

## Status

In development. The [release notes](https://github.com/Producdevity/pikmin2-linux-arm-port/releases)
list what works, the tested devices and the known issues.

## Source layout

- `third_party/pikmin2`: the pinned decompilation, never edited.
- `third_party/starlet`: Starlet, pinned to the revision the release was built with.
- `patches/pikmin2`: the compatibility patch series, applied to a generated copy at build time.
- `src/platform`: Pikmin 2's own console services; the SDK calls land in Starlet's modules
  ([src/platform/README.md](src/platform/README.md)).
- `src/graphics`: the GX calls that write the game's own GX state.
- `src/compat/include`: native replacements for compiler builtins and the write-gather pipe.
- `src/game`: port code that needs the game's own classes.
- `src/setup`: `pikmin2-setup`, which extracts the disc image on the device with
  Starlet's disc module.
- `src/application`: the executable.

## Memory model

The decompilation stores pointers in 32-bit fields and hands 32-bit addresses
to the GX. The executable is linked without PIE and the game arena and guest
thread stacks are mapped below 512 MiB, so every address the game holds fits.
Resource files stay big-endian in memory, as the GX reads them; structs that
overlay file data use `BE<T>` fields (`src/compat/include/native/big_endian.h`).

## Build

Requirements: CMake 3.24+, Ninja, Python 3.9+, Clang and LLD. Starlet comes in as the
`third_party/starlet` submodule; `-DP2_STARLET_DIR=DIR` builds against another Starlet
checkout instead.

```sh
git submodule update --init --recursive
cmake -S . -B build/host -G Ninja
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

Handheld build (aarch64 sysroot with SDL2 and GLES 3.1):

```sh
cmake -S . -B build/aarch64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux.cmake -DP2_SYSROOT=SYSROOT \
    -DP2_CLANG=clang -DP2_CLANGXX=clang++ -DP2_LLD=ld.lld -DP2_GLES=ON
cmake --build build/aarch64 --target pikmin2 pikmin2-setup
```

## Development switches

The game reads these environment variables; the shipped launcher sets none of them.

| Variable | Effect |
|---|---|
| `P2_RUN_SECONDS=N` | Exit after N seconds, as the frontend would. |
| `P2_PRESS=s:INPUT[:ms],...` | Hold inputs at those times since start (150 ms unless given): `A B X Y Z L R START UP DOWN LEFT RIGHT`, `STICK_UP/DOWN/LEFT/RIGHT`, `C_UP/DOWN/LEFT/RIGHT`. |
| `P2_CAPTURE_FRAMES=n,...`, `P2_CAPTURE_DIR=dir` | Write the presented frames with those swap numbers. |
| `P2_EFB_DUMP=r,...` | With `P2_INLINE_GL`, write the EFB at those retraces (works under Mesa, where presented frames are black). |
| `P2_GPU_STATS` | GPU counters every 300 retraces, including draws skipped while their program builds, program waits by duration and GL-thread links of missing programs. |
| `P2_AUDIO_STATS` | DMA refill waits, replays and empty device queues every 5 s. |
| `P2_AUDIO_CAPTURE=file.wav` | Record what the audio output plays. |
| `P2_PROFILE=Hz` | Sample every thread's program counter by CPU time into `profile.txt` at exit. |
| `P2_PROFILE_WALL` | With `P2_PROFILE`, sample by wall-clock time instead, so waiting threads show too. |
| `P2_PROFILE_FROM=s` | With `P2_PROFILE`, keep samples from s seconds after start (the buffer holds 262144). |
| `P2_PROFILE_THREADS=prefix,...` | With `P2_PROFILE_WALL`, sample only threads whose names start so; the dump also marks each presentation. |
| `P2_FRAME_STATS` | Every 10 s, a histogram of the intervals between presented frames. |
| `P2_SEGMENT_KB=n` | Hand recorded draws to the GL thread every n KiB instead of 256 KiB. |
| `P2_GEOMETRY_MIN=n` | Keep indexed draws of n vertices or more as resident geometry (default 8). |
| `P2_UNREADY_LINK_MS=n`, `P2_UNREADY_LINK_INTERVAL_MS=n` | A missing program is linked on the GL thread after its draws waited n ms, at most once per interval (Pikmin's defaults 50 and 250; 0 never links). |
| `P2_REQUEST_WORKERS=n`, `P2_REQUEST_NORMAL_PRIORITY=0`, `P2_REQUEST_NEWEST_FIRST` | Program builder during play: workers serving missing programs (default 2), low instead of normal priority, newest request first. |
| `P2_FRAME_TRACE` | Timestamps of retraces, draw done, XFB swaps, presents and GL swaps into `p2-frames.txt` at exit. |
| `P2_PAD_TRACE` | Print each change of the buttons and sticks the game reads, and read counts. |
| `P2_VIRTUAL_PAD` | Attach an SDL virtual joystick laid out like the handhelds' (16 buttons, 4 axes, 1 hat) with no mapping of its own: `SDL_GAMECONTROLLERCONFIG` maps it, as on a device. Its GUID is logged while unmapped. Needs SDL 2.0.14 at run time. |
| `P2_VIRTUAL_PRESS=s:INPUT[:ms],...` | Hold the virtual joystick's raw inputs (150 ms unless given): `bN` button N, `hN.M` hat N at value M, `aN+`/`aN-` axis N at full deflection. |
| `P2_GX_TRACE=N`, `P2_GX_TRACE_FROM=r` | Print the state of N draws from retrace r. |

Probe builds configured with `-DP2_DEV_TOOLS=ON` also read `P2_DEV=action,...`, which changes
the game's state through its own structures. `tools/package-portmaster.sh` refuses these builds.

| Action | Effect |
|---|---|
| `challenge` | Challenge Mode playable with every course open. Options > Save Settings keeps it on the card. |
| `sunset` | Day 1 counts as day 2 with the Red Onion found, so the pause menu offers Go to Sunset. |
| `report` | Print the day, Pokos, Onion Pikmin, story flags and play time whenever they change. |
| `story:C[:CAVE:FLOOR]` | Starting a file enters course C (1 Awakening Wood, 2 Perplexing Pool, 3 Wistful Wild) on a new day, or cave CAVE (`f_02`, `y_01`, `l_03`...) at 0-based FLOOR, after the game's own test setup (every course and Pikmin type). Purple and White Pikmin wait in the ship; the discovery and first-arrival movies stay unseen. |
| `story:ending` | Starting a file lands in Awakening Wood with the debt's Pokos, so the repay demo enters the debt-repaid ending: its movie, the staff roll and the results. |
| `story:map` | Starting a file opens the world map with every area open. |
| `visit` | Every 20 s of play, move the leader next to the Titan Dweevil, each White or Purple Candypop Bud, then the nearest treasure, so their movies play; 15 s later hand that treasure to the pod or ship as carrying it there does. |
| `squad` | Three seconds into play, gather the Pikmin on the field around the leader, filled up to 100, 20 of each colour in flower, and call them. |

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## Licenses

This project is licensed under the GNU General Public License v3.0; see
[LICENSE](LICENSE). The Pikmin 2 decompilation is CC0-1.0, Starlet is GPL-3.0, and
the Zstandard decoder Starlet links is BSD-licensed; see
[third-party notices](THIRD_PARTY_NOTICES.md).
