// ps6sx2 step 4c (2026-12-11, AI-assisted): the PS5SX2 core as a PAYLOAD (an ELF the console's ELF loader runs as
// its own process), not as the app. One job: boot the PS2 BIOS (the player's own dump in /data/PCSX2/bios), or the disc image named in /data/ps6core/game.txt, with
// the software renderer and send the shown frames over TCP in the ps6sx2 frame format (16-byte header "TVF1" +
// 640x448 RGBA) to whoever connects to TCP port 9131 (the PC viewer, later the in-game TV module). No VideoOut, pad 1 from the TV side's
// pad messages (step 5) or /data/ps6core/press.txt (a test aid), no audio output (sceAudioOutOpen is wrapped to fail), no app services.
//
// Safety (the 4b probe's lessons):
// - a payload's threads run FIFO at priority 700 and only on the system's CPUs; three busy FIFO threads there locked
//   the console's system side out. Every thread this payload starts is moved to round-robin at the lowest priority
//   (767), so the system's own threads always come first; only the watchdog keeps the loader's priority.
// - the software renderer gets no extra threads: the busy threads are the EE (this thread) and the GS thread.
// - the watchdog ends the process after /data/ps6core/seconds.txt seconds (default 120) or when /data/ps6core/stop
//   appears, whatever the emulator is doing.
// - code memory: plain mmap RWX (4b2: runs in a payload); PS5SX2's JIT shared memory runs nothing in a payload.

#include <algorithm>
#include <atomic>
#include <mutex>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/cpuset.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/resource.h>
#include <ctime>
#include <netinet/in.h>
#include <netinet/tcp.h> // core31: TCP_NODELAY
#include <poll.h> // core33: the GS port closes while the shelf is up
#include <arpa/inet.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdarg>

#include "common/Error.h"
#include "common/MemorySettingsInterface.h"
#include "Config.h"
#include "Host.h"
#include "Memory.h"
#include "R5900.h"
#include "VMManager.h"
#include "GS/GS.h"
#include "GS/GSState.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include <condition_variable>
#include <vector>
#include "PerformanceMetrics.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"

extern "C" int sceKernelReserveVirtualRange(void** addr, unsigned long long len, int flags, unsigned long long align);
extern "C" int sceKernelGetCurrentCpu(void);

#define CORE_DIR "/data/ps6core"

static double now_s()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
static double s_t0;
extern std::atomic<int> g_orbis_overlay_mode; // GSRenderer.cpp: -1 = live.ini decides, 0 = no FPS/perf box
static int s_sock_fd = -1; // the ELF loader's connection (the payload's first stdout)
static MemorySettingsInterface s_base_si; // the settings' base layer (the live settings change it)
static void live(const char* fmt, ...)
{
	char b[512];
	va_list ap;
	va_start(ap, fmt);
	const int n = vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	fputs(b, stdout);
	fflush(stdout);
	if (s_sock_fd >= 0 && n > 0)
		(void)!write(s_sock_fd, b, static_cast<size_t>(n < (int)sizeof(b) ? n : (int)sizeof(b) - 1));
}

// ---------------------------------------------------------------------------------------------------------------
// Threads: every thread the core starts runs round-robin at the lowest priority (linker --wrap=pthread_create).
extern "C" int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);

static int s_prio = 767; // opts.txt prio= (700..767) for tests; 767 = the lowest
static int s_ee_prio = 767; // opts.txt eeprio= (700..767): the EE (main) thread only; default = prio
static int lower_self(const char* who, int prio = -1)
{
	sched_param sp{};
	sp.sched_priority = prio >= 0 ? prio : s_prio;
	int rc = pthread_setschedparam(pthread_self(), SCHED_RR, &sp);
	if (rc != 0)
	{
		sp.sched_priority = 0;
		rc = pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
	}
	int pol = -1;
	sched_param now{};
	pthread_getschedparam(pthread_self(), &pol, &now);
	static std::atomic<int> s_logged{0};
	if (s_logged.fetch_add(1) < 24)
		printf("[ps6core] thread %s: policy %d priority %d (rc %d) cpu %d\n", who, pol, now.sched_priority, rc,
			sceKernelGetCurrentCpu());
	return rc;
}

// ProsperoAudio.cpp's output thread (weak hook, called as it starts): it mostly blocks in sceAudioOutOutput and must not
// wait behind the emulator's busy threads, so it gets the loader's priority back (FIFO 700, as the frame sender keeps).
extern "C" void orbis_audio_thread_begin()
{
	sched_param sp{};
	sp.sched_priority = 700;
	const int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
	live("[ps6core] sound: the audio output thread runs at FIFO 700 (rc %d) on cpu %d\n", rc, sceKernelGetCurrentCpu());
}

struct start_box
{
	void* (*fn)(void*);
	void* arg;
};
static void* lowered_start(void* p)
{
	start_box b = *static_cast<start_box*>(p);
	delete static_cast<start_box*>(p);
	lower_self("new");
	return b.fn(b.arg);
}
extern "C" int __wrap_pthread_create(pthread_t* t, const pthread_attr_t* a, void* (*fn)(void*), void* arg)
{
	start_box* b = new start_box{fn, arg};
	const int rc = __real_pthread_create(t, a, lowered_start, b);
	if (rc != 0)
		delete b;
	return rc;
}

// ---------------------------------------------------------------------------------------------------------------
// Memory: PS5SX2's mmap shim, JIT shared memory and pool helpers are left out of this link (orbis-shims mmapshim.o,
// orbismem.o); these take their place. mmap is the kernel's own.
extern "C" int orbis_reserve_range(void** addr, unsigned long long len)
{
	return sceKernelReserveVirtualRange(addr, len, 0, 0);
}
extern "C" void* orbis_alloc_jit(unsigned long long len)
{
	void* want = reinterpret_cast<void*>(0x900000000ull);
	void* p = mmap(want, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
	printf("[ps6core] code memory %llu MiB RWX at %p (%s)\n", len >> 20, p == MAP_FAILED ? nullptr : p,
		p == MAP_FAILED ? strerror(errno) : "ok");
	fflush(stdout);
	return p == MAP_FAILED ? nullptr : p;
}
extern "C" void* orbis_alloc_pool(unsigned long long len)
{
	void* p = mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	return p == MAP_FAILED ? nullptr : p;
}

// ---------------------------------------------------------------------------------------------------------------
// Frames out: the software renderer's GSDeviceOrbis::PresentRect calls this on the GS thread. The newest frame is
// scaled into 640x448 RGBA (alpha forced opaque) when the sender is free and at most 30 times a second; the sender
// thread writes it to the socket.
static constexpr int kW = 640, kH = 448;
static constexpr unsigned kBytes = kW * kH * 4;
static uint32_t* s_frame = nullptr;
static std::atomic<int> s_frame_state{0}; // 0 free, 1 being written by the GS thread, 2 ready to send
static double s_last_frame_t = 0.0;
static std::atomic<unsigned long long> s_presented{0}, s_sent{0}, s_dropped{0};
static std::atomic<int> s_src_w{0}, s_src_h{0};
static std::atomic<unsigned> s_last_lit{0};          // lit samples (rgb != 0) in the last frame looked at, of 4096
static std::atomic<unsigned long long> s_lit_frames{0}; // frames with any lit sample
static std::atomic<double> s_first_lit_t{0.0};

// The software renderer's frame skip (pcsx2/GS/Renderers/SW/GSRendererSW.cpp): mode from opts.txt skip=, the shown
// picture hidden while it belongs to a skipped frame, and its counters. All on the GS thread.
extern "C" int g_ps6_frameskip = 2;
extern "C" int g_ps6_hide_present = 0;
extern "C" int g_ps6_maxskip = 3;
extern "C" int g_ps6_sound = 1; // core_stubs.cpp's sceAudioOutOpen wrap lets the open through when set
extern "C" unsigned long long g_ps6_fs_stats[8] = {}; // + [6]/[7]: GS thread CPU ns on drawn / skipped frames
extern unsigned long long g_ps6_gif_bytes[4], g_ps6_gif_calls; // GS.cpp: bytes per GIF path (0 = PATH1, 1 = PATH2, 2 = PATH3, 3 = the other entry)
extern "C" int g_ps6_fastskip = 1; // GSState::FlushPrim drops a skipped frame's draws before their setup (live fastskip=)
static std::atomic<unsigned long long> s_hidden{0};
static std::atomic<unsigned long long> s_gs_cpu_ns{0}; // the GS thread's own CPU time (CLOCK_THREAD_CPUTIME_ID), at its last present
static std::atomic<int> s_gs_cpu_id{-1};
extern "C" void orbis_present_frame(const unsigned char* pixels, int w, int h, int pitch)
{
	s_presented.fetch_add(1, std::memory_order_relaxed);
	{
		struct timespec ts;
		if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
			s_gs_cpu_ns.store(static_cast<unsigned long long>(ts.tv_sec) * 1000000000ull + static_cast<unsigned long long>(ts.tv_nsec),
				std::memory_order_relaxed);
		s_gs_cpu_id.store(sceKernelGetCurrentCpu(), std::memory_order_relaxed);
	}
	if (g_ps6_hide_present)
	{
		s_hidden.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	s_src_w.store(w, std::memory_order_relaxed);
	s_src_h.store(h, std::memory_order_relaxed);
	if (!s_frame || !pixels || w <= 0 || h <= 0)
		return;
	{
		unsigned lit = 0;
		for (int i = 0; i < 4096; i++)
		{
			const int y = (i / 64) * h / 64, x = (i % 64) * w / 64;
			lit += (reinterpret_cast<const uint32_t*>(pixels + static_cast<size_t>(y) * pitch)[x] & 0x00ffffffu) != 0;
		}
		s_last_lit.store(lit, std::memory_order_relaxed);
		if (lit)
		{
			if (s_lit_frames.fetch_add(1, std::memory_order_relaxed) == 0)
				s_first_lit_t.store(now_s() - s_t0, std::memory_order_relaxed);
		}
	}
	const double t = now_s();
	if (t - s_last_frame_t < 1.0 / 30.0 - 0.006)
		return;
	int expect = 0;
	if (!s_frame_state.compare_exchange_strong(expect, 1, std::memory_order_acquire))
	{
		s_dropped.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	s_last_frame_t = t;
	static int xmap[kW], xmap_w = -1;
	if (xmap_w != w)
	{
		for (int x = 0; x < kW; x++)
			xmap[x] = x * w / kW;
		xmap_w = w;
	}
	for (int y = 0; y < kH; y++)
	{
		const uint32_t* src = reinterpret_cast<const uint32_t*>(pixels + static_cast<size_t>(y * h / kH) * pitch);
		uint32_t* dst = s_frame + static_cast<size_t>(y) * kW;
		for (int x = 0; x < kW; x++)
			dst[x] = src[xmap[x]] | 0xff000000u;
	}
	s_frame_state.store(2, std::memory_order_release);
}

static bool send_all(int s, const void* p, size_t n)
{
	const char* c = static_cast<const char*>(p);
	while (n)
	{
		const ssize_t k = send(s, c, n, 0);
		if (k <= 0)
			return false;
		c += k;
		n -= static_cast<size_t>(k);
	}
	return true;
}

static std::atomic<int> s_console_req{-1}; // -1 nothing, 0 off (pause), 1 on (fresh boot)
static std::mutex s_send_mu; // one sender at a time on the connection: frames and sound
// the TV side's connection ended (the pad reader saw it close): with no frames to send (gsstream) the sender would not notice
static std::atomic<bool> s_conn_gone{false};
static std::atomic<int> s_conn_fd{-1};
static std::atomic<bool> s_client_audio{false};
static std::atomic<unsigned long long> s_audio_sent{0}, s_audio_failed{0};

// Pad from the TV side (ps6sx2 step 5): the client (the in-game TV module while "playing") sends 16-byte messages on the
// frame connection: "TVP1", u32 PS5 ScePadData buttons, u8 lx ly rx ry l2 r2, 2 zero bytes. Mapped to pad 1 (a
// DualShock 2): the PS5 face buttons, d-pad, L1/R1/L3/R3 as they are, L2/R2 from the triggers, Options = Start, the
// touchpad click = Select, both sticks. Only changed values are set. Released when the connection ends.
struct PadMsg
{
	uint32_t magic, buttons;
	uint8_t lx, ly, rx, ry, l2, r2, zero[2];
};
static_assert(sizeof(PadMsg) == 16, "the pad message is 16 bytes");
static std::atomic<unsigned long long> s_pad_msgs{0}, s_pad_bad{0};
static std::atomic<unsigned> s_pad_buttons{0}, s_pad_sticks{0x80808080u}, s_pad_analog_presses{0};
static float s_pad_val[26];
static void pad_set(int bind, float v)
{
	if (s_pad_val[bind] == v)
		return;
	s_pad_val[bind] = v;
	Pad::SetControllerState(0, static_cast<u32>(bind), v);
}
static float axis_half(int v, bool positive) // 0..255, 128 = centre -> 0..1 for one direction, a small dead zone
{
	const float f = positive ? (v - 128) / 127.0f : (128 - v) / 128.0f;
	return f < 0.08f ? 0.0f : (f > 1.0f ? 1.0f : f);
}
static void pad_apply(const PadMsg& m)
{
	// DualShock 2 binds (PadDualshock2::Inputs): UP 0, RIGHT 1, DOWN 2, LEFT 3, TRIANGLE 4, CIRCLE 5, CROSS 6, SQUARE 7,
	// SELECT 8, START 9, L1 10, L2 11, R1 12, R2 13, L3 14, R3 15, L_UP 18, L_RIGHT 19, L_DOWN 20, L_LEFT 21,
	// R_UP 22, R_RIGHT 23, R_DOWN 24, R_LEFT 25
	static const struct
	{
		uint32_t ps5;
		int bind;
	} k[] = {{0x10u, 0}, {0x20u, 1}, {0x40u, 2}, {0x80u, 3}, {0x1000u, 4}, {0x2000u, 5}, {0x4000u, 6}, {0x8000u, 7},
		{0x100000u, 8}, {0x8u, 9}, {0x400u, 10}, {0x800u, 12}, {0x2u, 14}, {0x4u, 15}};
	for (const auto& e : k)
		pad_set(e.bind, (m.buttons & e.ps5) ? 1.0f : 0.0f);
	pad_set(11, std::max(m.l2 / 255.0f, (m.buttons & 0x100u) ? 1.0f : 0.0f));
	pad_set(13, std::max(m.r2 / 255.0f, (m.buttons & 0x200u) ? 1.0f : 0.0f));
	pad_set(18, axis_half(m.ly, false));
	pad_set(20, axis_half(m.ly, true));
	pad_set(21, axis_half(m.lx, false));
	pad_set(19, axis_half(m.lx, true));
	pad_set(22, axis_half(m.ry, false));
	pad_set(24, axis_half(m.ry, true));
	pad_set(25, axis_half(m.rx, false));
	pad_set(23, axis_half(m.rx, true));
	s_pad_buttons.store(m.buttons, std::memory_order_relaxed);
	s_pad_sticks.store(static_cast<unsigned>(m.lx) << 24 | static_cast<unsigned>(m.ly) << 16 | static_cast<unsigned>(m.rx) << 8 | m.ry,
		std::memory_order_relaxed);
	// A DualShock 2 starts digital (no sticks) until the game switches it, and some games leave that to the player's
	// ANALOG button, which a PS5 controller does not have: a stick moved while the pad is digital and not locked by the
	// game presses ANALOG once (the light goes on, the sticks count).
	const bool moved = axis_half(m.lx, true) + axis_half(m.lx, false) + axis_half(m.ly, true) + axis_half(m.ly, false) +
		axis_half(m.rx, true) + axis_half(m.rx, false) + axis_half(m.ry, true) + axis_half(m.ry, false) > 0.0f;
	if (moved)
	{
		PadBase* pad = Pad::GetPad(0);
		if (pad && !pad->IsAnalogLightEnabled() && !pad->IsAnalogLocked())
		{
			Pad::SetControllerState(0, 16, 1.0f);
			Pad::SetControllerState(0, 16, 0.0f);
			live("[ps6core] pad: a stick moved while the pad was digital: ANALOG pressed (light now %s)\n",
				pad->IsAnalogLightEnabled() ? "on" : "off");
			s_pad_analog_presses.fetch_add(1, std::memory_order_relaxed);
		}
	}
}
// ---- ps6sx2 plan D: the GS stream to the in-game module (opts gsstream=1) ----
// The GS here is PCSX2's Null renderer (state, no drawing). What it gets goes out on port 9132 in PCSX2's GS dump form
// (0xFFFFFFFF + 36-byte header + GS state + privileged registers, then transfer / vsync / FIFO-read / register packets,
// recorded at GS.cpp's entry points); the module's GS (the hardware renderer on the game's GPU) draws it. A new client, or a fresh boot, gets a new
// header at the next vsync. The GS thread fills a queue, a sender thread sends it; past 64 MiB queued the GS thread waits.
static bool s_gsstream = false;
static std::atomic<int> s_gss_fd{-1};
static std::atomic<bool> s_gss_block{false}; // core33: the shelf is up - the port is closed and no client is served
static std::atomic<bool> s_gss_new{false};
static std::mutex s_gss_mu;
static std::condition_variable s_gss_cv;
static std::vector<u8> s_gss_q;
static std::atomic<unsigned long long> s_gss_sent{0}, s_gss_headers{0}, s_gss_waits{0}, s_gss_dropped{0};
// core30 (12-12): 64 MiB queued was ~0.4 s of lag at 165 MB/s (owner: "the input lag is insane") - now opts gssqk=
// (KiB, default 2048) and gssbufk= (the socket's send buffer, KiB, default 512): the PS2 waits for the TV's GS instead
static size_t s_gss_qmax = 2u << 20;
static int s_gss_sndbuf = 512 << 10;
// GS thread only: what it records goes into s_gss_local, then (each vsync, or past 1 MiB) into the queue
static std::vector<u8> s_gss_local;
static bool s_gss_live = false; // the client has its header: packets follow
static void gss_flush()
{
	if (s_gss_local.empty())
		return;
	std::unique_lock<std::mutex> lock(s_gss_mu);
	while (s_gss_q.size() > s_gss_qmax && s_gss_fd.load() >= 0)
	{
		s_gss_waits++;
		s_gss_cv.wait_for(lock, std::chrono::milliseconds(5));
	}
	if (s_gss_fd.load() >= 0)
		s_gss_q.insert(s_gss_q.end(), s_gss_local.begin(), s_gss_local.end());
	else
		s_gss_dropped += s_gss_local.size();
	s_gss_local.clear();
	lock.unlock();
	s_gss_cv.notify_all();
}
static inline void gss_put(const void* p, size_t n)
{
	const u8* b = static_cast<const u8*>(p);
	s_gss_local.insert(s_gss_local.end(), b, b + n);
}
static void gss_rec_xfer(int path, const u8* data, u32 bytes)
{
	if (!s_gss_live || s_gss_fd.load() < 0)
		return;
	const u8 id = 0, ix = static_cast<u8>(path);
	gss_put(&id, 1);
	gss_put(&ix, 1);
	gss_put(&bytes, 4);
	gss_put(data, bytes);
	if (s_gss_local.size() >= (1u << 20))
		gss_flush();
}
static void gss_rec_fifo(u32 qwc)
{
	if (!s_gss_live || s_gss_fd.load() < 0)
		return;
	const u8 id = 2;
	gss_put(&id, 1);
	gss_put(&qwc, 4);
}
// the start of each GSvsync: a new client (or a fresh boot) gets the header (GS state + registers), then every vsync
// sends the registers and the vsync
static void gss_rec_vsync(u32 field)
{
	GSRenderer* const r = g_gs_renderer.get();
	if (!r || s_gss_fd.load() < 0)
	{
		s_gss_live = false;
		s_gss_local.clear();
		return;
	}
	const u32 rb = static_cast<u32>(sizeof(GSPrivRegSet));
	if (s_gss_new.exchange(false) || !s_gss_live)
	{
		s_gss_local.clear();
		freezeData fd = {0, nullptr};
		r->Freeze(&fd, true);
		std::vector<u8> st(static_cast<size_t>(fd.size));
		fd.data = st.data();
		const int rc = r->Freeze(&fd, false);
		const u32 ff = 0xFFFFFFFFu, hsize = 36, hdr[9] = {0, static_cast<u32>(fd.size), 36, 0, VMManager::GetDiscCRC(), 0, 0, 36, 0};
		gss_put(&ff, 4);
		gss_put(&hsize, 4);
		gss_put(hdr, sizeof(hdr));
		gss_put(st.data(), st.size());
		gss_put(r->GetRegsMem(), rb);
		s_gss_live = true;
		s_gss_headers++;
		live("[ps6core] GS stream: header with the GS state (%d bytes, freeze rc %d, registers %u bytes)\n", fd.size, rc, rb);
	}
	const u8 id3 = 3, id1 = 1, f = static_cast<u8>(field);
	gss_put(&id3, 1);
	gss_put(r->GetRegsMem(), rb);
	gss_put(&id1, 1);
	gss_put(&f, 1);
	gss_flush();
}
static int gss_listen()
{
	const int l = socket(AF_INET, SOCK_STREAM, 0);
	const int one = 1;
	sockaddr_in a = {};
	a.sin_family = AF_INET;
	a.sin_port = htons(9132);
	a.sin_addr.s_addr = INADDR_ANY;
	if (l >= 0 && (setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0 || bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 ||
					  listen(l, 1) != 0))
	{
		close(l);
		return -1;
	}
	return l;
}
static void* gss_server_thread(void*)
{
	// core33: while the shelf is up (s_gss_block) the port is closed: the module's GS lets go (it retries every 2 s, quietly)
	// and the module shows the shelf's frames; when a game runs again the port opens and the module gets a fresh header
	int l = gss_listen();
	if (l < 0)
	{
		live("[ps6core] GS stream: could not listen on port 9132\n");
		return nullptr;
	}
	live("[ps6core] GS stream: listening on port 9132\n");
	std::vector<u8> out;
	for (;;)
	{
		if (s_gss_block.load())
		{
			if (l >= 0)
			{
				close(l);
				l = -1;
				live("[ps6core] GS stream: port closed (the shelf is up)\n");
			}
			usleep(20000);
			continue;
		}
		if (l < 0)
		{
			l = gss_listen();
			if (l < 0)
			{
				usleep(200000);
				continue;
			}
			live("[ps6core] GS stream: listening again\n");
		}
		pollfd pl = {l, POLLIN, 0};
		if (poll(&pl, 1, 100) <= 0)
			continue;
		sockaddr_in from = {};
		socklen_t fl = sizeof(from);
		const int fd = accept(l, reinterpret_cast<sockaddr*>(&from), &fl);
		if (fd < 0)
		{
			usleep(100000);
			continue;
		}
		const int sb = s_gss_sndbuf;
		(void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sb, sizeof(sb));
		// core31: no Nagle - each vsync's last packet went out only when the next vsync's data pushed it (the module never
		// sends on this connection, so its delayed ACK held the small tail): up to a frame of input lag
		const int nd = 1;
		(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
		{
			std::lock_guard<std::mutex> lock(s_gss_mu);
			s_gss_q.clear();
		}
		s_gss_fd = fd;
		s_gss_new = true;
		char ip[32];
		inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
		live("[ps6core] GS stream: client %s - a header at the next vsync\n", ip);
		for (;;)
		{
			if (s_gss_block.load())
			{
				if (l >= 0) // the port first, then the client: the module's next try is refused
				{
					close(l);
					l = -1;
				}
				break;
			}
			{
				std::unique_lock<std::mutex> lock(s_gss_mu);
				s_gss_cv.wait_for(lock, std::chrono::milliseconds(100), [] { return !s_gss_q.empty(); });
				out.swap(s_gss_q);
			}
			s_gss_cv.notify_all();
			if (!out.empty())
			{
				if (!send_all(fd, out.data(), out.size()))
					break;
				s_gss_sent += out.size();
				out.clear();
			}
		}
		s_gss_fd = -1;
		close(fd);
		{
			std::lock_guard<std::mutex> lock(s_gss_mu);
			s_gss_q.clear();
		}
		s_gss_cv.notify_all();
		out.clear();
		live("[ps6core] GS stream: client %s left\n", ip);
	}
	return nullptr;
}

#include "core_shelf.inc"

static void* pad_reader_thread(void* arg)
{
	const int s = static_cast<int>(reinterpret_cast<intptr_t>(arg));
	PadMsg m;
	size_t have = 0;
	for (;;)
	{
		const ssize_t r = recv(s, reinterpret_cast<char*>(&m) + have, sizeof(m) - have, 0);
		if (r <= 0)
			break;
		have += static_cast<size_t>(r);
		if (have < sizeof(m))
			continue;
		have = 0;
		if (m.magic == 0x31535654u) // "TVS1": the in-game console's screen is on (bit 0)
		{
			static int last = -1;
			const int on = (m.buttons & 1u) ? 1 : 0;
			if (on != last)
			{
				live("[ps6core] TV side: the console's screen is %s\n", on ? "on" : "off");
				// core33: on (X on PS6SX2) = the shelf, the PS2 paused; off = the PS2 pauses
				s_screen_on = on != 0;
				if (on)
					shelf_open("the console's screen turned on", 0);
				else
					s_console_req = 0;
				last = on;
			}
			continue;
		}
		if (m.magic == 0x31485654u) // "TVH1": what the TV side can do (bit 0: play sound)
		{
			s_client_audio = (m.buttons & 1u) != 0;
			live("[ps6core] TV side says hello: flags %#x - sound %s\n", m.buttons, s_client_audio.load() ? "goes to it" : "stays here");
			continue;
		}
		if (m.magic != 0x31505654u)
		{
			s_pad_bad.fetch_add(1, std::memory_order_relaxed);
			break; // out of step: stop reading (frames still go out)
		}
		if (s_pad_msgs.fetch_add(1, std::memory_order_relaxed) == 0)
			live("[ps6core] pad: the first message from the TV side (buttons %#x)\n", m.buttons);
		if (s_shelf.load()) // core33: the shelf has the controller
		{
			shelf_pad(m.buttons);
			continue;
		}
		s_game_mask &= m.buttons; // the X that started the game is not the game's until let go
		m.buttons &= ~s_game_mask;
		{
			// core33: L2 + down held 1 s (PS5SX2's in-game menu press) = the shelf (the TV side resends a held pad every 100 ms)
			static double held_t = 0.0;
			if ((m.buttons & 0x140u) == 0x140u)
			{
				const double t = now_s();
				if (held_t == 0.0)
					held_t = t;
				else if (t - held_t >= 1.0)
				{
					held_t = 0.0;
					shelf_open("L2 + down held 1 s", m.buttons);
					continue;
				}
			}
			else
				held_t = 0.0;
		}
		pad_apply(m);
	}
	PadMsg z{};
	z.lx = z.ly = z.rx = z.ry = 0x80;
	pad_apply(z);
	s_conn_gone = true;
	return nullptr;
}

// Sound to the TV side (the module plays it inside the game: a payload's own audio port is not heard while the game is in front).
// The client says it can play sound with a 16-byte "TVH1" message (u32 flags, bit 0 = sound); from then on every 1024
// frames (21 ms) of the SPU2 output go out on the frame connection as "TVA1" (16-byte header like a frame's: w = 2
// channels, h = 0, bytes = 4096) + signed 16-bit stereo at 48 kHz. ProsperoAudio.cpp's thread calls orbis_audio_grain
// with each 256-frame grain; the payload's own port then plays silence (it still paces the output at 48 kHz).
extern "C" int orbis_audio_grain(const float* buf, unsigned frames)
{
	if (!s_client_audio.load(std::memory_order_relaxed))
		return 0;
	static int16_t pcm[1024 * 2];
	static unsigned have = 0; // frames in pcm
	static uint32_t seq = 0;
	for (unsigned i = 0; i < frames; i++)
	{
		for (int c = 0; c < 2; c++)
		{
			const float f = buf[i * 2 + c] * 32767.0f;
			pcm[have * 2 + c] = static_cast<int16_t>(f > 32767.0f ? 32767.0f : (f < -32768.0f ? -32768.0f : f));
		}
		if (++have < 1024)
			continue;
		have = 0;
		struct
		{
			uint32_t magic;
			uint16_t w, h;
			uint32_t seq, bytes;
		} __attribute__((packed)) hdr = {0x31415654u, 2, 0, seq++, sizeof(pcm)};
		std::lock_guard<std::mutex> g(s_send_mu);
		const int fd = s_conn_fd.load();
		if (fd >= 0 && send_all(fd, &hdr, sizeof(hdr)) && send_all(fd, pcm, sizeof(pcm)))
		{
			if (s_audio_sent.fetch_add(1, std::memory_order_relaxed) == 0)
				live("[ps6core] sound: the first 1024 frames went to the TV side\n");
		}
		else
			s_audio_failed.fetch_add(1, std::memory_order_relaxed);
	}
	return 1;
}

static constexpr int kPort = 9131;
static void* sender_thread(void*)
{
	const int ls = socket(AF_INET, SOCK_STREAM, 0);
	const int one = 1;
	setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	sockaddr_in sa{};
	sa.sin_family = AF_INET;
	sa.sin_port = htons(kPort);
	sa.sin_addr.s_addr = htonl(INADDR_ANY);
	if (ls < 0 || bind(ls, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 || listen(ls, 1) != 0)
	{
		printf("[ps6core] frames: can't listen on port %d (errno %d): frames are not sent\n", kPort, errno);
		return nullptr;
	}
	printf("[ps6core] frames: listening on port %d\n", kPort);
	uint32_t seq = 0;
	for (;;)
	{
		sockaddr_in peer{};
		socklen_t pl = sizeof(peer);
		const int s = accept(ls, reinterpret_cast<sockaddr*>(&peer), &pl);
		if (s < 0)
		{
			sleep(1);
			continue;
		}
		char ip[32];
		inet_ntop(AF_INET, &peer.sin_addr, ip, sizeof(ip));
		printf("[ps6core] frames: %s connected\n", ip);
		{
			const int nd = 1; // core31: no Nagle on the frames / sound / screen-state connection either
			(void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &nd, sizeof(nd));
		}
		s_client_audio = false;
		s_conn_fd = s;
		s_conn_gone = false;
		pthread_t rd;
		const bool have_rd = __real_pthread_create(&rd, nullptr, pad_reader_thread, reinterpret_cast<void*>(static_cast<intptr_t>(s))) == 0;
		const uint32_t first = seq;
		for (;;)
		{
			static double last_send = 0;
			if (s_gsstream && s_conn_gone.load()) // no frames go out to notice it: the reader saw the TV side leave
				break;
			if (s_frame_state.load(std::memory_order_acquire) != 2)
			{
				int idle = 0;
				if (!s_frame || s_gsstream || now_s() - last_send < 1.0 || !s_frame_state.compare_exchange_strong(idle, 2, std::memory_order_acquire))
				{
					usleep(4000);
					continue;
				}
				// nothing new for a second (paused): the last frame again, as a keepalive
			}
			last_send = now_s();
			struct
			{
				uint32_t magic;
				uint16_t w, h;
				uint32_t seq, bytes;
			} __attribute__((packed)) hdr = {0x31465654u, kW, kH, seq++, kBytes};
			bool ok;
			{
				std::lock_guard<std::mutex> g(s_send_mu);
				ok = send_all(s, &hdr, sizeof(hdr)) && send_all(s, s_frame, kBytes);
			}
			s_frame_state.store(0, std::memory_order_release);
			if (!ok)
				break;
			s_sent.fetch_add(1, std::memory_order_relaxed);
		}
		printf("[ps6core] frames: %s left after %u frames\n", ip, seq - first);
		s_client_audio = false;
		{
			std::lock_guard<std::mutex> g(s_send_mu);
			s_conn_fd = -1;
		}
		shutdown(s, SHUT_RDWR); // wakes the pad reader
		if (have_rd)
			pthread_join(rd, nullptr);
		close(s);
	}
	return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
// The watchdog: keeps the loader's priority (made with the real pthread_create), so it runs even if the emulator's
// threads are busy, and ends the whole process on time or on request. Also the 5 s status line.
static int s_limit_s = 120;

// The app's own wait counters (TSC ticks; MTGS.cpp, MTVU.cpp, VMManager.cpp, GSRasterizer.cpp): what the EE and the
// GS thread spent waiting. Busy = the rest of the interval.
extern unsigned long long g_orbis_gs_idle_ticks, g_orbis_ee_waitgs_ticks, g_orbis_ee_stall_ticks, g_orbis_ee_vsyncq_ticks,
	g_orbis_ee_waitvu_ticks, g_orbis_ee_vuring_ticks, g_orbis_ee_throttle_ticks, g_orbis_gs_swsync_ticks, g_orbis_vu_idle_ticks;
static pthread_t s_ee_thread;
static std::atomic<unsigned long long> s_ee_cpu_ns{0};
extern "C" void __real__ZN4Host23PumpMessagesOnCPUThreadEv();
// --wrap=_ZN4Host23PumpMessagesOnCPUThreadEv: VMManager calls it on the EE thread at every vsync
// Live settings (/data/ps6core/live.txt, read by the watchdog): EE cycle rate / skip and SW mipmapping change at the next
// vsync, on the EE thread, through VMManager::ApplySettings (what PCSX2's own settings dialog does), so a test does not
// need a reboot back into the game.
static std::atomic<int> s_live_eerate{-99}, s_live_eeskip{-99}, s_live_mipmap{-99}, s_live_autoflush{-99};
static std::atomic<bool> s_live_pending{false};
// The in-game console (ps6sx2): the TV side says when the console's screen is on ("TVS1", flag 1). Turned on: the PS2
// boots fresh (a reset: BIOS, then the disc's title screen); turned off: the VM pauses (its threads stop, the game gets the
// time). Requests are handled on the EE thread: at a vsync while running (the pump below), in the main loop while paused.
static void console_on_cpu_thread_running()
{
	const int r = s_console_req.exchange(-1);
	if (r == 0)
	{
		live("[ps6core] console: off - pausing\n");
		VMManager::SetPaused(true);
	}
	else if (r == 1)
		live("[ps6core] console: on - already running (core32: no reset while running)\n");
}
static void live_apply_on_cpu_thread();
extern "C" void __wrap__ZN4Host23PumpMessagesOnCPUThreadEv()
{
	struct timespec ts;
	if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) == 0)
		s_ee_cpu_ns.store(static_cast<unsigned long long>(ts.tv_sec) * 1000000000ull + static_cast<unsigned long long>(ts.tv_nsec),
			std::memory_order_relaxed);
	if (s_live_pending.exchange(false))
		live_apply_on_cpu_thread();
	if (s_console_req.load(std::memory_order_relaxed) >= 0)
		console_on_cpu_thread_running();
	__real__ZN4Host23PumpMessagesOnCPUThreadEv();
}
// core32: GSUpdateConfig with no GS device. In GS-stream mode the GS here is the Null renderer (the real one runs inside
// the game) and has no device; a settings change that reaches the GS (a game's database fixes when its ELF loads, a reset)
// went on to GSClampUpscaleMultiplier -> g_gs_device->GetMaxTextureSize() -> a null read (core31 + R&C 3, 12-12 05:50).
// Without a device the new options are only stored.
class GSDevice;
extern std::unique_ptr<GSDevice> g_gs_device;
extern Pcsx2Config::GSOptions GSConfig;
extern "C" void __real__Z14GSUpdateConfigRKN11Pcsx2Config9GSOptionsE(const Pcsx2Config::GSOptions& c);
extern "C" void __wrap__Z14GSUpdateConfigRKN11Pcsx2Config9GSOptionsE(const Pcsx2Config::GSOptions& c)
{
	if (!g_gs_device)
	{
		static std::atomic<unsigned> n{0};
		if (n.fetch_add(1) < 5)
			live("[ps6core] GS settings changed with no GS device (GS-stream mode): stored only\n");
		GSConfig = c;
		return;
	}
	__real__Z14GSUpdateConfigRKN11Pcsx2Config9GSOptionsE(c);
}
// core32: abort() ends only this process (the crash handler calls it after its report). A payload's abort went to the
// system's crash dump; on 12-12 05:5x a crash beside the game ended with the system stuck (SceSysCore stopped, coredump.elf
// left behind, the PS button dead: a hard restart).
extern "C" [[noreturn]] void __wrap_abort()
{
	static const char m[] = "[ps6core] abort: the core ends here (_exit 134, no system crash dump)\nps6core: done\n";
	(void)!write(1, m, sizeof(m) - 1);
	if (s_sock_fd >= 0)
		(void)!write(s_sock_fd, m, sizeof(m) - 1);
	_exit(134);
}
static volatile bool s_ee_thread_set = false;
static double cpu_ms_of(clockid_t c)
{
	struct timespec ts;
	return clock_gettime(c, &ts) == 0 ? ts.tv_sec * 1e3 + ts.tv_nsec / 1e6 : -1.0;
}
static unsigned long long rd64(const unsigned long long& v) { return *static_cast<const volatile unsigned long long*>(&v); }
static void load_line(double t)
{
	static unsigned long long p_tsc = 0, p_cyc = 0, p[9] = {}, p_gscpu = 0, p_fs[4] = {}, p_hid = 0, p_fs6 = 0, p_fs7 = 0;
	static double p_t = 0.0, p_ee = -1.0, p_proc = -1.0;
	double ee = -1.0, proc = -1.0;
	clockid_t cid;
	(void)cid;
	if (s_ee_cpu_ns.load(std::memory_order_relaxed))
		ee = static_cast<double>(s_ee_cpu_ns.load(std::memory_order_relaxed)) / 1e6;
	{
		struct rusage ru;
		if (getrusage(RUSAGE_SELF, &ru) == 0)
			proc = ru.ru_utime.tv_sec * 1e3 + ru.ru_utime.tv_usec / 1e3 + ru.ru_stime.tv_sec * 1e3 + ru.ru_stime.tv_usec / 1e3;
	}
	const unsigned long long tsc = __builtin_ia32_rdtsc(), cyc = static_cast<unsigned long long>(cpuRegs.cycle);
	const unsigned long long c[9] = {rd64(g_orbis_ee_waitgs_ticks), rd64(g_orbis_ee_stall_ticks), rd64(g_orbis_ee_vsyncq_ticks),
		rd64(g_orbis_ee_waitvu_ticks), rd64(g_orbis_ee_vuring_ticks), rd64(g_orbis_ee_throttle_ticks), rd64(g_orbis_gs_idle_ticks),
		rd64(g_orbis_gs_swsync_ticks), rd64(g_orbis_vu_idle_ticks)};
	if (p_tsc && tsc > p_tsc && t > p_t)
	{
		double ms[9];
		for (int i = 0; i < 9; i++)
			ms[i] = 1000.0 * static_cast<double>(c[i] - p[i]) / static_cast<double>(tsc - p_tsc);
		const double ee_wait = ms[0] + ms[1] + ms[2] + ms[3] + ms[4] + ms[5];
		const double mcyc = static_cast<double>(cyc - p_cyc) / (t - p_t) / 1e6;
		const unsigned long long gscpu = s_gs_cpu_ns.load(std::memory_order_relaxed);
		live("[ps6core] load: speed %.0f%% (EE %.0f M cycles/s of 294.9) | EE busy %.0f, waits gs %.0f ringfull %.0f vsyncq %.0f vu %.0f "
			 "vuring %.0f throttle %.0f | GS busy %.0f (idle %.0f, swsync %.0f), GS thread CPU time %.0f on cpu %d | ms per s; metrics "
			 "speed %.0f fps %.1f\n",
			mcyc / 2.94912, mcyc, 1000.0 - ee_wait, ms[0], ms[1], ms[2], ms[3], ms[4], ms[5], 1000.0 - ms[6], ms[6], ms[7],
			p_gscpu ? static_cast<double>(gscpu - p_gscpu) / 1e6 / (t - p_t) : -1.0, s_gs_cpu_id.load(), PerformanceMetrics::GetSpeed(),
			PerformanceMetrics::GetFPS());
		unsigned long long fs[4];
		for (int i = 0; i < 4; i++)
			fs[i] = *static_cast<volatile unsigned long long*>(&g_ps6_fs_stats[i]);
		const unsigned long long hid = s_hidden.load();
		if (s_pad_msgs.load())
		{
			PadBase* pad = Pad::GetPad(0);
			live("[ps6core] pad: %llu messages (%llu bad), buttons now %#x, sticks %08x, analog light %s%s, ANALOG presses %u | sound packets sent %llu failed %llu\n", s_pad_msgs.load(),
				s_pad_bad.load(), s_pad_buttons.load(), s_pad_sticks.load(), pad && pad->IsAnalogLightEnabled() ? "on" : "off",
				pad && pad->IsAnalogLocked() ? " (locked by the game)" : "", s_pad_analog_presses.load(), s_audio_sent.load(), s_audio_failed.load());
		}
		{
			static unsigned long long pg[4], pc;
			unsigned long long g[4], c = rd64(g_ps6_gif_calls);
			for (int i = 0; i < 4; i++)
				g[i] = rd64(g_ps6_gif_bytes[i]);
			const double dt = t - p_t;
			static unsigned long long p_sent;
			if (s_gsstream)
				live("[ps6core] GS stream out: %.2f MB per s sent, headers %llu, queue-full waits %llu, dropped %llu bytes, client %s\n",
					static_cast<double>(s_gss_sent.load() - p_sent) / 1e6 / (t - p_t), s_gss_headers.load(), s_gss_waits.load(), s_gss_dropped.load(),
					s_gss_fd.load() >= 0 ? "on" : "none");
			p_sent = s_gss_sent.load();
			live("[ps6core] GS stream: %.2f MB per s (PATH1 %.2f, PATH2 %.2f, PATH3 %.2f, other %.2f), %.0f transfers per s\n",
				static_cast<double>(g[0] + g[1] + g[2] + g[3] - pg[0] - pg[1] - pg[2] - pg[3]) / 1e6 / dt, (g[0] - pg[0]) / 1e6 / dt,
				(g[1] - pg[1]) / 1e6 / dt, (g[2] - pg[2]) / 1e6 / dt, (g[3] - pg[3]) / 1e6 / dt, (c - pc) / dt);
			for (int i = 0; i < 4; i++)
				pg[i] = g[i];
			pc = c;
		}
		live("[ps6core] cpu: EE thread %.0f ms per s, whole process %.0f ms per s\n", (ee >= 0 && p_ee >= 0) ? (ee - p_ee) / (t - p_t) : -1.0,
			(proc >= 0 && p_proc >= 0) ? (proc - p_proc) / (t - p_t) : -1.0);
		live("[ps6core] frameskip %d: frames drawn %llu skipped %llu, draws skipped %llu, flips %llu (period %llu vsyncs, frame signal %llu), presents hidden %llu | GS CPU ms per s on drawn frames %.0f, on skipped %.0f (fast skip %d)\n",
			g_ps6_frameskip, fs[0] - p_fs[0], fs[1] - p_fs[1], fs[2] - p_fs[2], fs[3] - p_fs[3], g_ps6_fs_stats[4], g_ps6_fs_stats[5], hid - p_hid,
			static_cast<double>(rd64(g_ps6_fs_stats[6]) - p_fs6) / 1e6 / (t - p_t), static_cast<double>(rd64(g_ps6_fs_stats[7]) - p_fs7) / 1e6 / (t - p_t),
			g_ps6_fastskip);
	}
	p_tsc = tsc;
	p_cyc = cyc;
	p_gscpu = s_gs_cpu_ns.load(std::memory_order_relaxed);
	for (int i = 0; i < 4; i++)
		p_fs[i] = g_ps6_fs_stats[i];
	p_fs6 = rd64(g_ps6_fs_stats[6]);
	p_fs7 = rd64(g_ps6_fs_stats[7]);
	p_hid = s_hidden.load();
	p_t = t;
	p_ee = ee;
	p_proc = proc;
	for (int i = 0; i < 9; i++)
		p[i] = c[i];
}

// /data/ps6core/opts.txt, one "key=value" a line, for speed tests (all off by default):
// mipmap=0/1 and autoflush=0/1 (software renderer, both on by default), deint=0..9 (GSInterlaceMode, 0 automatic, 1 off),
// skip=0/1/2 (frame skip: off, every other game frame, only while behind = the default), maxskip=1..5 (frames in a
// row skip=2 may skip, default 3: full speed beside the game, where the GS thread gets about half a CPU), vsyncq=1..4 (vsyncs the EE may run ahead of the GS, default 3; PCSX2's is 2),
// prio=700..767 (the core threads' RR priority; 767 = lowest, the default), fastmem=0/1, swthreads=0..2 (extra GS software threads), mtvu=0/1 (VU1 on its own thread: a third busy thread, owner OK 12-11 for tests), vuspin=0/1 (its spin wait, off), eerate=-3..3, eeskip=0..3
struct CoreOpts
{
	int fastmem = 0, swthreads = 0, mtvu = 0, eerate = 0, eeskip = 0, prio = 767, mipmap = 1, autoflush = 1, deint = 0, skip = 2, maxskip = 3, vsyncq = 3, vuspin = 0, eeprio = -1, sound = 1, audiobuf = 100, memcard = 1, gsnull = 0, gsstream = 0, gssqk = 2048, gssbufk = 512;
};
static CoreOpts read_opts()
{
	CoreOpts o;
	FILE* f = fopen(CORE_DIR "/opts.txt", "r");
	if (!f)
		return o;
	char line[128];
	while (fgets(line, sizeof(line), f))
	{
		char key[32];
		int v;
		if (sscanf(line, " %31[a-z] = %d", key, &v) != 2)
			continue;
		if (!strcmp(key, "fastmem")) o.fastmem = v != 0;
		else if (!strcmp(key, "swthreads")) o.swthreads = v < 0 ? 0 : (v > 2 ? 2 : v);
		else if (!strcmp(key, "mtvu")) o.mtvu = v != 0;
		else if (!strcmp(key, "gsnull")) o.gsnull = v != 0; // plan D probe: no GS drawing here at all
		else if (!strcmp(key, "gsstream")) o.gsstream = v != 0; // plan D: no drawing here; the GS stream goes to the module (port 9132)
		else if (!strcmp(key, "gssqk")) o.gssqk = v < 256 ? 256 : (v > 65536 ? 65536 : v); // core30: the stream queue, KiB
		else if (!strcmp(key, "gssbufk")) o.gssbufk = v < 64 ? 64 : (v > 4096 ? 4096 : v); // core30: the send buffer, KiB
		else if (!strcmp(key, "eerate")) o.eerate = v < -3 ? -3 : (v > 3 ? 3 : v);
		else if (!strcmp(key, "eeskip")) o.eeskip = v < 0 ? 0 : (v > 3 ? 3 : v);
		else if (!strcmp(key, "mipmap")) o.mipmap = v != 0;
		else if (!strcmp(key, "autoflush")) o.autoflush = v != 0;
		else if (!strcmp(key, "deint")) o.deint = v < 0 ? 0 : (v > 9 ? 9 : v);
		else if (!strcmp(key, "vsyncq")) o.vsyncq = v < 1 ? 1 : (v > 4 ? 4 : v);
		else if (!strcmp(key, "maxskip")) o.maxskip = v < 1 ? 1 : (v > 12 ? 12 : v);
		else if (!strcmp(key, "skip")) o.skip = v < 0 ? 0 : (v > 2 ? 2 : v);
		else if (!strcmp(key, "eeprio")) o.eeprio = v < 700 ? 700 : (v > 767 ? 767 : v);
		else if (!strcmp(key, "vuspin")) o.vuspin = v != 0;
		else if (!strcmp(key, "sound")) o.sound = v != 0;
		else if (!strcmp(key, "memcard")) o.memcard = v != 0;
		else if (!strcmp(key, "audiobuf")) o.audiobuf = v < 30 ? 30 : (v > 400 ? 400 : v);
		else if (!strcmp(key, "prio")) o.prio = v < 700 ? 700 : (v > 767 ? 767 : v);
	}
	fclose(f);
	return o;
}
// /data/ps6core/press.txt: button names (up right down left triangle circle cross square select start l1 l2 r1 r2 l3
// r3), separated by spaces or lines; each is pressed on pad 1 for 150 ms, 350 ms apart, then the file is removed.
// A test aid until the in-game pad reaches the core.
extern int g_ps6_trace;
static void live_apply_on_cpu_thread()
{
	const int r = s_live_eerate.load(), k = s_live_eeskip.load(), m = s_live_mipmap.load(), af = s_live_autoflush.load();
	if (af != -99)
		s_base_si.SetBoolValue("EmuCore/GS", "autoflush_sw", af != 0);
	if (r != -99)
		s_base_si.SetIntValue("EmuCore/Speedhacks", "EECycleRate", r);
	if (k != -99)
		s_base_si.SetIntValue("EmuCore/Speedhacks", "EECycleSkip", k);
	if (m != -99)
		s_base_si.SetBoolValue("EmuCore/GS", "mipmap", m != 0);
	VMManager::ApplySettings();
	live("[ps6core] live: applied - EE cycle rate %d, EE cycle skip %d, mipmap %d (now in effect: rate %d skip %d)\n", r, k, m,
		static_cast<int>(EmuConfig.Speedhacks.EECycleRate), static_cast<int>(EmuConfig.Speedhacks.EECycleSkip));
}
static void live_file()
{
	FILE* f = fopen("/data/ps6core/live.txt", "r");
	if (!f)
		return;
	char line[128];
	bool any = false;
	while (fgets(line, sizeof(line), f))
	{
		char key[32] = {};
		int v = 0;
		if (sscanf(line, " %31[a-z_] = %d", key, &v) != 2)
			continue;
		if (!strcmp(key, "eerate"))
			s_live_eerate = v < -3 ? -3 : (v > 3 ? 3 : v), any = true;
		else if (!strcmp(key, "eeskip"))
			s_live_eeskip = v < 0 ? 0 : (v > 3 ? 3 : v), any = true;
		else if (!strcmp(key, "mipmap"))
			s_live_mipmap = v != 0, any = true;
		else if (!strcmp(key, "autoflush"))
			s_live_autoflush = v != 0, any = true;
		else if (!strcmp(key, "fastskip"))
		{
			g_ps6_fastskip = v != 0;
			live("[ps6core] live: fast skip %d\n", g_ps6_fastskip);
		}
		else if (!strcmp(key, "maxskip"))
		{
			g_ps6_maxskip = v < 1 ? 1 : (v > 12 ? 12 : v);
			live("[ps6core] live: maxskip %d\n", g_ps6_maxskip);
		}
	}
	fclose(f);
	unlink("/data/ps6core/live.txt");
	if (any)
		s_live_pending = true;
}
static void press_file()
{
	static const char* const names[] = {"up", "right", "down", "left", "triangle", "circle", "cross", "square", "select", "start",
		"l1", "l2", "r1", "r2", "l3", "r3"};
	FILE* f = fopen(CORE_DIR "/press.txt", "r");
	if (!f)
		return;
	char buf[256] = {};
	const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	unlink(CORE_DIR "/press.txt");
	buf[n] = 0;
	for (char* w = strtok(buf, " \t\r\n,"); w; w = strtok(nullptr, " \t\r\n,"))
	{
		int b = -1;
		for (int i = 0; i < 16; i++)
			if (!strcasecmp(w, names[i]))
				b = i;
		if (b < 0)
		{
			live("[ps6core] press: unknown button '%s'\n", w);
			continue;
		}
		Pad::SetControllerState(0, static_cast<u32>(b), 1.0f);
		usleep(150000);
		Pad::SetControllerState(0, static_cast<u32>(b), 0.0f);
		live("[ps6core] press: %s\n", names[b]);
		usleep(350000);
	}
}

static void* watchdog_thread(void*)
{
	unsigned long long p_pres = 0, p_sent = 0;
	for (int i = 1;; i++)
	{
		sleep(1);
		struct stat st;
		const bool stop = stat(CORE_DIR "/stop", &st) == 0;
		if (!stop && VMManager::GetState() == VMState::Running && stat(CORE_DIR "/press.txt", &st) == 0)
			press_file();
			live_file();
			if (unlink("/data/ps6core/trace.txt") == 0) // a per-vsync trace of the GS draws (GSRendererSW.cpp) into emulog
			{
				g_ps6_trace = 240;
				live("[ps6core] trace: the next 240 vsyncs go to trace-out.txt\n");
			}
		const double t = now_s() - s_t0;
		if (i % 5 == 0 || stop || t >= s_limit_s)
		{
			const unsigned long long pres = s_presented.load(), sent = s_sent.load();
			live("[ps6core] t+%.0fs state %d ee pc %08x cycle %llu | frames %llu shown (%.1f/s, %dx%d), lit %llu (last %u/4096, first at "
				 "%.1fs), %llu sent (%.1f/s), %llu dropped\n",
				t, static_cast<int>(VMManager::GetState()), cpuRegs.pc, static_cast<unsigned long long>(cpuRegs.cycle), pres,
				(pres - p_pres) / 5.0, s_src_w.load(), s_src_h.load(), s_lit_frames.load(), s_last_lit.load(), s_first_lit_t.load(), sent,
				(sent - p_sent) / 5.0, s_dropped.load());
			p_pres = pres;
			p_sent = sent;
			load_line(t);
		}
		if (stop || t >= s_limit_s)
		{
			fflush(nullptr); // the memory card's buffered writes reach the file
			live("[ps6core] %s: ending the process\nps6core: done\n", stop ? "stop file" : "time limit");
			_exit(0);
		}
	}
	return nullptr;
}

// ---------------------------------------------------------------------------------------------------------------
static MemorySettingsInterface s_game_si, s_input_si;

static void log_cpus(const char* when)
{
	unsigned long long mask = 0;
	int rc = -1;
	for (const size_t size : {size_t{8}, size_t{16}})
	{
		cpuset_t set;
		CPU_ZERO(&set);
		rc = cpuset_getaffinity(CPU_LEVEL_WHICH, CPU_WHICH_PID, -1, size, &set);
		if (rc == 0)
		{
			for (int c = 0; c < 64; c++)
				if (CPU_ISSET(c, &set))
					mask |= 1ull << c;
			break;
		}
	}
	printf("[ps6core] %s: process CPUs %#llx (rc %d, errno %d), this thread on cpu %d\n", when, mask, rc, rc ? errno : 0,
		sceKernelGetCurrentCpu());
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	s_t0 = now_s();
	printf("[ps6core] PS5SX2 core payload (ps6sx2 core34), pid %d; the full log is %s/core.log\n", static_cast<int>(getpid()), CORE_DIR);
	fflush(stdout);
	s_sock_fd = dup(1);
	{
		const int lf = open(CORE_DIR "/core.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (lf >= 0)
		{
			dup2(lf, 1);
			dup2(lf, 2);
			close(lf);
		}
	}
	{
		FILE* f = fopen(CORE_DIR "/seconds.txt", "r");
		int v = 0;
		if (f && fscanf(f, "%d", &v) == 1 && v >= 10 && v <= 3600)
			s_limit_s = v;
		if (f)
			fclose(f);
	}
	const CoreOpts opts = read_opts();
	s_prio = opts.prio;
	s_ee_prio = opts.eeprio >= 0 ? opts.eeprio : opts.prio;
	g_ps6_frameskip = opts.skip;
	g_ps6_maxskip = opts.maxskip;
	log_cpus("start");
	{
		pthread_t wd;
		if (__real_pthread_create(&wd, nullptr, watchdog_thread, nullptr) != 0)
		{
			printf("[ps6core] no watchdog thread: not starting\nps6core: done\n");
			return 1;
		}
		pthread_detach(wd);
	}
	printf("[ps6core] watchdog: ends the process after %d s or when %s/stop exists\n", s_limit_s, CORE_DIR);
	lower_self("main (EE)", s_ee_prio);

	s_frame = static_cast<uint32_t*>(malloc(kBytes));
	if (s_frame)
		memset(s_frame, 0, kBytes); // black until the first frame (the keepalive may send it)
	{
		pthread_t snd;
		if (__real_pthread_create(&snd, nullptr, sender_thread, nullptr) == 0) // the loader's priority: not a busy thread (send or 4 ms sleeps), and it keeps the TV feed steady
			pthread_detach(snd);
	}
	if (opts.gsstream)
	{
		s_gsstream = true;
		s_gss_qmax = static_cast<size_t>(opts.gssqk) << 10;
		s_gss_sndbuf = opts.gssbufk << 10;
		live("[ps6core] GS stream: queue up to %d KiB, send buffer %d KiB (core30: the less queued, the less input lag)\n",
			opts.gssqk, opts.gssbufk);
		extern void (*g_ps6_gsrec_xfer)(int path, const u8* data, u32 bytes);
		extern void (*g_ps6_gsrec_vsync)(u32 field);
		extern void (*g_ps6_gsrec_fifo)(u32 qwc);
		g_ps6_gsrec_xfer = gss_rec_xfer;
		g_ps6_gsrec_fifo = gss_rec_fifo;
		g_ps6_gsrec_vsync = gss_rec_vsync;
		pthread_t gs;
		if (pthread_create(&gs, nullptr, gss_server_thread, nullptr) == 0) // the core's priority (it moves up to 160 MB/s)
			pthread_detach(gs);
	}

	EmuFolders::AppRoot = "/data/PCSX2";
	EmuFolders::DataRoot = "/data/PCSX2";
	EmuFolders::Bios = "/data/PCSX2/bios";
	EmuFolders::Settings = CORE_DIR;
	EmuFolders::Logs = CORE_DIR;
	EmuFolders::MemoryCards = CORE_DIR "/memcards";
	EmuFolders::Snapshots = CORE_DIR;
	EmuFolders::Savestates = CORE_DIR;
	EmuFolders::Cheats = CORE_DIR;
	EmuFolders::Patches = CORE_DIR;
	EmuFolders::Cache = CORE_DIR "/cache";
	EmuFolders::Covers = CORE_DIR;
	EmuFolders::GameSettings = CORE_DIR;
	EmuFolders::Textures = CORE_DIR;
	EmuFolders::InputProfiles = CORE_DIR;
	EmuFolders::Resources = "/data/PCSX2/resources";
	mkdir(CORE_DIR "/cache", 0777);
	mkdir(CORE_DIR "/memcards", 0777);

	MemorySettingsInterface& si = s_base_si;
	si.SetIntValue("EmuCore/GS", "Renderer", static_cast<s32>((opts.gsnull || opts.gsstream) ? GSRendererType::Null : GSRendererType::SW));
	si.SetIntValue("EmuCore/GS", "extrathreads", opts.swthreads);
	si.SetBoolValue("EmuCore/GS", "mipmap", opts.mipmap != 0);
	si.SetBoolValue("EmuCore/GS", "autoflush_sw", opts.autoflush != 0);
	si.SetIntValue("EmuCore/GS", "deinterlace_mode", opts.deint);
	si.SetIntValue("EmuCore/GS", "VsyncQueueSize", opts.vsyncq);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableEE", true);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableIOP", true);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableVU0", true);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableVU1", true);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableFastmem", opts.fastmem != 0);
	si.SetBoolValue("EmuCore/CPU/Recompiler", "EnableEECache", false);
	si.SetBoolValue("EmuCore/Speedhacks", "WaitLoop", true);
	si.SetBoolValue("EmuCore/Speedhacks", "IntcStat", true);
	si.SetBoolValue("EmuCore/Speedhacks", "vu1Instant", true);
	si.SetBoolValue("EmuCore/Speedhacks", "vuFlagHack", true);
	si.SetBoolValue("EmuCore/Speedhacks", "vuThread", opts.mtvu != 0);
	si.SetIntValue("EmuCore/Speedhacks", "EECycleRate", opts.eerate);
	si.SetIntValue("EmuCore/Speedhacks", "EECycleSkip", opts.eeskip);
	// sound: the app's own output (ProsperoAudio.cpp: sceAudioOut, system user, main port, its own thread), or none
	g_ps6_sound = opts.sound;
	si.SetStringValue("SPU2/Output", "Backend", opts.sound ? "Cubeb" : "Null");
	si.SetIntValue("SPU2/Output", "BufferMS", opts.audiobuf);
	// memory card 1: the core's own 8 MB card, /data/ps6core/memcards/Mcd001.ps2 (made and formatted on first use; kept apart
	// from the PS5SX2 app's cards); card 2 stays empty
	si.SetBoolValue("MemoryCards", "Slot1_Enable", opts.memcard != 0);
	si.SetStringValue("MemoryCards", "Slot1_Filename", "Mcd001.ps2");
	si.SetBoolValue("MemoryCards", "Slot2_Enable", false);
	si.SetBoolValue("Achievements", "Enabled", false);
	si.SetBoolValue("EmuCore", "EnableDiscordPresence", false);
	si.SetStringValue("EmuCore", "Filename", "");
	{
		std::unique_lock<std::mutex> lock = Host::GetSettingsLock();
		Host::Internal::SetBaseSettingsLayer(&s_base_si);
		Host::Internal::SetGameSettingsLayer(&s_game_si, lock);
		Host::Internal::SetInputSettingsLayer(&s_input_si, lock);
	}
	EmuConfig.GS.Renderer = (opts.gsnull || opts.gsstream) ? GSRendererType::Null : GSRendererType::SW;
	EmuConfig.GS.SWExtraThreads = opts.swthreads;
	{
		// MTVU's idle wait: the app spins ~50 us before sleeping (vk-285-84); here off by default, so a third thread
		// on the system's shared CPUs only runs when it has VU1 work
		extern std::atomic<int> g_orbis_mtvu_spin;
		g_orbis_mtvu_spin.store(opts.vuspin, std::memory_order_relaxed);
	}
	live("[ps6core] settings: software renderer, recompilers on, sound to the TV side when it asks, memory card 1 = memcards/Mcd001.ps2; options: fastmem %d swthreads %d mtvu %d "
		 "eerate %d eeskip %d prio %d mipmap %d autoflush %d deint %d skip %d maxskip %d vsyncq %d vuspin %d eeprio %d\n", opts.fastmem, opts.swthreads, opts.mtvu, opts.eerate, opts.eeskip, s_prio,
		opts.mipmap, opts.autoflush, opts.deint, opts.skip, opts.maxskip, opts.vsyncq, opts.vuspin, s_ee_prio);

	if (!VMManager::Internal::CPUThreadInitialize())
	{
		live("[ps6core] CPUThreadInitialize failed\nps6core: done\n");
		return 1;
	}
	printf("[ps6core] CPUThreadInitialize OK; SysMemory::Reset\n");
	SysMemory::Reset();
	VMBootParameters params; // no file name: no disc, the BIOS boots into its menu
	{
		// /data/ps6core/game.txt: the first line names a disc image (the player's own, e.g. in /data/PCSX2/games) to boot
		FILE* f = fopen(CORE_DIR "/game.txt", "r");
		char line[512] = {};
		if (f && fgets(line, sizeof(line), f))
		{
			size_t n = strlen(line);
			while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' '))
				line[--n] = 0;
			struct stat st;
			if (n && stat(line, &st) == 0)
			{
				params.filename = line;
				params.fast_boot = true;
				s_sh_disc = line;
				live("[ps6core] game: %s (%lld bytes, fast boot)\n", line, static_cast<long long>(st.st_size));
			}
			else if (n)
				live("[ps6core] game: %s not found (errno %d): booting the BIOS menu\n", line, errno);
		}
		if (f)
			fclose(f);
	}
	Error err;
	g_orbis_overlay_mode.store(0, std::memory_order_relaxed); // the app's FPS/perf box (its text is stubbed out here)
	const VMBootResult res = VMManager::Initialize(params, &err);
	live("[ps6core] Initialize = %d (%s) at t+%.1fs\n", static_cast<int>(res), err.GetDescription().c_str(), now_s() - s_t0);
	if (res != VMBootResult::StartupSuccess)
	{
		printf("ps6core: done\n");
		return 1;
	}
	log_cpus("running");
	s_ee_thread = pthread_self();
	s_ee_thread_set = true;
	// core32: the VM stays paused (Initialize leaves it so) until the TV side turns the console's screen on: the first
	// boot needs no reset, and later "on"s resume the game where it was (no fresh boot, no reset at all)
	live("[ps6core] core34: waiting for the console's screen - the shelf opens when it turns on\n");
	{
		pthread_t sh;
		if (pthread_create(&sh, nullptr, shelf_thread, nullptr) == 0) // core33: the shelf (idle until the screen turns on)
			pthread_detach(sh);
	}
	unsigned exits = 0;
	for (;;)
	{
		const VMState st = VMManager::GetState();
		if (st == VMState::Running)
		{
			s_vm_ran = true;
			VMManager::Execute();
			if (++exits < 50 || (exits % 1000) == 0)
				printf("[ps6core] Execute returned #%u, state %d, ee pc %08x\n", exits, static_cast<int>(VMManager::GetState()),
					cpuRegs.pc);
			continue;
		}
		if (st == VMState::Shutdown || st == VMState::Stopping)
			break;
		if (st == VMState::Resetting) // a reset asked for while running: finish it here (PCSX2's own loop does the same)
		{
			VMManager::Reset();
			live("[ps6core] console: reset done, running\n");
			s_gss_new = true; // the module's GS starts over from the reset GS
			continue;
		}
		if (st == VMState::Paused)
		{
			const int r = s_console_req.exchange(-1); // first: a pause asked for before the shelf's X is spent here
			const int play = s_play_req.exchange(-1);
			if (play >= 0)
			{
				shelf_play_on_cpu_thread(play);
				continue;
			}
			if (r == 1)
			{
				live("[ps6core] console: on - %s\n", s_vm_ran.load() ? "resuming" : "the game starts");
				s_gss_new = true; // a fresh GS header for the TV side either way
				VMManager::SetPaused(false);
				continue;
			}
		}
		usleep(10000);
	}
	fflush(nullptr);
	live("[ps6core] the VM stopped (state %d)\nps6core: done\n", static_cast<int>(VMManager::GetState()));
	_exit(0);
}
