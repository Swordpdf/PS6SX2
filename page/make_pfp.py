"""A square profile picture: the banner's PS6SX2 waves and logo, no line under it (page/out/pfp.png, 1024x1024).
The logo stays inside the middle circle, so a round crop keeps all of it. Same art and fonts as make_pages.py."""
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance

HERE = os.path.dirname(os.path.abspath(__file__))
sys.argv = sys.argv[:1]  # make_pages reads its output folder from argv
sys.path.insert(0, HERE)  # make_pages sits next to this file (also with python -I)
import make_pages as mp  # noqa: E402

SIDE = 1024
OUT = os.path.join(HERE, "out", "pfp.png")

bg = mp.hero_background(0, dark=False)  # 2560x1440: the waves fill the right part
side = bg.height
x0 = bg.width - side - int(bg.width * 0.06)  # the busiest part of the waves
img = bg.crop((x0, 0, x0 + side, side)).convert("RGBA")
img = ImageEnhance.Brightness(img).enhance(0.92)

# the logo's size: 74 % of the width, so a circle crop never cuts it
probe = ImageDraw.Draw(img)
g = mp.GAMES[0]
w100 = probe.textlength(g["a"] + g["b"], font=mp.F_LOGO(100))
px = 100 * side * 0.74 / w100
f = mp.F_LOGO(px)
top, bottom = f.getbbox(g["a"] + g["b"], anchor="ls")[1], 0  # cap height above the baseline (negative)
base = side // 2 - (top + bottom) // 2  # cap height centred
mp.logo(img, g, (side // 2, base), px, anchor="ms")

os.makedirs(os.path.dirname(OUT), exist_ok=True)
img.convert("RGB").resize((SIDE, SIDE), Image.LANCZOS).save(OUT, optimize=True)
print("profile picture written to", os.path.normpath(OUT))
