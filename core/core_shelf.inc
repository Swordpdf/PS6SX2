// ---------------------------------------------------------------------------------------------------------------
// core33: the shelf (ps6sx2 phase E; swordpdf 12-12: "you forgot the sx2 shelf. we already have the code for it, it doesnt
// have to be exactly the same, just make it lighter"). PS5SX2's shelf, lighter: drawn on the CPU (shelf_draw.h) as 640x448
// "TVF1" frames on the frame connection; while it is up the GS stream's port is closed (s_gss_block), so the module, which
// drops frames while its GS draws, shows them. The games are PS5SX2's own scan of /data/PCSX2/games and its serial reader
// (frontend/fe_games.cpp); the covers are PS5SX2's (/data/PCSX2/covers: <serial>, <file name> or <title> .jpg/.png, or
// beside the disc), a PS2 case with the title for a game without one.
// Opened by the console's screen turning on (X on PS6SX2 in the game) and by L2 + down held 1 s in a game. Left / right choose
// (L1 / R1: the first / the last), X plays: the game in the PS2 resumes (or starts, the first time); another disc goes in and
// the PS2 starts over (ChangeDisc + Reset, only from pause, on the EE thread: the main loop). L2 + R2 + touchpad (the module's)
// still goes back to the game's Games page.
#include "CDVD/CDVDcommon.h"
#include "fe_games.h"
#include "shelf_draw.h"
#include <unordered_map>

#define SHELF_DIR CORE_DIR "/shelf"
#define SHELF_GAMES "/data/PCSX2/games"
#define SHELF_COVERS "/data/PCSX2/covers/"

static std::mutex s_sh_mu; // the list, the choice, the disc, the note
static std::vector<shelf::Game> s_sh_games;
static int s_sh_sel = 0;
static std::string s_sh_disc, s_sh_note; // the disc in the PS2 (game.txt's, or the last one put in)
static std::atomic<bool> s_shelf{false}, s_screen_on{false}, s_sh_dirty{true}, s_vm_ran{false};
static std::atomic<int> s_play_req{-1}, s_sh_gen{0}, s_sh_play_pending{-1};
static uint32_t s_sh_mask = 0, s_sh_prev = 0, s_game_mask = 0; // the pad reader's own
static double s_sh_rep_t = 0;

static std::string sh_cover(const fe::GameInfo& g, const std::string& serial)
{
	static const char* const ext[] = {".jpg", ".png", ".jpeg", ".JPG", ".PNG"};
	std::vector<std::string> bases;
	if (!serial.empty())
		bases.push_back(SHELF_COVERS + serial);
	bases.push_back(SHELF_COVERS + g.stem);
	if (!g.title.empty())
		bases.push_back(SHELF_COVERS + g.title);
	const size_t slash = g.path.rfind('/');
	if (slash != std::string::npos)
		bases.push_back(g.path.substr(0, slash + 1) + g.stem);
	for (const std::string& b : bases)
		for (const char* e : ext)
		{
			struct stat st;
			const std::string p = b + e;
			if (stat(p.c_str(), &st) == 0 && st.st_size > 0)
				return p;
		}
	return {};
}

// the shelf thread's: each open lists the folder again; a game's serial and covers are read once
static void sh_scan()
{
	const double t0 = now_s();
	static std::unordered_map<std::string, shelf::Game> cache;
	const std::vector<fe::GameInfo> found = fe::ScanGames({SHELF_GAMES}, true);
	std::vector<shelf::Game> list;
	int covers = 0, fresh = 0;
	for (const fe::GameInfo& gi : found)
	{
		auto it = cache.find(gi.path);
		if (it == cache.end())
		{
			shelf::Game g;
			g.path = gi.path, g.stem = gi.stem, g.title = gi.title, g.region = gi.region;
			g.serial = fe::ReadSerial(gi.path);
			shelf::prepare(g, sh_cover(gi, g.serial));
			it = cache.emplace(gi.path, std::move(g)).first;
			fresh++;
		}
		else if (!it->second.cover) // core34: a cover put in since (a PS5SX2 download, a file copied in) shows at the next open
		{
			const std::string cp = sh_cover(gi, it->second.serial);
			if (!cp.empty())
			{
				shelf::prepare(it->second, cp);
				fresh++;
			}
		}
		covers += it->second.cover ? 1 : 0;
		list.push_back(it->second);
	}
	std::lock_guard<std::mutex> g(s_sh_mu);
	const std::string was = s_sh_sel >= 0 && s_sh_sel < static_cast<int>(s_sh_games.size()) ? s_sh_games[static_cast<size_t>(s_sh_sel)].path : std::string();
	s_sh_games.swap(list);
	s_sh_sel = 0;
	for (size_t i = 0; i < s_sh_games.size(); i++) // the disc in the PS2 first, else the one chosen before
		if (s_sh_games[i].path == was)
			s_sh_sel = static_cast<int>(i);
	for (size_t i = 0; i < s_sh_games.size(); i++)
		if (s_sh_games[i].path == s_sh_disc)
			s_sh_sel = static_cast<int>(i);
	live("[ps6core] shelf: %zu games (%d with covers, %d read now) in %.0f ms\n", s_sh_games.size(), covers, fresh, (now_s() - t0) * 1000.0);
}

static void sh_send(const uint32_t* px)
{
	static uint32_t seq = 0x50000000u;
	struct
	{
		uint32_t magic;
		uint16_t w, h;
		uint32_t seq, bytes;
	} __attribute__((packed)) hdr = {0x31465654u, static_cast<uint16_t>(shelf::W), static_cast<uint16_t>(shelf::H), seq++, shelf::BYTES};
	std::lock_guard<std::mutex> g(s_send_mu);
	const int fd = s_conn_fd.load();
	if (fd >= 0 && send_all(fd, &hdr, sizeof(hdr)))
		(void)send_all(fd, px, shelf::BYTES);
}

static void* shelf_thread(void*)
{
	std::vector<uint32_t> canvas(static_cast<size_t>(shelf::W) * shelf::H);
	bool assets = false;
	int gen = -1;
	double sent_t = 0.0, open_t = 0.0;
	for (;;)
	{
		if (!s_shelf.load() || !s_screen_on.load() || s_conn_fd.load() < 0)
		{
			usleep(20000);
			continue;
		}
		if (!assets)
		{
			assets = true;
			const bool bg = shelf::load_bg(SHELF_DIR "/bg.rgba"), font = shelf::load_font(SHELF_DIR "/Roboto-Regular.ttf");
			live("[ps6core] shelf: background %s, font %s\n", bg ? "loaded" : "missing (a plain one)", font ? "loaded" : "missing (no text)");
		}
		if (gen != s_sh_gen.load())
		{
			gen = s_sh_gen.load();
			sh_scan();
			s_sh_dirty = true;
			open_t = now_s();
		}
		// the GS stream lets go first: the module drops these frames while its GS still draws
		if (s_gss_fd.load() >= 0 && now_s() - open_t < 2.0)
		{
			usleep(5000);
			continue;
		}
		const int play = s_sh_play_pending.load();
		bool drawn = false;
		if (play >= 0 || s_sh_dirty.exchange(false))
		{
			std::lock_guard<std::mutex> g(s_sh_mu);
			shelf::View v;
			v.games = &s_sh_games, v.sel = s_sh_sel, v.disc = s_sh_disc, v.vm_ran = s_vm_ran.load(), v.note = s_sh_note, v.starting = play;
			shelf::render(canvas.data(), v);
			drawn = true;
		}
		const double t = now_s();
		if (drawn || t - sent_t >= 0.5) // and again every half second (a frame the module dropped is not lost)
		{
			sh_send(canvas.data());
			sent_t = t;
		}
		if (play >= 0)
		{
			live("[ps6core] shelf: X on game %d\n", play + 1);
			s_sh_play_pending = -1;
			s_shelf = false; // the "Starting" frame stays on the screen until the GS stream is back
			s_play_req = play;
		}
		usleep(8000);
	}
	return nullptr;
}

// the pad reader's: the console's screen turned on, or L2 + down held in a game. `held`: buttons down now, ignored until let go
static void shelf_open(const char* why, uint32_t held)
{
	s_sh_mask = held, s_sh_prev = held, s_sh_rep_t = 0.0;
	s_gss_block = true;
	s_console_req = 0; // the PS2 pauses (at its next vsync; nothing to do when it already is)
	PadMsg z{};
	z.lx = z.ly = z.rx = z.ry = 0x80;
	pad_apply(z);
	{
		std::lock_guard<std::mutex> g(s_sh_mu);
		s_sh_note.clear();
	}
	s_sh_gen.fetch_add(1);
	s_sh_dirty = true;
	if (!s_shelf.exchange(true))
		live("[ps6core] shelf: open (%s)\n", why);
}

static void shelf_pad(uint32_t b)
{
	s_sh_mask &= b;
	const uint32_t on = b & ~s_sh_mask, pressed = on & ~s_sh_prev;
	s_sh_prev = on;
	if (s_sh_play_pending.load() >= 0)
		return;
	const double t = now_s();
	int step = 0;
	if (pressed & 0x80u)
		step = -1, s_sh_rep_t = t + 0.40;
	else if (pressed & 0x20u)
		step = 1, s_sh_rep_t = t + 0.40;
	else if ((on & 0xa0u) && t >= s_sh_rep_t) // held: again every ~0.12 s after 0.4 s
		step = (on & 0x80u) ? -1 : 1, s_sh_rep_t = t + 0.12;
	std::lock_guard<std::mutex> g(s_sh_mu);
	const int n = static_cast<int>(s_sh_games.size());
	if (!n)
		return;
	int ns = s_sh_sel + step;
	if (pressed & 0x400u)
		ns = 0;
	if (pressed & 0x800u)
		ns = n - 1;
	ns = std::clamp(ns, 0, n - 1);
	if (ns != s_sh_sel)
	{
		s_sh_sel = ns;
		s_sh_note.clear();
		s_sh_dirty = true;
	}
	if (pressed & 0x4000u)
	{
		s_game_mask = b; // the X (and anything else held) is not the game's until let go
		s_sh_play_pending = s_sh_sel;
		s_sh_dirty = true;
	}
}

// the main loop's (the EE thread), with the PS2 paused
static void shelf_play_on_cpu_thread(int idx)
{
	std::string path, title, disc;
	{
		std::lock_guard<std::mutex> g(s_sh_mu);
		if (idx >= 0 && idx < static_cast<int>(s_sh_games.size()))
			path = s_sh_games[static_cast<size_t>(idx)].path, title = s_sh_games[static_cast<size_t>(idx)].title;
		disc = s_sh_disc;
	}
	if (path.empty())
	{
		s_shelf = true;
		s_sh_dirty = true;
		return;
	}
	if (path != disc)
	{
		live("[ps6core] shelf: %s - the disc goes in, the PS2 starts over\n", title.c_str());
		if (!VMManager::ChangeDisc(CDVD_SourceType::Iso, path))
		{
			live("[ps6core] shelf: that disc would not go in - back to the shelf\n");
			{
				std::lock_guard<std::mutex> g(s_sh_mu);
				s_sh_note = "That disc could not be read";
			}
			s_sh_dirty = true;
			s_shelf = true;
			return;
		}
		VMManager::Reset(); // paused: at once
		{
			std::lock_guard<std::mutex> g(s_sh_mu);
			s_sh_disc = path;
		}
		if (FILE* f = fopen(CORE_DIR "/game.txt", "w")) // the next core start has it in
		{
			fprintf(f, "%s\n", path.c_str());
			fclose(f);
		}
	}
	else
		live("[ps6core] shelf: %s - %s\n", title.c_str(), s_vm_ran.load() ? "resuming" : "starting");
	s_gss_new = true; // a fresh GS header for the module
	s_gss_block = false; // the GS stream's port opens again: the module connects within 2 s
	VMManager::SetPaused(false);
}
