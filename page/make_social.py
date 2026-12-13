"""The repository's social preview (page/out/social-preview.png, 1280x640, GitHub's size): the banner's waves, the logo
and the line under it, kept inside the middle so X's 1.91:1 card crop never cuts them. Upload it in the repository's
Settings > General > Social preview. Same art and fonts as make_pages.py."""
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance

HERE = os.path.dirname(os.path.abspath(__file__))
sys.argv = sys.argv[:1]  # make_pages reads its output folder from argv
sys.path.insert(0, HERE)  # make_pages sits next to this file (also with python -I)
import make_pages as mp  # noqa: E402

S = mp.S
PW, PH = 1280, 640
OUT = os.path.join(HERE, "out", "social-preview.png")

bg = mp.hero_background(0, dark=False)  # 2560x1440
y0 = (bg.height - PH * S) // 2
img = bg.crop((0, y0, bg.width, y0 + PH * S)).convert("RGBA")
img = ImageEnhance.Brightness(img).enhance(0.92)
mp.logo(img, mp.GAMES[0], (PW * S // 2, int(PH * S * 0.56)), 168, anchor="ms")
d = ImageDraw.Draw(img)
d.text((PW * S // 2, int(PH * S * 0.71)), "PlayStation 2 games on an in-game console", font=mp.font("segoeui.ttf", 40),
       fill=(226, 222, 246, 255), anchor="ms")
os.makedirs(os.path.dirname(OUT), exist_ok=True)
img.convert("RGB").resize((PW, PH), Image.LANCZOS).save(OUT, optimize=True)
print("social preview written to", os.path.normpath(OUT), os.path.getsize(OUT), "bytes")
