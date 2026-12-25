# Pikmin 2 Linux ARM

A native Linux AArch64 port of Pikmin 2 for handhelds that run [PortMaster](https://portmaster.games). It
is built from [projectPiki/pikmin2](https://github.com/projectPiki/pikmin2), the decompilation of the
GameCube game, and runs on [Starlet](https://github.com/Producdevity/starlet), a GameCube and Wii
compatibility layer.

<p align="center"><img src="packaging/ports/pikmin2/screenshot.jpg" alt="Pikmin 2 running on a handheld" width="480"></p>

No game data is included. You need your own Pikmin 2 disc (USA, game ID `GPVE01`) as an RVZ, WIA, ISO or
GCM image. Installation and controls are in the [package README](packaging/ports/pikmin2/README.md).

This is an unofficial fan project, not affiliated with Nintendo.

## Status

Playable. The [release notes](https://github.com/Producdevity/pikmin2-linux-arm-port/releases) list the
tested devices and known issues.

## Layout

- `third_party/pikmin2`: the decompilation, pinned and never edited.
- `third_party/starlet`: Starlet, pinned.
- `third_party/sbc-port-overlay`: the
  [overlay menu](https://github.com/Producdevity/sbc-port-overlay), pinned.
- `patches/pikmin2`: the port's changes to the decompilation, applied in the order of `series`.
- `tools/prepare_pikmin2.py`: copies the decompilation into the build tree and applies the patches.
- `src/platform`: Pikmin 2's own console services; see [Console services](docs/Console-services.md).
- `src/graphics`: the GX calls that write the game's own GX state.
- `src/compat/include`: replacements for compiler builtins and the write-gather pipe.
- `src/game`: port code that needs the game's own classes.
- `src/second_screen`: the map on a second display; see [Second screen](docs/Second-screen.md).
- `src/application`: the executable.
- `src/setup`: `pikmin2-setup`, which extracts the disc image on the first launch; see
  [Game file setup](docs/Setup.md).
- `packaging/ports/pikmin2`, `tools/package-portmaster.sh`: the PortMaster package.

## Build

Requirements: CMake 3.24+, Ninja, Python 3.9+, Clang and LLD, and an AArch64 sysroot with SDL2 and
OpenGL ES 3.1.

```sh
git submodule update --init --recursive
cmake -S . -B build/aarch64 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DCMAKE_TOOLCHAIN_FILE=cmake/aarch64-linux.cmake -DP2_SYSROOT=/path/to/sysroot \
    -DP2_CLANG=/path/to/clang -DP2_CLANGXX=/path/to/clang++ -DP2_LLD=/path/to/ld.lld -DP2_GLES=ON
cmake --build build/aarch64 --target pikmin2 pikmin2-setup
```

`-DP2_STARLET_DIR=DIR` builds against another Starlet checkout, and `-DP2_DECOMP_DIR=DIR` builds a
decompilation working tree instead of the pinned one. The game's development switches are listed in
[Development switches](docs/Development-switches.md).

### Tests

```sh
cmake -S . -B build/host -G Ninja
cmake --build build/host
ctest --test-dir build/host --output-on-failure
```

### Profile-guided optimization

`-DP2_PROFILE_USE=FILE.profdata` builds with a Clang IR profile from an instrumented run of the same
sources. Keep the profile out of the repository.

## Package

```sh
tools/package-portmaster.sh build/aarch64 dist
```

The script writes the port folder `dist/pikmin2` and `dist/pikmin2.zip`. It ships
`packaging/ports/pikmin2/pikmin2/programs.list`, the shaders to prepare on the first launch.
`PROGRAM_LIST=FILE` ships another list.

## Memory model

The decompilation stores pointers in 32-bit fields and passes 32-bit addresses to GX. The executable is
linked without PIE, and the game arena and guest thread stacks are mapped below 512 MiB, so every address
the game holds fits in 32 bits. Resource files stay big-endian in memory, as GX reads them. Structs that
overlay file data use `BE<T>` fields (`src/compat/include/native/big_endian.h`).

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

GNU General Public License v3.0; see [LICENSE](LICENSE). The decompilation is CC0-1.0, sbc-port-overlay is
MIT, Starlet is GPL-3.0 and Zstandard is BSD; see the [third-party notices](THIRD_PARTY_NOTICES.md).
