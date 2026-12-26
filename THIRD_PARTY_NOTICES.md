# Third-party notices

Game data is supplied by the user and is not part of this repository or of any package.

## Pikmin 2 decompilation

`third_party/pikmin2` is projectPiki's decompilation of Pikmin 2,
https://github.com/projectPiki/pikmin2, at the revision in `third_party/pikmin2.lock.json`. It is
dedicated to the public domain under CC0 1.0 (`third_party/pikmin2/LICENSE.MD`). The port's changes to it
are the patches in `patches/pikmin2`, applied to a generated copy at build time. The PortMaster package
ships the dedication as `licenses/LICENSE.projectpiki.txt`.

## Starlet

The renderer, the console services and the disc reader in `pikmin2-setup` are Starlet,
https://github.com/Producdevity/starlet, in `third_party/starlet` (or `P2_STARLET_DIR`). It is licensed
under the GNU General Public License, version 3. The PortMaster package ships the license as
`licenses/LICENSE.starlet.txt`.

## sbc-port-overlay

The overlay menu is https://github.com/Producdevity/sbc-port-overlay in `third_party/sbc-port-overlay`,
under the MIT License, Copyright (c) 2026 Producdevity. It includes the Spleen font
(https://github.com/fcambus/spleen) under the BSD 2-Clause License. The PortMaster package ships both
licenses in `licenses/`.

## Zstandard

`pikmin2-setup` links Starlet's disc module, which links the Zstandard decompressor
(https://github.com/facebook/zstd) from Starlet's `third_party/zstd` submodule under its BSD license.
The PortMaster package ships the license as `licenses/LICENSE.zstd.txt`.

## System libraries

SDL2, OpenGL ES and the C/C++ runtime come from the device and are not shipped.
