"""The README's banner (docs/images/banner.png): the Games page's PS6SX2 waves, the logo and one line under it.
Same art and fonts as make_pages.py (Segoe UI from the Windows fonts folder, or FONT_DIR)."""
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance

HERE = os.path.dirname(os.path.abspath(__file__))
sys.argv = sys.argv[:1]  # make_pages reads its output folder from argv
sys.path.insert(0, HERE)  # make_pages sits next to this file (also with python -I)
import make_pages as mp  # noqa: E402

S = mp.S
BW, BH = 1280, 400
OUT = os.path.join(HERE, "..", "docs", "images", "banner.png")

bg = mp.hero_background(0, dark=False)  # 1280x720 at 2x
y0 = int(bg.height * 0.30)
img = bg.crop((0, y0, bg.width, y0 + BH * S)).convert("RGBA")
img = ImageEnhance.Brightness(img).enhance(0.92)
mp.logo(img, mp.GAMES[0], (BW * S // 2, int(BH * S * 0.56)), 118, anchor="ms")
d = ImageDraw.Draw(img)
d.text((BW * S // 2, int(BH * S * 0.76)), "PlayStation 2 games on an in-game console", font=mp.font("segoeui.ttf", 30),
       fill=(226, 222, 246, 255), anchor="ms")
os.makedirs(os.path.dirname(OUT), exist_ok=True)
img.convert("RGB").resize((BW, BH), Image.LANCZOS).save(OUT, optimize=True)
print("banner written to", os.path.normpath(OUT))
