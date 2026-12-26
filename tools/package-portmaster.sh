#!/bin/bash
# Builds the PortMaster port folder (the layout a ports/pikmin2 pull request uses)
# and an installable pikmin2.zip from an aarch64 build directory. PROGRAM_LIST, a
# program list recorded on devices, ships as pikmin2/programs.list so the game builds
# those shaders in the background before they are first drawn.
# Usage: [PROGRAM_LIST=FILE] tools/package-portmaster.sh BUILD_DIR OUTPUT_DIR
set -euo pipefail

if [ $# -ne 2 ]; then
    echo "usage: [PROGRAM_LIST=FILE] $0 BUILD_DIR OUTPUT_DIR" >&2
    exit 2
fi
if [ -n "${PROGRAM_LIST:-}" ] && ! head -1 "$PROGRAM_LIST" | grep -qx '# starlet program list 1'; then
    echo "PROGRAM_LIST is not a program list: $PROGRAM_LIST" >&2
    exit 1
fi
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(cd "$1" && pwd)
mkdir -p "$2"
out=$(cd "$2" && pwd)
if grep -q '^P2_DEV_TOOLS:BOOL=ON' "$build/CMakeCache.txt"; then
    echo "$build has P2_DEV_TOOLS on: development hooks never ship" >&2
    exit 1
fi
strip=$(sed -n 's/^CMAKE_STRIP:FILEPATH=//p' "$build/CMakeCache.txt")
port="$out/pikmin2"

for binary in pikmin2 pikmin2-setup; do
    [ -f "$build/$binary" ] || { echo "missing $build/$binary; build the pikmin2 and pikmin2-setup targets" >&2; exit 1; }
done

rm -rf "$port" "$out/pikmin2.zip"
cp -R "$root/packaging/ports/pikmin2" "$port"
# PortMaster ships scripts without the executable bit; the launcher sets it at run time.
chmod 644 "$port/Pikmin 2.sh" "$port/pikmin2/pikmin2-prepare"
# The symbol table stays: crash reports in log.txt name the functions.
"$strip" --strip-debug -o "$port/pikmin2/pikmin2.aarch64" "$build/pikmin2"
"$strip" -o "$port/pikmin2/pikmin2-setup" "$build/pikmin2-setup"
cp "$root/tools/assets/GPVE01-gamedata.sha1" "$port/pikmin2/pikmin2-gamedata.sha1"
# The version and commit the game prints, so a log names the package even when the game never ran.
sed -n 's/^extern const char pikmin2_port_version\[\] = "\(.*\)";$/\1/p' "$build/pikmin2_version.cpp" > "$port/pikmin2/VERSION"
[ -s "$port/pikmin2/VERSION" ] || { echo "no version in $build/pikmin2_version.cpp" >&2; exit 1; }
[ -z "${PROGRAM_LIST:-}" ] || cp "$PROGRAM_LIST" "$port/pikmin2/programs.list"
mkdir "$port/pikmin2/licenses"
cp "$root/LICENSE" "$port/pikmin2/licenses/LICENSE.pikmin2.txt"
cp "$root/third_party/pikmin2/LICENSE.MD" "$port/pikmin2/licenses/LICENSE.projectpiki.txt"
starlet=$(sed -n 's/^P2_STARLET_DIR:PATH=//p' "$build/CMakeCache.txt")
[ -f "$starlet/LICENSE" ] || { echo "no Starlet LICENSE in $starlet" >&2; exit 1; }
cp "$starlet/LICENSE" "$port/pikmin2/licenses/LICENSE.starlet.txt"
cp "$starlet/third_party/zstd/LICENSE" "$port/pikmin2/licenses/LICENSE.zstd.txt"
cp "$root/third_party/sbc-port-overlay/LICENSE" "$port/pikmin2/licenses/LICENSE.sbc-port-overlay.txt"
cp "$root/third_party/sbc-port-overlay/vendor/spleen/LICENSE" "$port/pikmin2/licenses/LICENSE.spleen.txt"

# PortMaster's release zips keep the launcher at the root and move the catalogue
# files into the port folder, with the README renamed after the port.
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
cp "$port/Pikmin 2.sh" "$stage/"
cp -R "$port/pikmin2" "$stage/pikmin2"
cp "$port/port.json" "$port/gameinfo.xml" "$port/screenshot.jpg" "$port/cover.jpg" "$stage/pikmin2/"
cp "$port/README.md" "$stage/pikmin2/pikmin2.md"
(cd "$stage" && COPYFILE_DISABLE=1 zip -qrX9 "$out/pikmin2.zip" "Pikmin 2.sh" pikmin2)
echo "$port"
echo "$out/pikmin2.zip"
