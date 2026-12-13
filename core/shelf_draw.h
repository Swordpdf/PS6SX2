// shelf_draw.h - ps6sx2 core33: the shelf's drawing, on the CPU (no emulator code here, so the PC test harness draws the same
// frames). PS5SX2's shelf made lighter: a row of covers on a shelf, the chosen one large with a glow and a reflection, its
// title, serial and region under it. Frames are 640x448 RGBA8 (what the in-game console's screen takes), shown at 16:9: the
// layout is in 1280x720 units and every drawing call scales x by 0.5 and y by 448/720.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "third_party/stb_image.h"
#define STB_IMAGE_RESIZE_STATIC
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "third_party/stb_image_resize2.h"
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace shelf
{
static constexpr int W = 640, H = 448;
static constexpr unsigned BYTES = W * H * 4;
static constexpr float KX = 640.0f / 1280.0f, KY = 448.0f / 720.0f;
static inline int px(float lx) { return static_cast<int>(lrintf(lx * KX)); }
static inline int py(float ly) { return static_cast<int>(lrintf(ly * KY)); }
static inline uint32_t rgb(int r, int g, int b) { return static_cast<uint32_t>(r) | static_cast<uint32_t>(g) << 8 | static_cast<uint32_t>(b) << 16; }

// covers: the chosen one and the others, in pixels (264x378 and 176x252 in layout units: a PS2 case's 0.7)
static constexpr int BIG_W = 132, BIG_H = 235, SMALL_W = 88, SMALL_H = 157;
static constexpr float BASE_LY = 520.0f; // the shelf: the covers stand on it

struct Img
{
	int w = 0, h = 0;
	std::vector<uint32_t> px; // R | G << 8 | B << 16 | A << 24 (RGBA8 in memory)
};
struct Game
{
	std::string path, stem, title, region, serial;
	Img big, small;
	bool cover = false;
};
struct View
{
	const std::vector<Game>* games = nullptr;
	int sel = 0;
	std::string disc; // the disc in the PS2
	bool vm_ran = false; // the PS2 has run it (it is paused, not new)
	std::string note; // a one-off line (a disc that would not go in)
	int starting = -1; // >= 0: the "Starting" frame for that game
};

static bool read_file(const char* path, std::vector<uint8_t>& out, size_t max = 64u << 20)
{
	const int fd = open(path, O_RDONLY);
	if (fd < 0)
		return false;
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size <= 0 || static_cast<size_t>(st.st_size) > max)
	{
		close(fd);
		return false;
	}
	out.resize(static_cast<size_t>(st.st_size));
	size_t got = 0;
	while (got < out.size())
	{
		const ssize_t r = read(fd, out.data() + got, out.size() - got);
		if (r <= 0)
			break;
		got += static_cast<size_t>(r);
	}
	close(fd);
	return got == out.size();
}

static inline void blend(uint32_t& d, uint32_t c, uint32_t a)
{
	if (!a)
		return;
	if (a >= 255)
	{
		d = (c & 0xffffffu) | 0xff000000u;
		return;
	}
	const uint32_t ia = 255 - a;
	const uint32_t r = ((d & 255) * ia + (c & 255) * a) / 255, g = ((d >> 8 & 255) * ia + (c >> 8 & 255) * a) / 255,
				   b = ((d >> 16 & 255) * ia + (c >> 16 & 255) * a) / 255;
	d = r | g << 8 | b << 16 | 0xff000000u;
}
static void fill(uint32_t* c, int cw, int ch, int x, int y, int w, int h, uint32_t col, uint32_t a)
{
	for (int j = std::max(0, y); j < std::min(ch, y + h); j++)
		for (int i = std::max(0, x); i < std::min(cw, x + w); i++)
			blend(c[j * cw + i], col, a);
}
static void outline(uint32_t* c, int x, int y, int w, int h, uint32_t col, uint32_t a)
{
	fill(c, W, H, x, y, w, 1, col, a);
	fill(c, W, H, x, y + h - 1, w, 1, col, a);
	fill(c, W, H, x, y + 1, 1, h - 2, col, a);
	fill(c, W, H, x + w - 1, y + 1, 1, h - 2, col, a);
}

// ---- text (stb_truetype; the font is PCSX2's Roboto-Regular, a bold look by drawing twice) ----
struct Font
{
	stbtt_fontinfo info;
	std::vector<uint8_t> bytes;
	bool ok = false;
};
static Font g_font;
static bool load_font(const char* path)
{
	g_font.ok = read_file(path, g_font.bytes, 16u << 20) &&
				stbtt_InitFont(&g_font.info, g_font.bytes.data(), stbtt_GetFontOffsetForIndex(g_font.bytes.data(), 0)) != 0;
	return g_font.ok;
}
static uint32_t utf8(const char*& s)
{
	const unsigned char c = static_cast<unsigned char>(*s++);
	if (c < 0x80)
		return c;
	int n = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : c >= 0xc0 ? 1 : 0;
	if (!n)
		return 0xfffd;
	uint32_t cp = n == 3 ? (c & 7u) : n == 2 ? (c & 15u) : (c & 31u);
	while (n-- > 0 && (static_cast<unsigned char>(*s) & 0xc0) == 0x80)
		cp = cp << 6 | (static_cast<unsigned char>(*s++) & 0x3fu);
	return cp;
}
// width in pixels of `s` at `size` (a pixel height in layout units)
static float text_w(const char* s, float size)
{
	if (!g_font.ok)
		return 0.0f;
	const float sx = stbtt_ScaleForPixelHeight(&g_font.info, size) * KX;
	float w = 0.0f;
	uint32_t prev = 0;
	for (const char* p = s; *p;)
	{
		const uint32_t cp = utf8(p);
		int adv, lsb;
		stbtt_GetCodepointHMetrics(&g_font.info, static_cast<int>(cp), &adv, &lsb);
		if (prev)
			w += stbtt_GetCodepointKernAdvance(&g_font.info, static_cast<int>(prev), static_cast<int>(cp)) * sx;
		w += adv * sx;
		prev = cp;
	}
	return w;
}
// `s` cut to `max_lw` layout units with an ellipsis
static std::string fit(const std::string& s, float size, float max_lw)
{
	if (text_w(s.c_str(), size) <= max_lw * KX)
		return s;
	std::string t = s;
	while (!t.empty())
	{
		do
			t.pop_back();
		while (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xc0) == 0x80);
		if (!t.empty() && (static_cast<unsigned char>(t.back()) & 0xc0) == 0xc0)
			t.pop_back();
		const std::string u = t + "\xe2\x80\xa6";
		if (text_w(u.c_str(), size) <= max_lw * KX)
			return u;
	}
	return "\xe2\x80\xa6";
}
// draws `s` on a cw x ch picture: (lx, lbase) = the start (align 0), the middle (1) or the end (2) of its baseline, layout units
static void text(uint32_t* c, int cw, int ch, const char* s, float size, float lx, float lbase, uint32_t col, int align = 0,
	bool bold = false, uint32_t alpha = 255)
{
	if (!g_font.ok || !*s)
		return;
	const float base = stbtt_ScaleForPixelHeight(&g_font.info, size), sx = base * KX, sy = base * KY;
	float x = lx * KX;
	if (align)
		x -= text_w(s, size) * (align == 1 ? 0.5f : 1.0f);
	const int yb = static_cast<int>(lrintf(lbase * KY));
	static std::vector<uint8_t> gb;
	uint32_t prev = 0;
	for (const char* p = s; *p;)
	{
		const uint32_t cp = utf8(p);
		if (prev)
			x += stbtt_GetCodepointKernAdvance(&g_font.info, static_cast<int>(prev), static_cast<int>(cp)) * sx;
		int adv, lsb;
		stbtt_GetCodepointHMetrics(&g_font.info, static_cast<int>(cp), &adv, &lsb);
		for (int pass = 0; pass < (bold ? 2 : 1); pass++)
		{
			const float xx = x + pass * 0.45f;
			const int ix = static_cast<int>(floorf(xx));
			const float fx = xx - static_cast<float>(ix);
			int x0, y0, x1, y1;
			stbtt_GetCodepointBitmapBoxSubpixel(&g_font.info, static_cast<int>(cp), sx, sy, fx, 0.0f, &x0, &y0, &x1, &y1);
			const int gw = x1 - x0, gh = y1 - y0;
			if (gw <= 0 || gh <= 0)
				continue;
			gb.assign(static_cast<size_t>(gw) * gh, 0);
			stbtt_MakeCodepointBitmapSubpixel(&g_font.info, gb.data(), gw, gh, gw, sx, sy, fx, 0.0f, static_cast<int>(cp));
			for (int j = 0; j < gh; j++)
			{
				const int y = yb + y0 + j;
				if (y < 0 || y >= ch)
					continue;
				for (int i = 0; i < gw; i++)
				{
					const int xp = ix + x0 + i;
					if (xp >= 0 && xp < cw)
						blend(c[y * cw + xp], col, gb[static_cast<size_t>(j) * gw + i] * alpha / 255);
				}
			}
		}
		x += adv * sx;
		prev = cp;
	}
}

// ---- covers ----
static bool load_img(const std::string& path, Img& out)
{
	std::vector<uint8_t> f;
	if (!read_file(path.c_str(), f, 32u << 20))
		return false;
	int w = 0, h = 0, n = 0;
	unsigned char* p = stbi_load_from_memory(f.data(), static_cast<int>(f.size()), &w, &h, &n, 4);
	if (!p)
		return false;
	out.w = w, out.h = h;
	out.px.resize(static_cast<size_t>(w) * h);
	std::memcpy(out.px.data(), p, static_cast<size_t>(w) * h * 4);
	stbi_image_free(p);
	return true;
}
static void resize(const Img& in, Img& out, int w, int h)
{
	out.w = w, out.h = h;
	out.px.assign(static_cast<size_t>(w) * h, 0xff000000u);
	stbir_resize_uint8_srgb(reinterpret_cast<const unsigned char*>(in.px.data()), in.w, in.h, 0, reinterpret_cast<unsigned char*>(out.px.data()), w, h, 0,
		STBIR_RGBA);
	for (uint32_t& v : out.px)
		v |= 0xff000000u;
}
// a game without a cover: a dark PS2 case with the black "PlayStation 2" band and its title
static void placeholder(Img& out, int w, int h, const std::string& title)
{
	out.w = w, out.h = h;
	out.px.resize(static_cast<size_t>(w) * h);
	for (int y = 0; y < h; y++)
	{
		const float t = static_cast<float>(y) / static_cast<float>(h - 1);
		const uint32_t c = rgb(static_cast<int>(46 - 30 * t), static_cast<int>(38 - 25 * t), static_cast<int>(100 - 62 * t)) | 0xff000000u;
		for (int x = 0; x < w; x++)
			out.px[static_cast<size_t>(y) * w + x] = c;
	}
	const int band = h * 11 / 100;
	fill(out.px.data(), w, h, 0, 0, w, band, rgb(8, 8, 12), 255);
	const float lw = w / KX, lh = h / KY; // the case in layout units
	text(out.px.data(), w, h, "PlayStation 2", lh * 0.062f, lw * 0.08f, (band / KY) * 0.72f, rgb(235, 235, 240), 0, true);
	// the title, word-wrapped into up to 4 lines across the middle
	const float size = lw * 0.105f;
	std::vector<std::string> lines;
	std::string cur;
	const float maxw = lw * 0.84f;
	size_t i = 0;
	while (i <= title.size() && lines.size() < 4)
	{
		const size_t sp = title.find(' ', i);
		const std::string word = title.substr(i, sp == std::string::npos ? std::string::npos : sp - i);
		const std::string tryline = cur.empty() ? word : cur + " " + word;
		if (!cur.empty() && text_w(tryline.c_str(), size) > maxw * KX)
		{
			lines.push_back(cur);
			cur = word;
		}
		else
			cur = tryline;
		if (sp == std::string::npos)
			break;
		i = sp + 1;
	}
	if (!cur.empty() && lines.size() < 4)
		lines.push_back(cur);
	const float lineh = size * 1.18f;
	float y = lh * 0.5f - lineh * (static_cast<float>(lines.size()) - 1.0f) * 0.5f + size * 0.35f;
	for (const std::string& l : lines)
	{
		const std::string f = fit(l, size, maxw);
		text(out.px.data(), w, h, f.c_str(), size, lw * 0.5f, y, rgb(245, 244, 252), 1, true);
		y += lineh;
	}
	fill(out.px.data(), w, h, w / 10, h - h / 9, w - w / 5, std::max(1, h / 120), rgb(185, 164, 255), 150);
}
static void prepare(Game& g, const std::string& cover_path)
{
	Img src;
	g.cover = !cover_path.empty() && load_img(cover_path, src) && src.w > 8 && src.h > 8;
	if (g.cover)
	{
		resize(src, g.big, BIG_W, BIG_H);
		resize(src, g.small, SMALL_W, SMALL_H);
	}
	else
	{
		placeholder(g.big, BIG_W, BIG_H, g.title);
		placeholder(g.small, SMALL_W, SMALL_H, g.title);
	}
}
static void blit(uint32_t* c, const Img& im, int x0, int y0, int dim)
{
	for (int j = 0; j < im.h; j++)
	{
		const int y = y0 + j;
		if (y < 0 || y >= H)
			continue;
		for (int i = 0; i < im.w; i++)
		{
			const int x = x0 + i;
			if (x < 0 || x >= W)
				continue;
			const uint32_t s = im.px[static_cast<size_t>(j) * im.w + i];
			uint32_t col = s & 0xffffffu;
			if (dim < 256)
				col = rgb(static_cast<int>((col & 255) * dim >> 8), static_cast<int>((col >> 8 & 255) * dim >> 8), static_cast<int>((col >> 16 & 255) * dim >> 8));
			blend(c[y * W + x], col, s >> 24);
		}
	}
}
static void reflect(uint32_t* c, const Img& im, int x0, int ytop, int strength)
{
	const int rh = im.h * 17 / 100;
	for (int r = 0; r < rh; r++)
	{
		const int y = ytop + r;
		if (y < 0 || y >= H)
			break;
		const uint32_t a = static_cast<uint32_t>(strength * (rh - r) / rh);
		const uint32_t* src = &im.px[static_cast<size_t>(im.h - 1 - r) * im.w];
		for (int i = 0; i < im.w; i++)
		{
			const int x = x0 + i;
			if (x >= 0 && x < W)
				blend(c[y * W + x], src[i], a);
		}
	}
}
static void glow(uint32_t* c, int x0, int y0, int w, int h, uint32_t col)
{
	for (int k = 10; k >= 2; k--)
	{
		const uint32_t a = static_cast<uint32_t>(60 * (11 - k) * (11 - k) / 100);
		outline(c, x0 - k, y0 - k, w + 2 * k, h + 2 * k, col, a);
	}
	outline(c, x0 - 1, y0 - 1, w + 2, h + 2, rgb(255, 255, 255), 235);
}

// ---- the frame ----
static Img g_bg; // 640x448, drawn on the PC (shelf/bg.rgba): PS5SX2's waves, the logo, the shelf's light and the button hints
static bool load_bg(const char* path)
{
	std::vector<uint8_t> b;
	if (!read_file(path, b, BYTES + 1) || b.size() != BYTES)
		return false;
	g_bg.w = W, g_bg.h = H;
	g_bg.px.resize(static_cast<size_t>(W) * H);
	std::memcpy(g_bg.px.data(), b.data(), BYTES);
	return true;
}
static void render(uint32_t* c, const View& v)
{
	if (g_bg.w == W && g_bg.h == H)
		std::memcpy(c, g_bg.px.data(), BYTES);
	else
		for (int y = 0; y < H; y++)
			for (int x = 0; x < W; x++)
				c[y * W + x] = rgb(30 - y * 18 / H, 24 - y * 14 / H, 70 - y * 40 / H) | 0xff000000u;
	const uint32_t white = rgb(248, 248, 252), soft = rgb(204, 198, 232), lav = rgb(185, 164, 255);
	const std::vector<Game>& gs = *v.games;
	const int n = static_cast<int>(gs.size());
	if (!n)
	{
		text(c, W, H, "No games yet", 40, 640, 330, white, 1, true);
		text(c, W, H, "Put .iso, .chd or .cso discs in /data/PCSX2/games", 24, 640, 374, soft, 1);
		return;
	}
	const int sel = std::clamp(v.sel, 0, n - 1);
	const int base = py(BASE_LY);
	static const int off[3] = {0, 252, 452};
	for (int d = 2; d >= 1; d--)
		for (int sg = -1; sg <= 1; sg += 2)
		{
			const int i = sel + sg * d;
			if (i < 0 || i >= n)
				continue;
			const Img& im = gs[static_cast<size_t>(i)].small;
			const int x0 = px(640.0f + static_cast<float>(sg * off[d])) - im.w / 2, y0 = base - im.h;
			reflect(c, im, x0, base + 2, d == 1 ? 46 : 30);
			blit(c, im, x0, y0, d == 1 ? 165 : 120);
		}
	const Game& g = gs[static_cast<size_t>(sel)];
	{
		const int x0 = px(640.0f) - g.big.w / 2, y0 = base - g.big.h;
		glow(c, x0, y0, g.big.w, g.big.h, lav);
		reflect(c, g.big, x0, base + 2, 70);
		blit(c, g.big, x0, y0, 256);
	}
	const std::string title = fit(g.title.empty() ? g.stem : g.title, 38, 1100);
	text(c, W, H, title.c_str(), 38, 640, 604, white, 1, true);
	std::string sub = g.serial;
	if (!g.region.empty())
		sub += (sub.empty() ? "" : "   \xc2\xb7   ") + g.region;
	text(c, W, H, sub.c_str(), 22, 640, 638, soft, 1);
	const bool in_ps2 = !v.disc.empty() && g.path == v.disc;
	std::string status;
	uint32_t scol = lav;
	if (!v.note.empty())
		status = v.note, scol = rgb(255, 150, 150);
	else if (in_ps2 && v.vm_ran)
		status = "Paused   \xc2\xb7   X resumes it";
	else if (v.vm_ran)
		status = "X starts it   \xc2\xb7   the paused game ends";
	text(c, W, H, status.c_str(), 21, 640, 668, scol, 1);
	char cnt[32];
	std::snprintf(cnt, sizeof(cnt), "%d / %d", sel + 1, n);
	text(c, W, H, cnt, 22, 1236, 66, soft, 2);
	if (v.starting >= 0 && v.starting < n)
	{
		for (uint32_t* p = c; p < c + W * H; p++)
			blend(*p, rgb(6, 5, 16), 165);
		for (int y = py(282); y < py(418); y++) // a dark band behind the words, soft at its edges
		{
			const int e = std::min(y - py(282), py(418) - 1 - y);
			fill(c, W, H, 0, y, W, 1, rgb(8, 6, 20), static_cast<uint32_t>(std::min(215, 60 + e * 26)));
		}
		const Game& s = gs[static_cast<size_t>(v.starting)];
		const bool resume = !v.disc.empty() && s.path == v.disc && v.vm_ran;
		text(c, W, H, resume ? "Resuming" : "Starting", 30, 640, 330, lav, 1, true);
		const std::string t = fit(s.title.empty() ? s.stem : s.title, 46, 1150);
		text(c, W, H, t.c_str(), 46, 640, 392, white, 1, true);
	}
}
} // namespace shelf
