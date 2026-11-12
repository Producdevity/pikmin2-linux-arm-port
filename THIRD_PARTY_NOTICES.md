# Third-party notices

## Pikmin 2 decompilation

The pristine `third_party/pikmin2` dependency is projectPiki's decompilation of
Pikmin 2: https://github.com/projectPiki/pikmin2. Its CC0-1.0 dedication is
retained in `third_party/pikmin2/LICENSE.MD`. The exact source revision is
recorded in the submodule and `third_party/pikmin2.lock.json`; the port's changes
to it are the patches in `patches/pikmin2`. The PortMaster package ships the
dedication as `licenses/LICENSE.projectpiki.txt`.

Game data is user supplied and is not covered by the decompilation's dedication.

## Starlet

The game draws through Starlet, the GameCube and Wii compatibility layer in
`third_party/starlet` (or `P2_STARLET_DIR`), and `pikmin2-setup` and the disc
services use its disc module. Starlet is licensed under the GNU General Public
License, version 3.
The PortMaster package ships its licence as `licenses/LICENSE.starlet.txt`.

## Zstandard

`pikmin2-setup` links Starlet's disc module, which links the Zstandard
decompressor (https://github.com/facebook/zstd) from Starlet's pinned
`third_party/zstd` submodule, under its BSD license in
`third_party/zstd/LICENSE` of the Starlet tree. The PortMaster package ships it
as `licenses/LICENSE.zstd.txt`.
