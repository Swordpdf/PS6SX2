"""The PS6SX2 Games page for the game's in-game console (ps6sx2 phase E, 2026-12-12).
  python -I make_pages.py <out-dir>
Draws the game's console dashboard layout (top bar, hero, three tiles) with our own content: PS6SX2 (PS5SX2's wave art and
logo style), placeholders PS6SX3 / PS6SX4. One page per selected tile + a "starting" page, each 1280x720 RGBA8 sRGB
(the console's own format) as page<N>.rgba for the module (/data/ps5-fg/tvpage/) and page<N>.png to look at.
Drawn at 2x and scaled down. Sources: src/banner.png + src/icon0.png (PS5SX2's own art)."""
import os, sys
from PIL import Image, ImageDraw, ImageFilter, ImageFont, ImageChops, ImageEnhance

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "out")
os.makedirs(OUT, exist_ok=True)
W, H = 1280, 720
S = 2  # drawn at 2x
FD = os.environ.get("FONT_DIR", "C:/Windows/Fonts/").rstrip("/") + "/"  # Segoe UI (Windows)
def font(name, px): return ImageFont.truetype(FD + name, int(px * S))
F_TAB = lambda: font("seguisb.ttf", 15)
F_TITLE = lambda: font("segoeuib.ttf", 17)
F_TEXT = lambda: font("segoeui.ttf", 13.5)
F_SMALL = lambda: font("segoeui.ttf", 13.5)
F_LOGO = lambda px: font("seguibl.ttf", px)

LAV = (185, 164, 255)  # the "SX2" lavender of PS5SX2's logo
GAMES = [
    dict(tag="PS6SX2", a="PS6", b="SX2", hue=0, title="PS6SX2",
         text=["PlayStation 2 on the PS6. PS6SX2, our PS2 emulator, runs right",
               "here on the console: pick a disc from your shelf and play,",
               "with your memory cards and saves kept between sessions."],
         players="1-2 Players", soon=False),
    dict(tag="PS6SX3", a="PS6", b="SX3", hue=60, title="PS6SX3",
         text=["The next system in the series.", "Coming soon to the PS6."], players="Coming soon", soon=True),
    dict(tag="PS6SX4", a="PS6", b="SX4", hue=-70, title="PS6SX4",
         text=["One more on the way.", "Coming soon to the PS6."], players="Coming soon", soon=True),
]


def hue_shift(im, deg):
    if not deg:
        return im.copy()
    h, s, v = im.convert("HSV").split()
    h = h.point(lambda x: (x + int(deg * 255 / 360)) % 256)
    return Image.merge("HSV", (h, s, v)).convert("RGB")


def clean_banner():
    """PS5SX2's banner waves without its own 'PS5SX2' text: only its text-free right part (x >= 760)."""
    return Image.open(os.path.join(HERE, "src", "banner.png")).convert("RGB").crop((760, 0, 1800, 600))


BANNER = clean_banner()


def feather(w, h, left=0.0, right=0.0, top=0.0, bottom=0.0):
    """an L mask, 255 inside, fading to 0 over the given fractions at each edge"""
    import numpy as np
    x = np.linspace(0, 1, w)[None, :]; y = np.linspace(0, 1, h)[:, None]
    m = np.ones((h, w))
    if left: m = m * np.clip(x / left, 0, 1)
    if right: m = m * np.clip((1 - x) / right, 0, 1)
    if top: m = m * np.clip(y / top, 0, 1)
    if bottom: m = m * np.clip((1 - y) / bottom, 0, 1)
    m = m * m * (3 - 2 * m)  # smoothstep
    return Image.fromarray((m * 255).astype("uint8"), "L")


def hero_background(hue, dark=True):
    """16:9 hero art: the waves on the right two-thirds, fading into the banner's purple; a dim upside-down copy lower
    down behind the tiles; the left darkened for the text (as the game's hero is)."""
    w, h = W * S, H * S
    g = Image.new("RGB", (1, 2), 0); g.putpixel((0, 0), (44, 34, 104)); g.putpixel((0, 1), (22, 17, 52))
    bg = g.resize((w, h), Image.BILINEAR)
    ww = int(w * 0.86); wh = int(ww * BANNER.height / BANNER.width)
    ban = BANNER.resize((ww, wh), Image.LANCZOS)
    y = int(h * 0.02)
    bg.paste(ban, (w - ww, y), feather(ww, wh, left=0.45, top=0.22, bottom=0.22))
    low = ImageEnhance.Brightness(ban.transpose(Image.FLIP_TOP_BOTTOM)).enhance(0.45)
    bg.paste(low, (w - ww, y + int(wh * 0.62)), feather(ww, wh, left=0.45, top=0.25, bottom=0.25))
    if not dark:
        return hue_shift(bg, hue)
    sh = feather(int(w * 0.55), h, right=0.999).point(lambda v: int(v * 0.55))
    shade = Image.new("L", (w, h), 0); shade.paste(sh, (0, 0))
    bg = Image.composite(Image.new("RGB", (w, h), (10, 8, 24)), bg, shade)
    return hue_shift(bg, hue)


def glow_text(img, xy, parts, px, glow=True, anchor="ls"):
    """parts = [(text, colour), ...] drawn side by side, with a soft glow like PS5SX2's logo."""
    f = F_LOGO(px)
    d = ImageDraw.Draw(img)
    x, y = xy
    widths = [d.textlength(t, font=f) for t, _ in parts]
    total = sum(widths)
    if anchor == "ms":
        x -= total / 2
    if glow:
        layer = Image.new("RGBA", img.size, (0, 0, 0, 0)); ld = ImageDraw.Draw(layer)
        xx = x
        for (t, c), wd in zip(parts, widths):
            ld.text((xx, y), t, font=f, fill=c + (210,), anchor="ls"); xx += wd
        layer = layer.filter(ImageFilter.GaussianBlur(px * S * 0.16))
        img.alpha_composite(layer); img.alpha_composite(layer)
    xx = x
    for (t, c), wd in zip(parts, widths):
        d.text((xx, y), t, font=f, fill=c + (255,), anchor="ls"); xx += wd
    return total


def logo(img, g, xy, px, anchor="ls"):
    b = hue_shift(Image.new("RGB", (1, 1), LAV), g["hue"]).getpixel((0, 0))
    return glow_text(img, xy, [(g["a"], (244, 242, 255)), (g["b"], b)], px, anchor=anchor)


def tile_art(g, w, h):
    bg = hero_background(g["hue"], dark=False)
    cw = int(bg.width * 0.58); ch = int(cw * h / w)
    x0 = bg.width - cw - int(bg.width * 0.04); y0 = int(bg.height * 0.52) - ch // 2
    t = bg.crop((x0, y0, x0 + cw, y0 + ch)).resize((w, h), Image.LANCZOS).convert("RGBA")
    logo(t, g, (w // 2, int(h * 0.64)), h / S * 0.32, anchor="ms")
    if g["soon"]:
        d = ImageDraw.Draw(t); f = font("seguisb.ttf", h / S * 0.085)
        d.text((w // 2, int(h * 0.84)), "COMING SOON", font=f, fill=(235, 232, 255, 230), anchor="ms")
    return t


def icon_person(d, x, y, s, c):
    d.ellipse((x + s * 0.32, y, x + s * 0.68, y + s * 0.36), outline=c, width=max(2, int(s * 0.09)))
    d.arc((x + s * 0.1, y + s * 0.42, x + s * 0.9, y + s * 1.3), 180, 360, fill=c, width=max(2, int(s * 0.09)))


def top_bar(img):
    d = ImageDraw.Draw(img)
    c = (240, 240, 245)
    sx = lambda v: int(v * W * S / 904); sy = lambda v: int(v * H * S / 514)
    # home
    hx, hy, hs = sx(14), sy(22), sx(16)
    d.line((hx, hy + hs * 0.45, hx + hs / 2, hy, hx + hs, hy + hs * 0.45), fill=c, width=S * 2)
    d.rectangle((hx + hs * 0.15, hy + hs * 0.4, hx + hs * 0.85, hy + hs), outline=c, width=S * 2)
    # tabs: Games selected (white, bold, a light block above it as the game draws)
    f = F_TAB(); fb = font("segoeuib.ttf", 15)
    x = sx(52)
    for i, t in enumerate(["Games", "Videos", "Downloads", "Friends"]):
        ff = fb if i == 0 else f
        wd = d.textlength(t, font=ff)
        if i == 0:
            d.rectangle((x - S * 8, 0, x + wd + S * 8, sy(19)), fill=(215, 215, 222))
        d.text((x, sy(37)), t, font=ff, fill=c, anchor="ls")
        x += wd + sx(24)
    # right icons: bag, search, bell, people, gear, avatar
    y = sy(30); r = sx(8)
    xs = [sx(672), sx(710), sx(749), sx(787), sx(826)]
    d.rounded_rectangle((xs[0] - r * 0.7, y - r * 0.6, xs[0] + r * 0.7, y + r), radius=S * 3, outline=c, width=S * 2)
    d.arc((xs[0] - r * 0.35, y - r * 1.1, xs[0] + r * 0.35, y - r * 0.2), 180, 360, fill=c, width=S * 2)
    d.ellipse((xs[1] - r * 0.8, y - r * 0.8, xs[1] + r * 0.4, y + r * 0.4), outline=c, width=S * 2)
    d.line((xs[1] + r * 0.25, y + r * 0.25, xs[1] + r * 0.9, y + r * 0.9), fill=c, width=S * 2)
    d.chord((xs[2] - r * 0.7, y - r * 0.9, xs[2] + r * 0.7, y + r * 1.3), 180, 360, outline=c, width=S * 2)
    d.line((xs[2] - r * 0.85, y + r * 0.25, xs[2] + r * 0.85, y + r * 0.25), fill=c, width=S * 2)
    d.ellipse((xs[2] - r * 0.2, y + r * 0.4, xs[2] + r * 0.2, y + r * 0.8), fill=c)
    icon_person(d, xs[3] - r * 0.9, y - r * 0.9, r * 1.5, c)
    icon_person(d, xs[3] - r * 0.1, y - r * 0.7, r * 1.3, c)
    d.ellipse((xs[4] - r * 0.75, y - r * 0.75, xs[4] + r * 0.75, y + r * 0.75), outline=c, width=S * 2)
    d.ellipse((xs[4] - r * 0.28, y - r * 0.28, xs[4] + r * 0.28, y + r * 0.28), outline=c, width=S * 2)
    ax, ar = sx(872), sx(15)
    d.ellipse((ax - ar, y - ar, ax + ar, y + ar), fill=(70, 170, 120), outline=(235, 235, 240), width=S * 2)
    d.arc((ax - ar * 0.5, y - ar * 0.3, ax + ar * 0.5, y + ar * 0.55), 20, 160, fill=(250, 250, 250), width=S * 2)
    d.ellipse((ax - ar * 0.4, y - ar * 0.45, ax - ar * 0.2, y - ar * 0.2), fill=(250, 250, 250))
    d.ellipse((ax + ar * 0.2, y - ar * 0.45, ax + ar * 0.4, y - ar * 0.2), fill=(250, 250, 250))


def page(sel, starting=False):
    g = GAMES[sel]
    img = hero_background(g["hue"]).convert("RGBA")
    sx = lambda v: int(v * W * S / 904); sy = lambda v: int(v * H * S / 514)
    top_bar(img)
    d = ImageDraw.Draw(img)
    if starting:
        logo(img, g, (W * S // 2, sy(250)), 96, anchor="ms")
        f = font("seguisb.ttf", 24); f2 = font("segoeui.ttf", 16)
        d.text((W * S // 2, sy(320)), "Starting PS6SX2 ...", font=f, fill=(240, 240, 250), anchor="ms")
        d.text((W * S // 2, sy(352)), "Waiting for the PS2 core. Hold L2 + R2 and click the touchpad to go back.",
               font=f2, fill=(205, 200, 230), anchor="ms")
        return img
    # hero: logo, title, text, players
    logo(img, g, (sx(18), sy(222)), 92)
    d.text((sx(16), sy(279)), g["title"], font=F_TITLE(), fill=(250, 250, 252), anchor="ls")
    y = sy(302)
    for line in g["text"]:
        d.text((sx(16), y), line, font=F_TEXT(), fill=(232, 232, 238), anchor="ls"); y += sy(15)
    icon_person(d, sx(16), sy(342), sx(11), (235, 235, 240))
    d.text((sx(34), sy(352)), g["players"], font=F_SMALL(), fill=(235, 235, 240), anchor="ls")
    # tiles: three across the bottom, the selected one with a white frame, a glow and a bar under it
    ty, th = sy(397), sy(106)
    tx = [sx(12), sx(310), sx(604)]; tw = sx(286)
    for i, gg in enumerate(GAMES):
        art = tile_art(gg, tw, th)
        if i == sel:
            glow = Image.new("RGBA", img.size, (0, 0, 0, 0)); gd = ImageDraw.Draw(glow)
            gd.rectangle((tx[i] - S * 6, ty - S * 6, tx[i] + tw + S * 6, ty + th + S * 6), fill=(255, 255, 255, 150))
            img.alpha_composite(glow.filter(ImageFilter.GaussianBlur(S * 9)))
        img.alpha_composite(art, (tx[i], ty))
        d = ImageDraw.Draw(img)
        if i == sel:
            d.rectangle((tx[i] - S * 2, ty - S * 2, tx[i] + tw + S * 2, ty + th + S * 2), outline=(255, 255, 255), width=S * 3)
            d.rectangle((tx[i], ty + th + S * 7, tx[i] + tw, ty + th + S * 9), fill=(250, 250, 250))
        else:
            d.rectangle((tx[i], ty, tx[i] + tw, ty + th), outline=(255, 255, 255, 60), width=S)
    return img


if __name__ == "__main__":
    pages = [page(0), page(1), page(2), page(0, starting=True)]
    for n, p in enumerate(pages, 1):
        small = p.resize((W, H), Image.LANCZOS)
        small.convert("RGB").save(os.path.join(OUT, "page%d.png" % n))
        small.putalpha(255)
        open(os.path.join(OUT, "page%d.rgba" % n), "wb").write(small.tobytes())
    print("pages written to", OUT)
