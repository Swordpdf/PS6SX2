// ps6sx2 plan D (AI-assisted, 2026-12-12): PCSX2's GS - the hardware renderer on Vulkan, with no window - inside the
// the in-game module, fed by the PS5SX2 core payload with a GS stream in PCSX2's GS dump packet form (GSDump.cpp: transfers,
// register sets, vsyncs, FIFO reads). C entry points for the module (m3b3/tvcard.inc); everything else in the bundle
// is local to it. One thread only: the module's GS thread calls all of these.
#include "GS/GS.h"
#include "GS/Renderers/Common/GSRenderer.h"
#include "GS/Renderers/Common/GSDevice.h"
#include "Config.h"
#include "MemoryTypes.h"
#include "common/Console.h"

#include <chrono>
#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <vector>

alignas(64) static u8 s_regs[Ps2MemSize::GSregs]; // the GS privileged registers (GSopen's basemem)
static bool s_open = false;
static void (*s_log)(const char*) = nullptr;
static std::vector<u32> s_px;

void ps2gs_logf(const char* fmt, ...)
{
	if (!s_log)
		return;
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	s_log(buf);
}

// PCSX2's own messages (Console / Log) into the module's log, capped so a chatty game cannot flood it
static unsigned s_pcsx2_msgs = 0;
static void pcsx2_log_host(LOGLEVEL level, ConsoleColors, std::string_view msg)
{
	if (!s_log || msg.empty())
		return;
	const unsigned n = ++s_pcsx2_msgs;
	if (n > 400 && (n % 200) != 0)
		return;
	char buf[400];
	const int k = snprintf(buf, sizeof(buf), "pcsx2%s: %.*s%s", level <= LOGLEVEL_ERROR ? " ERROR" : (level == LOGLEVEL_WARNING ? " warning" : ""),
		static_cast<int>(msg.size() > 340 ? 340 : msg.size()), msg.data(), (msg.back() == '\n') ? "" : "\n");
	if (k > 0)
		s_log(buf);
}

// "key=value key=value ..." (spaces, commas or new lines between): PCSX2's GS options this open uses. Unknown keys are
// logged and skipped. renderer=hw|sw|null; log=0..6 (LOGLEVEL, 2 = warnings, the default).
static GSRendererType parse_opts(const char* opts, Pcsx2Config::GSOptions& gs, int* loglevel)
{
	GSRendererType r = GSRendererType::VK;
	if (!opts)
		return r;
	const char* p = opts;
	while (*p)
	{
		while (*p == ' ' || *p == ',' || *p == '\n' || *p == '\r' || *p == '\t')
			p++;
		if (!*p)
			break;
		char key[40] = {}, val[40] = {};
		int k = 0;
		while (*p && *p != '=' && *p != ' ' && *p != ',' && *p != '\n' && *p != '\r' && k < 39)
			key[k++] = *p++;
		int v = 0;
		if (*p == '=')
		{
			p++;
			while (*p && *p != ' ' && *p != ',' && *p != '\n' && *p != '\r' && v < 39)
				val[v++] = *p++;
		}
		while (*p && *p != ' ' && *p != ',' && *p != '\n' && *p != '\r')
			p++;
		const int iv = atoi(val);
		const bool bv = iv != 0;
#define OPT(name, field, type) else if (!strcmp(key, name)) gs.field = static_cast<type>(iv);
#define OPTB(name, field) else if (!strcmp(key, name)) gs.field = bv;
		if (!strcmp(key, "renderer"))
		{
			// tvgs11c: never the software renderer inside the game - its rasterizer threads crashed the game (12-12 04:11)
			r = !strcmp(val, "null") ? GSRendererType::Null : GSRendererType::VK;
			if (!strcmp(val, "sw"))
				ps2gs_logf("ps2gs: renderer=sw refused inside the game (it crashed it) - the Vulkan renderer instead\n");
		}
		else if (!strcmp(key, "upscale"))
			gs.UpscaleMultiplier = static_cast<float>(iv > 0 ? iv : 1);
		else if (!strcmp(key, "log"))
			*loglevel = iv;
		OPT("blend", AccurateBlendingUnit, AccBlendLevel)
		OPT("dither", Dithering, u8)
		OPT("filter", TextureFiltering, BiFiltering)
		OPT("trifilter", TriFilter, TriFiltering)
		OPT("preload", TexturePreloading, TexturePreloadingLevel)
		OPT("download", HWDownloadMode, GSHardwareDownloadMode)
		OPT("autoflush", UserHacks_AutoFlush, GSHWAutoFlushLevel)
		OPT("halfpixel", UserHacks_HalfPixelOffset, GSHalfPixelOffset)
		OPT("roundsprite", UserHacks_RoundSprite, s8)
		OPT("cpusprite", UserHacks_CPUSpriteRenderBW, u8)
		OPT("cpuclut", UserHacks_CPUCLUTRender, u8)
		OPT("texinrt", UserHacks_TextureInsideRt, GSTextureInRtMode)
		OPT("barriers", OverrideTextureBarriers, s8)
		OPT("depthfeedback", DepthFeedbackMode, GSDepthFeedbackMode)
		OPT("swthreads", SWExtraThreads, u16)
		OPT("interlace", InterlaceMode, GSInterlaceMode)
		OPTB("mipmap", HWMipmap)
		OPTB("palconv", GPUPaletteConversion)
		OPTB("manualhacks", ManualUserHacks)
		OPTB("fbfetch_off", DisableFramebufferFetch)
		OPTB("vsexpand_off", DisableVertexShaderExpand)
		OPTB("safe_off", UserHacks_DisableSafeFeatures)
		OPTB("cpufbconv", UserHacks_CPUFBConversion)
		OPTB("spingpu", HWSpinGPUForReadbacks)
		OPTB("spincpu", HWSpinCPUForReadbacks)
		OPTB("accalpha", HWAccurateAlphaTest)
		OPTB("aa1", HWAA1)
		OPTB("preloadframe", PreloadFrameWithGSData)
		else
			ps2gs_logf("ps2gs: unknown option '%s' skipped\n", key);
#undef OPT
#undef OPTB
	}
	return r;
}

// plan D, live-reloadable plugin (12-12): open with options (see parse_opts); the module's log gets PCSX2's messages
// tvgs10b (12-12): the driver keeps compiled shaders on disk only when PS5VK_SHADER_CACHE_DIR is set (else it tries
// /app0, read-only, and compiles every pipeline's shaders again - a GS open compiled its 24 distinct shaders 280+ times).
// Set before the first compile: later opens (and later launches) load them from /data instead.
#define PS2GS_SHADER_CACHE "/data/ps5-fg/tvgs-shader-cache"
static void ps2gs_shader_cache(void)
{
	const char* cur = getenv("PS5VK_SHADER_CACHE_DIR");
	if (cur && *cur)
	{
		ps2gs_logf("ps2gs: driver shader cache %s\n", cur);
		return;
	}
	(void)mkdir(PS2GS_SHADER_CACHE, 0777);
	const int rc = setenv("PS5VK_SHADER_CACHE_DIR", PS2GS_SHADER_CACHE, 1);
	ps2gs_logf("ps2gs: driver shader cache %s (setenv rc %d)\n", PS2GS_SHADER_CACHE, rc);
}

// tvgs12 (12-12): the driver environment the PS5SX2 app sets (coreorbis/main-boot.cpp, vk-285-*), which the GS inside
// the game never had: per-draw full state, the write-after-read drain (R&C's clear-colour blocks), lazy target flushes, GPU
// texture uploads, and the live flag folder with the release's switch files - vk_async above all: the queue runs on
// the driver's worker thread, so the GS thread no longer sits inside vkQueueSubmit (953 ms of every second at 04:20).
// Read when a device is created (each GS open); the flag files are read about once a second while it runs, so one
// can be added or removed live. vk_fastpoll (a 100 ms spin per wait) is left out beside the game.
#define PS2GS_FLAGS "/data/ps5-fg/tvgs-flags"
static void ps2gs_driver_env(void)
{
	static const char* const kEnv[][2] = {{"PS5VK_FULL_STATE", "1"}, {"PS5VK_LAZY_TARGET_FLUSH", "1"},
		{"PS5VK_WAR_BARRIER", "1"}, {"PS5VK_GPU_UPLOAD", "1"}, {"PS5VK_LIVE_DIR", PS2GS_FLAGS}};
	static const char* const kFlags[] = {"vk_async", "vk_deferflush", "vk_depthwait", "vk_gpuwait", "vk_latewait",
		"vk_nocrumbs", "vk_noevict"};
	struct stat st;
	if (stat(PS2GS_FLAGS, &st) != 0)
	{
		// first time only: the release's set; after that the folder is the switch board (add or remove files live)
		(void)mkdir(PS2GS_FLAGS, 0777);
		for (const char* f : kFlags)
		{
			char path[128];
			snprintf(path, sizeof(path), "%s/%s", PS2GS_FLAGS, f);
			if (FILE* fp = fopen(path, "w"))
				fclose(fp);
		}
	}
	char line[400];
	int n = snprintf(line, sizeof(line), "ps2gs: driver environment:");
	for (const auto& e : kEnv)
	{
		(void)setenv(e[0], e[1], 0);
		const char* v = getenv(e[0]);
		n += snprintf(line + n, sizeof(line) - n, " %s=%s", e[0], v ? v : "-");
	}
	n += snprintf(line + n, sizeof(line) - n, " | flags on:");
	for (const char* f : kFlags)
	{
		char path[128];
		snprintf(path, sizeof(path), "%s/%s", PS2GS_FLAGS, f);
		if (stat(path, &st) == 0 && n < static_cast<int>(sizeof(line)) - 20)
			n += snprintf(line + n, sizeof(line) - n, " %s", f);
	}
	ps2gs_logf("%s\n", line);
}

extern "C" __attribute__((visibility("default"))) int ps2gs_open2(void (*logf)(const char*), const char* opts)
{
	s_log = logf;
	if (s_open)
		return 0;
	ps2gs_shader_cache();
	ps2gs_driver_env();
	Pcsx2Config::GSOptions gs;
	gs.Renderer = GSRendererType::VK;
	gs.UpscaleMultiplier = 1.0f;
	gs.VsyncEnable = false;
	gs.OsdShowFPS = gs.OsdShowSpeed = gs.OsdShowGPU = gs.OsdShowResolution = gs.OsdShowGSStats = false;
	int loglevel = LOGLEVEL_WARNING;
	const GSRendererType r = parse_opts(opts, gs, &loglevel);
	gs.Renderer = r;
	s_pcsx2_msgs = 0;
	Log::SetHostOutputLevel(static_cast<LOGLEVEL>(loglevel), pcsx2_log_host);
	EmuConfig.GS = gs;
	std::memset(s_regs, 0, sizeof(s_regs));
	ps2gs_logf("ps2gs: GSopen (%s, no window, upscale %.0f, blend %d, dither %d, filter %d, mipmap %d, preload %d, "
			   "download %d, autoflush %d) opts \"%s\"\n",
		r == GSRendererType::SW ? "software" : (r == GSRendererType::Null ? "null" : "Vulkan"), gs.UpscaleMultiplier,
		static_cast<int>(gs.AccurateBlendingUnit), static_cast<int>(gs.Dithering), static_cast<int>(gs.TextureFiltering),
		static_cast<int>(gs.HWMipmap), static_cast<int>(gs.TexturePreloading), static_cast<int>(gs.HWDownloadMode),
		static_cast<int>(gs.UserHacks_AutoFlush), opts ? opts : "");
	if (!GSopen(gs, r, s_regs, GSVSyncMode::Disabled, false))
	{
		ps2gs_logf("ps2gs: GSopen failed\n");
		return -1;
	}
	s_open = true;
	ps2gs_logf("ps2gs: open, renderer %p\n", static_cast<void*>(g_gs_renderer.get()));
	return 0;
}

// the plugin's API version (the module checks it before it uses a loaded plugin)
extern "C" __attribute__((visibility("default"))) int ps2gs_api_version()
{
	return 2;
}

extern "C" __attribute__((visibility("default"))) int ps2gs_open(void (*logf)(const char*), int upscale)
{
	s_log = logf;
	if (s_open)
		return 0;
	Pcsx2Config::GSOptions gs; // PCSX2's defaults, then what a GS without a window and without a VM needs
	gs.Renderer = GSRendererType::VK;
	gs.UpscaleMultiplier = static_cast<float>(upscale > 0 ? upscale : 1);
	gs.VsyncEnable = false;
	gs.OsdShowFPS = gs.OsdShowSpeed = gs.OsdShowGPU = gs.OsdShowResolution = gs.OsdShowGSStats = false;
	EmuConfig.GS = gs;
	std::memset(s_regs, 0, sizeof(s_regs));
	ps2gs_logf("ps2gs: GSopen (Vulkan, no window, upscale %d)\n", upscale > 0 ? upscale : 1);
	if (!GSopen(gs, GSRendererType::VK, s_regs, GSVSyncMode::Disabled, false))
	{
		ps2gs_logf("ps2gs: GSopen failed\n");
		return -1;
	}
	s_open = true;
	ps2gs_logf("ps2gs: open, renderer %p\n", static_cast<void*>(g_gs_renderer.get()));
	return 0;
}

// the dump header's state (GSState::Freeze) + the privileged registers it was taken with
extern "C" __attribute__((visibility("default"))) int ps2gs_load_state(const void* state, unsigned state_bytes,
	const void* regs, unsigned regs_bytes)
{
	if (!s_open)
		return -1;
	std::memcpy(s_regs, regs, regs_bytes < sizeof(s_regs) ? regs_bytes : sizeof(s_regs));
	freezeData fd = {static_cast<int>(state_bytes), static_cast<u8*>(const_cast<void*>(state))};
	return GSfreeze(FreezeAction::Load, &fd);
}

// a dump Transfer packet: index = the GSState::Transfer<index> it came from (0 PATH1 with its VU1-memory address,
// 1 PATH2... as GS.cpp's GSgifTransfer1/2/3, 3 = GSgifTransfer, all of the core's in this build)
extern "C" __attribute__((visibility("default"))) void ps2gs_transfer(int index, const void* data, unsigned bytes)
{
	if (!s_open || bytes < 16)
		return;
	switch (index)
	{
		case 0:
		{
			alignas(16) static u8 vu1[16384];
			if (bytes > sizeof(vu1))
				return;
			std::memcpy(vu1 + sizeof(vu1) - bytes, data, bytes);
			GSgifTransfer1(vu1, sizeof(vu1) - bytes);
			break;
		}
		case 1:
			GSgifTransfer2(static_cast<u8*>(const_cast<void*>(data)), bytes / 16);
			break;
		case 2:
			GSgifTransfer3(static_cast<u8*>(const_cast<void*>(data)), bytes / 16);
			break;
		default:
			GSgifTransfer(static_cast<const u8*>(data), bytes / 16);
			break;
	}
}

// the privileged register set's size in the stream (sizeof(GSPrivRegSet): the header's and each Registers packet's)
extern "C" __attribute__((visibility("default"))) unsigned ps2gs_regs_bytes()
{
	return static_cast<unsigned>(sizeof(GSPrivRegSet));
}

// a dump Registers packet: the privileged register set as the EE left it
extern "C" __attribute__((visibility("default"))) void ps2gs_regs(const void* regs, unsigned bytes)
{
	std::memcpy(s_regs, regs, bytes < sizeof(s_regs) ? bytes : sizeof(s_regs));
}

// tvgs12b: TV copies this run - fresh ones (a new frame) and all (fresh + the last picture again); the stats line
static unsigned long long s_tv_calls = 0, s_tv_fresh = 0;
// tvgs11c: where the GS thread's time goes - PS5SX2's own Vulkan wait counters (VKOrbisTiming.h), every 10 s
extern unsigned long long g_orbis_vkw_ns[10], g_orbis_vkw_n[10], g_orbis_vkw_max_ns[10];
extern unsigned long long g_orbis_readback_n, g_orbis_readback_bytes, g_orbis_readback_wait_ns, g_orbis_readback_wait_n,
	g_orbis_readback_wait_max_ns;
void ps2gs_tv_age(unsigned long long* n, unsigned long long* ns, unsigned long long* max_ns); // GSRenderer.cpp
static void ps2gs_wait_stats(void)
{
	static unsigned long long t0 = 0, p_ns[10], p_n[10], p_rb, p_rbw, p_rbn;
	const unsigned long long now = static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
	if (!t0)
	{
		t0 = now;
		for (int k = 0; k < 10; k++)
			p_ns[k] = g_orbis_vkw_ns[k], p_n[k] = g_orbis_vkw_n[k], g_orbis_vkw_max_ns[k] = 0;
		p_rb = g_orbis_readback_n, p_rbw = g_orbis_readback_wait_ns, p_rbn = g_orbis_readback_wait_n;
		return;
	}
	if (now - t0 < 10000000000ull)
		return;
	const double s = (now - t0) / 1e9;
	static const char* const names[7] = {"cmdbuf reuse", "submit+wait", "fence counter", "acquire", "submit", "present", "idle"};
	char line[480];
	int n = snprintf(line, sizeof(line), "ps2gs: GPU waits per s:");
	for (int k = 0; k < 7; k++)
	{
		const unsigned long long dn = g_orbis_vkw_n[k] - p_n[k], dns = g_orbis_vkw_ns[k] - p_ns[k];
		if (dn && n < static_cast<int>(sizeof(line)) - 60)
			n += snprintf(line + n, sizeof(line) - n, " %s %.0f ms (%.0f calls, max %.0f ms)", names[k], dns / 1e6 / s, dn / s,
				g_orbis_vkw_max_ns[k] / 1e6);
		p_n[k] = g_orbis_vkw_n[k], p_ns[k] = g_orbis_vkw_ns[k], g_orbis_vkw_max_ns[k] = 0;
	}
	static unsigned long long p_calls = 0, p_fresh = 0;
	unsigned long long an = 0, ans = 0, amax = 0;
	ps2gs_tv_age(&an, &ans, &amax);
	ps2gs_logf("%s | readbacks %.1f per s, waits %.0f ms per s (%.1f, max %.0f ms) | TV copies %.1f per s, %.1f fresh, "
		"picture age %.1f ms (max %.1f)\n", line,
		(g_orbis_readback_n - p_rb) / s, (g_orbis_readback_wait_ns - p_rbw) / 1e6 / s, (g_orbis_readback_wait_n - p_rbn) / s,
		g_orbis_readback_wait_max_ns / 1e6, (s_tv_calls - p_calls) / s, (s_tv_fresh - p_fresh) / s, an ? ans / 1e6 / an : 0.0,
		amax / 1e6);
	p_calls = s_tv_calls, p_fresh = s_tv_fresh;
	p_rb = g_orbis_readback_n, p_rbw = g_orbis_readback_wait_ns, p_rbn = g_orbis_readback_wait_n, g_orbis_readback_wait_max_ns = 0;
	t0 = now;
}

extern "C" __attribute__((visibility("default"))) void ps2gs_vsync(int field)
{
	if (s_open)
	{
		GSvsync(static_cast<u32>(field), true);
		ps2gs_wait_stats();
	}
}

// a dump ReadFIFO packet: the GS's local memory back to the EE (qwc quadwords into out, (qwc + 1) * 16 bytes of room)
extern "C" __attribute__((visibility("default"))) void ps2gs_readfifo(unsigned qwc, void* out)
{
	if (s_open)
		GSInitAndReadFIFO(static_cast<u8*>(out), qwc);
}

// the last frame the GS put out, scaled into w x h RGBA (aspect kept, black around); 0 = done
// tvgs12b: the copy ring (GSRenderer::TvSnapshotAsync, no GPU wait) unless the live flag file tv_synccopy is there;
// tvgs12c: each ring copy is submitted at once unless the flag file tv_nosubmit is there
static bool s_tv_submit = true;
// tvgs12d: the copy recorded inside the vsync's own submit (GSDeviceVK::BeginPresent) unless the flag file tv_nohook
void ps2gs_tv_hook(bool on); // GSRenderer.cpp
static bool s_tv_hook = false;
// tvgs12e set TCP_NODELAY on the module's controller connection from here (a module symbol); tvgs13: the module
// sets it itself when the connection starts - nothing of the module's is touched from the GS any more

static bool ps2gs_tv_sync(void)
{
	static unsigned long long t_ns = 0;
	static bool on = false;
	const unsigned long long now = static_cast<unsigned long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
	if (now - t_ns > 1000000000ull)
	{
		struct stat st;
		const bool v = stat(PS2GS_FLAGS "/tv_synccopy", &st) == 0;
		const bool sub = stat(PS2GS_FLAGS "/tv_nosubmit", &st) != 0;
		const bool hook = !v && stat(PS2GS_FLAGS "/tv_nohook", &st) != 0;
		if (v != on || sub != s_tv_submit || hook != s_tv_hook || !t_ns)
			ps2gs_logf("ps2gs: TV frame copy: %s\n", v ? "waits for the GPU (flag tv_synccopy)"
				: hook ? "ring of 3, no GPU wait, recorded inside each vsync's own submit"
				: sub ? "ring of 3, no GPU wait, each copy submitted at once (flag tv_nohook)"
				: "ring of 3, no GPU wait, copies go with the next vsync (flags tv_nohook + tv_nosubmit)");
		if (hook != s_tv_hook || !t_ns)
			ps2gs_tv_hook(hook);
		on = v, s_tv_submit = sub, s_tv_hook = hook, t_ns = now;
	}
	return on;
}

extern "C" __attribute__((visibility("default"))) int ps2gs_frame(unsigned* rgba, int w, int h)
{
	if (!s_open || !g_gs_renderer)
		return -1;
	s_tv_calls++;
	if (!ps2gs_tv_sync())
	{
		u32 fresh = 0;
		if (!g_gs_renderer->TvSnapshotAsync(static_cast<u32>(w), static_cast<u32>(h), rgba, &fresh, s_tv_submit))
			return -2;
		s_tv_fresh += fresh;
		return 0;
	}
	g_gs_renderer->TvSnapshotReset();
	s_tv_fresh++;
	u32 ow = 0, oh = 0;
	if (!g_gs_renderer->SaveSnapshotToMemory(static_cast<u32>(w), static_cast<u32>(h), true, false, &ow, &oh, &s_px) ||
		ow == 0 || oh == 0)
		return -2;
	const u32 cw = ow < static_cast<u32>(w) ? ow : static_cast<u32>(w), ch = oh < static_cast<u32>(h) ? oh : static_cast<u32>(h);
	for (u32 y = 0; y < ch; y++)
		std::memcpy(rgba + static_cast<size_t>(y) * w, s_px.data() + static_cast<size_t>(y) * ow, cw * 4);
	return 0;
}

extern "C" __attribute__((visibility("default"))) void ps2gs_close()
{
	ps2gs_tv_hook(false); // tvgs12d: no copies from the present path while the GS closes
	s_tv_hook = false;
	if (s_open && g_gs_renderer)
		g_gs_renderer->TvSnapshotReset(); // the copy ring's download textures go before the device does
	if (s_open)
		GSclose();
	s_open = false;
	Log::SetHostOutputLevel(LOGLEVEL_NONE, nullptr);
}
