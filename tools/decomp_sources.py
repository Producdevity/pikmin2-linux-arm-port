#!/usr/bin/env python3
"""Print the decompilation's GPVE01 objects that the native build compiles, one per line."""
import argparse
import re
from pathlib import Path

# SDK and runtime libraries the port supplies itself (src/platform, src/graphics)
# or does not need (debugger, C library, compiler runtime).
REPLACED_LIBS = {
    "TRK_MINNOW_DOLPHIN", "Runtime", "MSL_C", "OdemuExi2", "amcstubs", "odenotstub", "base", "db",
    "os", "dvd", "vi", "pad", "si", "exi", "ai", "ar", "dsp", "card", "gba", "thp", "moddingU",
}
# GX modules that program hardware registers; src/graphics implements them.
REPLACED_OBJECTS = {
    "Dolphin/gx/GXFifo.c", "Dolphin/gx/GXMisc.c",
    # JAudio's DSP driver talks to the DSP's mailbox; src/platform/audio_dsp.cpp replaces it.
    "JSystem/JAudio/dsp/dspproc.c", "JSystem/JAudio/dsp/dsptask.c",
    "JSystem/JAudio/dsp/osdsp.c", "JSystem/JAudio/dsp/osdsp_task.c",
}


def objects(decomp):
    text = (decomp / "configure.py").read_text()
    text = "\n".join(line for line in text.splitlines() if not line.lstrip().startswith("#"))
    pattern = r'"lib":\s*"([^"]+)"(.*?)(?=\n    \{\n        "lib"|\Z)'
    for lib in re.finditer(pattern, text, re.S):
        if lib.group(1) in REPLACED_LIBS:
            continue
        for match in re.finditer(r'Object\([^"]*"([^"]+)"', lib.group(2)):
            if match.group(1) not in REPLACED_OBJECTS:
                yield match.group(1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("decomp", type=Path)
    args = parser.parse_args()
    for path in objects(args.decomp):
        print(f"src/{path}")


if __name__ == "__main__":
    main()
