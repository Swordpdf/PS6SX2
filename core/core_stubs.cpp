// ps6sx2 step 4c (2026-12-11, AI-assisted): what the PS5SX2 core objects take from the app's own files (main-boot.cpp,
// orbis-shims/demo_renderer.cpp), which the core payload leaves out. The values are the app's defaults; the
// functions belong to the shelf, the pad, the in-game menu and the display, none of which the payload has.

#include <atomic>
#include <cstdint>
#include <string>
#include <unistd.h>
#include <vector>

// main-boot.cpp globals
bool g_orbis_sw_on_gl = false;
bool g_orbis_scan_usb = false;
bool g_orbis_bios_only = false;
unsigned g_orbis_fw_version = 0;
std::vector<uint32_t> g_orbis_watermark;
int g_orbis_watermark_w = 0, g_orbis_watermark_h = 0;
std::atomic<int> g_orbis_ingame_request{0};
std::atomic<int> g_orbis_fast_speed{0};
std::atomic<int> g_orbis_filter_cycle{0};
std::atomic<unsigned> g_orbis_stick_deflection{0};
extern "C" int g_orbis_test_build = 0;
extern "C" volatile unsigned long long orbis_fault_count = 0;

// main-boot.cpp functions
void orbis_reload_gs_ini_cpu() {}
void OrbisReadbackAutoCpu() {}
void OrbisBuzzPump() {}
void OrbisBackToMenuCpu() {}
void OrbisChangeDiscCpu(int) {}
void OrbisInGameMenuPauseCpu() {}
bool OrbisLeaveWaitingForSave() { return false; }
const char* OrbisLaunchPathText() { return ""; }
const char* OrbisGameIniPath() { return ""; }
std::string OrbisBezelDirectory() { return std::string(); }
std::string OrbisUserAgentProduct() { return "PS5SX2"; }
std::string OrbisTexturesGameDir(const std::string&, std::string& how)
{
	how.clear();
	return std::string();
}
[[noreturn]] void OrbisExitApp(int status)
{
	_exit(status);
}
extern "C" void orbis_pad_vibration(unsigned, float, float) {}

// demo_renderer.cpp: text into an RGBA picture (the app's watermark and overlays)
extern "C" void orbis_text_rgba(uint32_t*, unsigned, unsigned, unsigned, unsigned, const char*, unsigned, uint32_t) {}

// The Vulkan driver's entry point (RADV is not linked: the payload uses the software renderer's CPU device only).
extern "C" void* vk_icdGetInstanceProcAddr(void*, const char*)
{
	return nullptr;
}

// Audio output from the payload only when opts sound= is on (the default; core_main.cpp, linker --wrap).
#include <cstdio>
extern "C" int g_ps6_sound;
extern "C" int __real_sceAudioOutOpen(int, int, int, unsigned, unsigned, unsigned);
extern "C" int __wrap_sceAudioOutOpen(int user, int type, int index, unsigned len, unsigned freq, unsigned param)
{
	if (!g_ps6_sound)
	{
		printf("[ps6core] sceAudioOutOpen refused (sound=0)\n");
		return -1;
	}
	const int h = __real_sceAudioOutOpen(user, type, index, len, freq, param);
	printf("[ps6core] sceAudioOutOpen(user %d, type %d, %u frames, %u Hz, param %u) -> %#x\n", user, type, len, freq, param, h);
	fflush(stdout);
	return h;
}

// ---------------------------------------------------------------------------------------------------------------
// Direct memory: a payload process gets none (sceKernelGetDirectMemorySize said 0 on the Pro, 12-11 21:02), and
// beside the game none is free anyway. PS5SX2 keeps the PS2's RAM in direct memory (pcsx2/Memory.cpp) and maps parts of
// it at more than one address (common/Linux/LnxHostSys.cpp, fastmem). These wraps (linker --wrap) stand in with
// ordinary memory: one POSIX shared-memory object is the "physical" memory, each allocation a range of it, each
// mapping a MAP_SHARED view of that range, so two views of one range are the same bytes. When no shared-memory
// object can be made, mappings are private anonymous memory (no second views) and that is logged.
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>

static int s_dm_fd = -2;
static long long s_dm_end = 0;
static void dm_open()
{
	if (s_dm_fd != -2)
		return;
	s_dm_fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
	printf("[ps6core] direct memory stand-in: shared-memory object %s (fd %d, errno %d)\n", s_dm_fd >= 0 ? "OK" : "REFUSED: private memory, no second views",
		s_dm_fd, s_dm_fd >= 0 ? 0 : errno);
}
extern "C" long long __wrap_sceKernelGetDirectMemorySize(void)
{
	return 4ll << 30;
}
extern "C" int __wrap_sceKernelAvailableDirectMemorySize(long long, long long, unsigned long long, long long* start, unsigned long long* avail)
{
	if (start)
		*start = s_dm_end;
	if (avail)
		*avail = (4ull << 30) - static_cast<unsigned long long>(s_dm_end);
	return 0;
}
extern "C" int __wrap_sceKernelAllocateDirectMemory(long long, long long, unsigned long long len, unsigned long long align, int type, long long* phys)
{
	dm_open();
	if (align < 0x4000)
		align = 0x4000;
	const long long at = (s_dm_end + static_cast<long long>(align) - 1) & ~(static_cast<long long>(align) - 1);
	if (s_dm_fd >= 0 && ftruncate(s_dm_fd, at + static_cast<long long>(len)) != 0)
	{
		printf("[ps6core] direct memory stand-in: %llu MiB refused (errno %d)\n", len >> 20, errno);
		return static_cast<int>(0x8002000c);
	}
	s_dm_end = at + static_cast<long long>(len);
	*phys = at;
	printf("[ps6core] direct memory stand-in: %llu MiB (type %d) at offset %#llx\n", len >> 20, type, at);
	return 0;
}
extern "C" int __wrap_sceKernelMapDirectMemory(void** addr, unsigned long long len, int prot, int flags, long long phys, unsigned long long)
{
	const int p = ((prot & 0x11) ? PROT_READ : 0) | ((prot & 0x22) ? PROT_WRITE : 0) | ((prot & 0x4) ? PROT_EXEC : 0);
	const int fixed = (flags & 0x10) ? MAP_FIXED : 0;
	void* r = s_dm_fd >= 0 ? mmap(*addr, len, p, MAP_SHARED | fixed, s_dm_fd, phys)
						   : mmap(*addr, len, p, MAP_PRIVATE | MAP_ANON | fixed, -1, 0);
	static int s_logged = 0;
	if (s_logged++ < 12 || r == MAP_FAILED)
		printf("[ps6core] direct memory stand-in: map %llu KiB of offset %#llx at %p (asked %p%s, prot %#x) -> %s\n", len >> 10, phys,
			r == MAP_FAILED ? nullptr : r, *addr, fixed ? " fixed" : "", prot, r == MAP_FAILED ? strerror(errno) : "ok");
	if (r == MAP_FAILED)
		return static_cast<int>(0x8002000c);
	*addr = r;
	return 0;
}
extern "C" int __wrap_sceKernelReleaseDirectMemory(long long, unsigned long long)
{
	return 0;
}
