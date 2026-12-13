"""ps6sx2 core33: the shelf's background (640x448 RGBA, shown at 16:9 on the in-game console): the Games page's PS6SX2 waves,
darker, the logo top left, the shelf's light the covers stand on, and the button hints along the bottom. The core draws the
covers, the titles and the counter over it (shelf_draw.h). Out: shelf/bg.rgba (for /data/ps6core/shelf/) + bg.png."""
import os
import sys

from PIL import Image, ImageDraw, ImageEnhance, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.argv = sys.argv[:1]  # make_pages reads its output folder from argv
sys.path.insert(0, HERE)  # make_pages sits next to this file (also with python -I)
import make_pages as mp  # noqa: E402

S, W, H = mp.S, 1280, 720
OUT = os.path.join(HERE, "shelf")
os.makedirs(OUT, exist_ok=True)
BASE = 520  # the shelf line (shelf_draw.h BASE_LY)


def lx(v):
    return int(v * S)


def background():
    bg = mp.hero_background(0, dark=False)
    bg = ImageEnhance.Brightness(bg).enhance(0.58).convert("RGBA")
    # a vignette: the edges and the bottom darker, the middle where the covers stand a little lighter
    v = Image.new("L", (W * S, H * S), 0)
    d = ImageDraw.Draw(v)
    for k in range(40):
        a = int(150 * (1 - k / 40) ** 2)
        d.rectangle((lx(k * 9), lx(k * 5), lx(W - k * 9), lx(H - k * 5)), outline=a, width=lx(9))
    shade = Image.new("RGBA", bg.size, (6, 5, 16, 255))
    bg = Image.composite(shade, bg, v.filter(ImageFilter.GaussianBlur(lx(30))))
    return bg


def shelf_light(img):
    w, h = img.size
    y = lx(BASE + 3)
    band = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(band)
    for x in range(0, w, S):
        t = abs(x / w - 0.5) * 2  # 0 in the middle, 1 at the edges
        a = int(210 * max(0.0, 1 - t ** 1.6))
        d.rectangle((x, y, x + S, y + lx(1.5)), fill=(214, 204, 255, a))
    glow = band.filter(ImageFilter.GaussianBlur(lx(6)))
    img.alpha_composite(glow)
    img.alpha_composite(glow)
    img.alpha_composite(band)
    # a faint floor under the shelf
    floor = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    fd = ImageDraw.Draw(floor)
    for k in range(60):
        a = int(46 * (1 - k / 60))
        fd.rectangle((lx(120), y + lx(2 + k), lx(W - 120), y + lx(3 + k)), fill=(120, 100, 220, a))
    img.alpha_composite(floor.filter(ImageFilter.GaussianBlur(lx(10))))


def button(d, cx, cy, r, sym):
    """a round controller button with its symbol (cross) or a d-pad's left / right arrows"""
    if sym == "cross":
        d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(240, 240, 248, 255))
        k = r * 0.42
        d.line((cx - k, cy - k, cx + k, cy + k), fill=(40, 40, 60, 255), width=max(2, int(r * 0.22)))
        d.line((cx - k, cy + k, cx + k, cy - k), fill=(40, 40, 60, 255), width=max(2, int(r * 0.22)))
    elif sym == "lr":
        for sg in (-1, 1):
            x = cx + sg * r * 0.7
            d.polygon([(x + sg * r * 0.55, cy), (x - sg * r * 0.25, cy - r * 0.62), (x - sg * r * 0.25, cy + r * 0.62)],
                      fill=(240, 240, 248, 255))


def hints(img):
    w, h = img.size
    bar = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    bd = ImageDraw.Draw(bar)
    for k in range(70):
        bd.rectangle((0, lx(H - 70 + k), w, lx(H - 69 + k)), fill=(4, 3, 12, int(170 * k / 70)))
    img.alpha_composite(bar)
    d = ImageDraw.Draw(img)
    f = mp.font("segoeui.ttf", 17)
    fb = mp.font("seguisb.ttf", 17)
    y = lx(700)
    items = [("cross", None, "Play"), ("lr", None, "Choose"), (None, "L2 + R2 + touchpad", "Games page"),
             (None, "In a game: hold L2 + ↓", "Back to the shelf")]
    parts = []
    for sym, key, label in items:
        wk = lx(26) if sym else d.textlength(key, font=fb) + lx(10)
        parts.append((sym, key, label, wk, d.textlength(label, font=f)))
    gap = lx(46)
    total = sum(p[3] + p[4] for p in parts) + gap * (len(parts) - 1)
    x = (w - total) / 2
    for sym, key, label, wk, wl in parts:
        if sym:
            button(d, x + lx(11), y - lx(6), lx(11), sym)
        else:
            d.text((x, y), key, font=fb, fill=(255, 255, 255, 255), anchor="ls")
        d.text((x + wk, y), label, font=f, fill=(214, 210, 236, 255), anchor="ls")
        x += wk + wl + gap


def top(img):
    g = mp.GAMES[0]
    w = mp.logo(img, g, (lx(44), lx(80)), 42)
    d = ImageDraw.Draw(img)
    d.text((lx(44) + w + lx(22), lx(78)), "Shelf", font=mp.font("segoeui.ttf", 22), fill=(214, 210, 236, 255), anchor="ls")


img = background()
shelf_light(img)
hints(img)
top(img)
small = img.resize((640, 448), Image.LANCZOS)
small.putalpha(255)
open(os.path.join(OUT, "bg.rgba"), "wb").write(small.tobytes())
small.convert("RGB").save(os.path.join(OUT, "bg.png"))
small.convert("RGB").resize((1280, 720), Image.LANCZOS).save(os.path.join(OUT, "bg-16x9.png"))
print("shelf background written to", OUT, os.path.getsize(os.path.join(OUT, "bg.rgba")), "bytes")
