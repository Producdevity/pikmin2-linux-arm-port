# Development switches

The game reads these environment variables. The launcher sets none of them.

## Runs and input

| Variable | Effect |
|--|--|
| `P2_RUN_SECONDS=N` | Exit after N seconds, as when the frontend closes the game. |
| `P2_PRESS=s:INPUT[:ms],...` | Hold inputs at those times since start, for 150 ms by default: `A B X Y Z L R START UP DOWN LEFT RIGHT`, `STICK_UP/DOWN/LEFT/RIGHT`, `C_UP/DOWN/LEFT/RIGHT`. |
| `P2_VIRTUAL_PAD` | Attach an SDL virtual joystick with 16 buttons, 4 axes and 1 hat. `SDL_GAMECONTROLLERCONFIG` maps it. Its GUID is logged while unmapped. Needs SDL 2.0.14. |
| `P2_VIRTUAL_PRESS=s:INPUT[:ms],...` | Hold inputs of the virtual joystick: `bN` is button N, `hN.M` is hat N at value M, `aN+` and `aN-` are axis N at full deflection. |
| `P2_PAD_TRACE` | Print each change of the buttons and sticks the game reads. |

## Captures and logs

| Variable | Effect |
|--|--|
| `P2_CAPTURE_DIR=DIR` | Folder for captures, traces and profiles (default `/tmp`). |
| `P2_CAPTURE_FRAMES=n,...` | Write the presented frames with those swap numbers. |
| `P2_EFB_DUMP=r,...` | Write the EFB at those retraces. Needs `P2_INLINE_GL`. Works under Mesa, where presented frames are black. |
| `P2_INLINE_GL` | Submit GL on the GPU thread instead of a thread of its own. |
| `P2_GAME_LOG` | Print the game's `OSReport` text. |
| `P2_GX_TRACE=N`, `P2_GX_TRACE_FROM=r` | Print the state of N draws from retrace r. |

## Performance

| Variable | Effect |
|--|--|
| `P2_GPU_STATS` | Print GPU counters every 300 retraces, including draws skipped while their program builds. |
| `P2_FRAME_TRACE` | Write timestamps of retraces, draw done, XFB swaps, presents and GL swaps to `p2-frames.txt` at exit. |
| `P2_PROFILE=Hz` | Sample every thread's program counter by CPU time and write `profile.txt` at exit. |
| `P2_PROFILE_WALL` | With `P2_PROFILE`, sample by wall-clock time, so waiting threads show too. |
| `P2_PROFILE_FROM=s` | With `P2_PROFILE`, drop samples from the first s seconds. |
| `P2_PROFILE_THREADS=prefix,...` | With `P2_PROFILE_WALL`, sample only threads whose names start with a prefix. |
| `P2_SEGMENT_KB=n` | Hand recorded draws to the GL thread every n KiB (default 256). |
| `P2_GEOMETRY_MIN=n` | Keep indexed draws of n or more vertices in GPU memory (default 8). |
| `P2_UNREADY_LINK_MS=n` | Link a missing program on the GL thread after its draws waited n ms (default 50). 0 never links. |
| `P2_UNREADY_LINK_INTERVAL_MS=n` | Wait at least n ms between such links (default 250). |
| `P2_REQUEST_WORKERS=n` | Threads that build missing programs during play. |
| `P2_REQUEST_NORMAL_PRIORITY=0` | Run those threads at low priority. |
| `P2_REQUEST_NEWEST_FIRST` | Build the newest request first. |

## Audio

| Variable | Effect |
|--|--|
| `P2_AUDIO_STATS` | Print the audio DMA's waits, replays and empty device queues every 5 seconds. |
| `P2_AUDIO_CAPTURE=FILE.wav` | Record what the audio output plays. |
| `P2_AUDIO_DSP_STATS=1` | Print the DSP model's CPU time every 10 seconds. |
| `P2_DSP_RECORD=FILE` | Record the DSP's input for Starlet's `tools/dsp_replay`. |

## Game state

Builds with `-DP2_DEV_TOOLS=ON` also read `P2_DEV=action,...`. The packager refuses these builds.

| Action | Effect |
|--|--|
| `challenge` | Open Challenge Mode with every course. Options > Save Settings keeps it on the card. |
| `sunset` | Treat day 1 as day 2 with the Red Onion found, so the pause menu offers Go to Sunset. |
| `report` | Print the day, Pokos, Onion Pikmin, story flags and play time whenever they change, and the name of each movie that starts. |
| `story:C[:CAVE:FLOOR]` | Start a file in course C (1 Awakening Wood, 2 Perplexing Pool, 3 Wistful Wild) on a new day, or in a cave (`f_02`, `y_01`, `l_03`...) at a floor counted from 0. Every course and Pikmin type is available, and Purple and White Pikmin wait in the ship. |
| `story:ending` | Start a file in Awakening Wood with the debt repaid, which plays the ending, the staff roll and the results. |
| `story:map[:C]` | Start a file on the world map with every area open. With C, the map plays the opening of area C (1 to 3). |
| `visit` | Every 20 seconds, move the leader to the Titan Dweevil, each White or Purple Candypop Bud, then the nearest treasure. 15 seconds later the treasure is collected. |
| `squad` | Three seconds into play, call a squad of 100 Pikmin to the leader, 20 of each color, in flower. |
| `tour` | Visit the places in `P2_DEV_TOUR=C[:CAVE:FLOOR],...`, starting with the one `story` starts in. At each, move the leader and 100 Pikmin to the boss or the densest group of enemies, wait 6 seconds, measure for `P2_DEV_TOUR_SECONDS` (default 20), print the frame rate and the CPU time per frame of the game and every thread, and capture a picture. |
