// ps6sx2 plan D (AI-assisted, 2026-12-12): what the GS bundle calls outside the GS that has to work when it runs
// inside the in-game module - no VM, no window, no settings file, no UI. Everything else it names is an empty stand-in
// (ps2gs_asmstubs.S, generated); none of those run on the bundle's paths.
#include "Host.h"
#include "VMManager.h"
#include "MTGS.h"
#include "PerformanceMetrics.h"
#include "Counters.h"
#include "Memory.h"
#include "GS.h"
#include "GS/GS.h"
#include "GS/Renderers/HW/GSTextureReplacements.h"
#include "ImGui/ImGuiManager.h"
#include "common/Image.h"
#include "common/WindowInfo.h"

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <optional>
#include <set>
#include <string>

void ps2gs_logf(const char* fmt, ...);

// translations: the text as it is; a lasting copy where a pointer or view has to outlive the call
static const std::string& intern(std::string_view s)
{
	static std::mutex mu;
	static std::set<std::string, std::less<>> all;
	std::lock_guard<std::mutex> lock(mu);
	auto it = all.find(s);
	if (it == all.end())
		it = all.emplace(s).first;
	return *it;
}
std::string Host::TranslateToString(const std::string_view, const std::string_view msg) { return std::string(msg); }
const char* Host::TranslateToCString(const std::string_view, const std::string_view msg) { return intern(msg).c_str(); }
std::string_view Host::TranslateToStringView(const std::string_view, const std::string_view msg) { return intern(msg); }

// settings: PCSX2's defaults (the bundle's own GSOptions are set by ps2gs_open)
std::string Host::GetStringSettingValue(const char*, const char*, const char* default_value)
{
	return default_value ? default_value : "";
}
bool Host::GetBaseBoolSettingValue(const char*, const char*, bool default_value) { return default_value; }

// messages go to the module's log
void Host::ReportFormattedErrorAsync(const std::string_view title, const char* format, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, format);
	vsnprintf(buf, sizeof(buf), format, ap);
	va_end(ap);
	ps2gs_logf("ps2gs: error (%.*s): %s\n", static_cast<int>(title.size()), title.data(), buf);
}
void Host::ReportErrorAsync(const std::string_view title, const std::string_view message)
{
	ps2gs_logf("ps2gs: error (%.*s): %.*s\n", static_cast<int>(title.size()), title.data(), static_cast<int>(message.size()),
		message.data());
}
void Host::AddIconOSDMessage(std::string key, const char*, const std::string_view message, float)
{
	ps2gs_logf("ps2gs: [%s] %.*s\n", key.c_str(), static_cast<int>(message.size()), message.data());
}
void Host::AddKeyedOSDMessage(std::string key, std::string message, float)
{
	ps2gs_logf("ps2gs: [%s] %s\n", key.c_str(), message.c_str());
}

// no window: GSDeviceVK runs surfaceless and ps2gs_frame reads the picture back
std::optional<WindowInfo> Host::AcquireRenderWindow(bool)
{
	WindowInfo wi;
	wi.type = WindowInfo::Type::Surfaceless;
	return wi;
}
void Host::BeginPresentFrame() {}
void Host::ReleaseRenderWindow() {}

// no VM here: the game runs in the core payload
std::string VMManager::GetDiscSerial() { return {}; }
u32 VMManager::GetDiscCRC() { return 0; }
bool VMManager::HasValidVM() { return true; }
LimiterModeType VMManager::GetLimiterMode() { return LimiterModeType::Nominal; }
float VMManager::GetTargetSpeed() { return 1.0f; }
std::string VMManager::GetTitle(bool) { return {}; }
const std::vector<u32>& VMManager::Internal::GetSoftwareRendererProcessorList()
{
	static const std::vector<u32> none;
	return none;
}

// no GS thread of PCSX2's own: the module's GS thread is the caller of everything
void MTGS::ApplySettings() {}
void MTGS::RunOnGSThread(AsyncCallType func)
{
	if (func)
		func();
}
void MTGS::ToggleSoftwareRendering() {}
int MTGS::GetCurrentVsyncQueueSize() { return 0; }
void MTGS::WaitGS(bool, bool, bool) {}

double GetVerticalFrequency() { return 59.94; }
const char* ReportVideoMode() { return "NTSC"; }
const char* ReportInterlaceMode() { return "Interlaced"; }
u8* SysMemory::GetCodePtr(size_t) { return nullptr; } // the software renderer's code area: not in the bundle's paths
bool FMVstarted = false;

void PerformanceMetrics::Update(bool, bool, bool) {}
void PerformanceMetrics::OnGPUPresent(float, u64, u64) {}
void PerformanceMetrics::SetGSSWThreadCount(u32) {}
void PerformanceMetrics::SetGSSWThread(u32, Threading::ThreadHandle) {}
PerformanceMetrics::InternalFPSMethod PerformanceMetrics::GetInternalFPSMethod() { return InternalFPSMethod::None; }
float PerformanceMetrics::GetSpeed() { return 100.0f; }
float PerformanceMetrics::GetAverageFrameTime() { return 0.0f; }
float PerformanceMetrics::GetMinimumFrameTime() { return 0.0f; }
float PerformanceMetrics::GetMaximumFrameTime() { return 0.0f; }
double PerformanceMetrics::GetCPUThreadUsage() { return 0.0; }
float PerformanceMetrics::GetGSThreadUsage() { return 0.0f; }
float PerformanceMetrics::GetVUThreadUsage() { return 0.0f; }
u32 PerformanceMetrics::GetGSSWThreadCount() { return 0; }
double PerformanceMetrics::GetGSSWThreadUsage(u32) { return 0.0; }

GSTextureReplacements::ReplacementTextureLoader GSTextureReplacements::GetLoader(const std::string_view) { return nullptr; }
bool GSTextureReplacements::SavePNGImage(const std::string&, u32, u32, const u8*, u32) { return false; }

bool ImGuiManager::Initialize() { return true; } // GSopen asks; nothing draws a UI in the bundle

RGBA8Image::RGBA8Image() = default;
RGBA8Image::RGBA8Image(RGBA8Image&& move) : Image(std::move(move)) {}
bool RGBA8Image::SaveToFile(const char*, u8) const { return false; }

// common/Console.cpp asks whether stdout is a terminal (for colours); isatty is only in libScePosixForWebKit, which the
// module does not import
extern "C" int isatty(int) { return 0; }

// orbis-shims/orbis_paths.cpp is left out of the bundle: inside the game every PS5SX2 switch (/data/PCSX2/flags) reads as off and
// none of its settings files (gs.ini, live.ini) are read, whatever the owner set for the standalone emulator; its logs go
// to /data/ps5-fg/logs/ps2gs-<name>
bool OrbisFlag(const char*) { return false; }
std::string OrbisFlagPath(const char* name) { return std::string("/data/ps5-fg/ps2gs-noflags/") + name; }
bool OrbisCachedRead(const char*, std::string&) { return false; }
std::string OrbisLogPath(const char* name) { return std::string("/data/ps5-fg/logs/ps2gs-") + name; }

// plan D (12-12): PS5SX2's fatal exit (a lost GPU device: OrbisVkHangExit) must not end the game. In the module abort() is
// __wrap_abort (tvcard.inc): on the GS thread it jumps back to the GS thread's loop (the GS is given up, the game goes on);
// anywhere else it is the real abort.
void ps2gs_logf(const char* fmt, ...);
[[noreturn]] void OrbisExitApp(int status)
{
	ps2gs_logf("ps2gs: OrbisExitApp(%d) - the GS stops here (see ps2gs-vkhang.txt for a lost GPU device)\n", status);
	abort();
}

// a failed check (pxAssert / pxFailRel: "Memory allocation failed" in GrowBuffer, tvgs8 12-12) into the GS log, then abort
// (__wrap_abort: the GS thread goes back to its loop, the game goes on)
void pxOnAssertFail(const char* file, int line, const char* func, const char* msg)
{
	ps2gs_logf("ps2gs: CHECK FAILED %s:%d in %s: %s\n", file ? file : "?", line, func ? func : "?", msg ? msg : "");
	abort();
}
