#!/bin/bash
# PC check of the shelf: draws the console's frames with the same code the core runs (shelf_draw.h) -> PNGs here.
# Run from WSL / Linux (g++). Inputs, all in this folder:
#   bg.rgba             page/make_shelf.py's output (page/shelf/bg.rgba), copied here
#   Roboto-Regular.ttf  taken from PS5SX2 (bin/resources/fonts)
#   <serial>.jpg        covers, optional (SLUS-21590, SCUS-97353, SCUS-97472): a game without one gets the drawn case
#   PS5SX2=<PS5SX2 checkout>  default ~/ps2wt/ps6core (stb headers in ps5/frontend/third_party)
set -uo pipefail
T=$(cd "$(dirname "$0")" && pwd)
W=${PS5SX2:-$HOME/ps2wt/ps6core}
cp "$W/bin/resources/fonts/Roboto-Regular.ttf" "$T/"
cd "$T"
g++ -std=c++20 -O2 -Wall -Wextra -mavx2 -I"$W/ps5/frontend" harness.cpp -o harness -Wno-unused-function -Wno-unused-parameter 2>&1 | grep -E "error|undefined" | head -20
./harness "$T" && python3 - "$T" <<'PY'
import sys, os, glob
from PIL import Image
for p in sorted(glob.glob(os.path.join(sys.argv[1], "*.rgba"))):
    if os.path.basename(p) == "bg.rgba":
        continue
    im = Image.frombytes("RGBA", (640, 448), open(p, "rb").read()).convert("RGB").resize((1280, 720), Image.LANCZOS)
    im.save(p[:-5] + ".png"); print("wrote", os.path.basename(p)[:-5] + ".png")
PY
