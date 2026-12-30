#include "potoo/potoo_engine.h"
#include "potoo/follow.h"
#include "potoo/lan_engine.h"
#include "potoo/others.h"
#include "potoo/patch.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "ppsspp_config.h"
#include "Common/CPUDetect.h"
#include "Common/Data/Format/JSONReader.h"
#include "Common/File/VFS/DirectoryReader.h"
#include "Common/File/VFS/VFS.h"
#include "Common/GPU/GraphicsContext.h"
#include "Common/Data/Text/I18n.h"
#include "Common/GPU/thin3d.h"
#include "Common/Log/LogManager.h"
#include "Common/StringUtils.h"
#include "Common/System/Display.h"
#include "Common/System/NativeApp.h"
#include "Common/System/Request.h"
#include "Common/System/System.h"
#include "Common/Thread/ThreadManager.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/TimeUtil.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/Core.h"
#include "Core/CoreParameter.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/FrameTiming.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HW/Display.h"
#include "Core/HW/StereoResampler.h"
#include "Core/SaveState.h"
#include "Core/Screenshot.h"
#include "Core/System.h"
#include "Core/Util/GameManager.h"
#include "GPU/GPUCommon.h"
#if PPSSPP_PLATFORM(IOS) || PPSSPP_PLATFORM(MAC)
#include "Common/GPU/Metal/MetalGraphicsContext.h"
#include "potoo/share.h"
#define POTOO_METAL 1
#endif

namespace {

struct Options {
	std::string game;
	std::string assets;
	std::string memory;
	std::string others;
	std::string patch;
	std::string patched;
	std::string data;
	std::string mac;
	std::string name;
	std::string groupServer;
	std::string settings;
	std::string picture;
	bool layer = false;
	bool offscreen = false;
	bool jit = false;
	std::string language;
};

constexpr int FRAMES_PER_LOOK = 20;  // A third of a second.

Options g_options;
PotooEventCallback g_callback;
void *g_callbackContext;
void *g_layer;
std::thread g_thread;
std::atomic<bool> g_started{};
std::atomic<bool> g_ending{};
PotooLan g_network;
bool g_hasNetwork;
std::mutex g_pauseLock;
std::condition_variable g_pauseChanged;
bool g_paused;
std::atomic<uint32_t> g_buttons{};
std::atomic<float> g_stickX{};
std::atomic<float> g_stickY{};
std::atomic<uint64_t> g_size{};  // width << 32 | height, in pixels
StereoResampler *g_resampler;
std::mutex g_audioLock;

void Send(PotooEvent event, int64_t value, const char *text) {
	if (g_callback) {
		g_callback(g_callbackContext, event, value, text);
	}
}

// PPSSPP's name for a language tag like "zh-Hant-TW", which is also how its table of the console's languages has it.
std::string LanguageKey(std::string tag) {
	std::transform(tag.begin(), tag.end(), tag.begin(), [](unsigned char c) { return (char)tolower(c); });
	if (startsWith(tag, "zh")) {
		for (const char *part : {"hant", "tw", "hk", "mo"}) {
			if (tag.find(part) != tag.npos) {
				return "zh_TW";
			}
		}
		return "zh_CN";
	}
	for (const char *key : {"ja_JP", "fr_FR", "es_ES", "de_DE", "it_IT", "nl_NL", "pt_PT", "ru_RU", "ko_KR", "th_TH"}) {
		if (tag.substr(0, tag.find_first_of("-_")) == std::string(key, 2)) {
			return key;
		}
	}
	return "en_US";
}

bool ReadOptions(const char *text, Options *options) {
	json::JsonReader reader(text, strlen(text));
	if (!reader.ok()) {
		return false;
	}
	const json::JsonGet root = reader.root();
	options->game = root.getStringOr("game", "");
	options->assets = root.getStringOr("assets", "");
	options->memory = root.getStringOr("memory", "");
	options->others = root.getStringOr("others", "");
	options->patch = root.getStringOr("patch", "");
	options->patched = root.getStringOr("patched", "");
	options->data = root.getStringOr("data", "");
	options->mac = root.getStringOr("mac", "");
	options->name = root.getStringOr("name", "");
	options->groupServer = root.getStringOr("groupServer", "");
	options->picture = root.getStringOr("picture", "");
	options->language = LanguageKey(root.getStringOr("language", ""));
	options->layer = root.getBoolOr("layer", false);
	options->offscreen = root.getBoolOr("offscreen", false);
#if !POTOO_METAL
	options->layer = options->offscreen = false;
#endif
	options->jit = root.getBoolOr("jit", false);
	options->settings = root.getStringOr("settings", "");
	return options->patch.empty() == options->patched.empty() && !options->game.empty() && !options->assets.empty() && !options->memory.empty() && !options->data.empty();
}

void Configure() {
	g_Config.RestoreDefaults(RestoreSettingsBits::SETTINGS | RestoreSettingsBits::CONTROLS | RestoreSettingsBits::RECENT, false);
	g_Config.memStickDirectory = Path(g_options.memory);
	g_Config.internalDataDirectory = Path(g_options.data);
	g_Config.nandRootDirectory = Path(g_options.data) / "nand";
	g_Config.bFirstRun = false;
	g_Config.bSoftwareRendering = !(g_options.layer || g_options.offscreen);
	g_Config.bEnableSound = true;
	g_Config.iInternalResolution = 0;  // What the layer needs. The settings file may say otherwise.
	g_Config.iLanguage = -1;  // By sLanguageIni.
	g_Config.sLanguageIni = g_options.language;
	g_Config.iCpuCore = (int)(g_options.jit ? CPUCore::JIT : CPUCore::IR_INTERPRETER);
	if (!g_options.mac.empty()) {
		g_Config.sMACAddress = g_options.mac;
	}
	if (!g_options.name.empty()) {
		g_Config.sNickName = g_options.name;
	}
	g_Config.bEnableWlan = g_hasNetwork && !g_options.groupServer.empty();
	g_Config.sProAdhocServer = g_options.groupServer;
	g_Config.iAdhocServerRelayMode = (int)AdhocServerRelayMode::AlwaysOn;  // the transport lan.cpp carries
	g_Config.bAdhocUseUdp = false;
	g_Config.bEnableAdhocServer = false;
	g_Config.iPortOffset = 0;
	// Otherwise each frame runs in a burst and what arrives in between waits for the next one.
	g_Config.bForceLagSync = g_Config.bEnableWlan;
	g_Config.sReportHost.clear();
	g_Config.bCheckForNewVersion = false;
	g_Config.bDiscordRichPresence = false;
	g_Config.bAchievementsEnable = false;
	g_Config.bRemoteDebuggerOnStartup = false;
	g_Config.bEnableUPnP = false;
	g_Config.bInfrastructureAutoDNS = false;
}

// Not GraphicsContext::Resize, which reads the layer's bounds while the app may be changing them.
void SetBackbuffer(Draw::DrawContext *draw, int width, int height) {
	int oldWidth, oldHeight;
	draw->GetFramebufferDimensions(nullptr, &oldWidth, &oldHeight);
	draw->HandleEvent(Draw::Event::LOST_BACKBUFFER, oldWidth, oldHeight);
	draw->HandleEvent(Draw::Event::GOT_BACKBUFFER, width, height);
}

GraphicsContext *MakeGraphics(std::string *error) {
#if POTOO_METAL
	if (g_options.layer || g_options.offscreen) {
		auto *metal = new MetalGraphicsContext();
		if (g_options.offscreen) {
			metal->SetOffscreen(480, 272);
		}
		std::string device;
		if (!metal->InitAPI(nullptr, &device, error)) {
			delete metal;
			return nullptr;
		}
		if (!metal->InitSurface(WINDOWSYSTEM_METAL_EXT, g_layer, nullptr, error)) {
			metal->ShutdownAPI();
			delete metal;
			return nullptr;
		}
		if (const uint64_t size = g_options.layer ? g_size.load() : 0) {
			SetBackbuffer(metal->GetDrawContext(), (int)(size >> 32), (int)(uint32_t)size);
		}
		return metal;
	}
#endif
	return new NullGraphicsContext();
}

// Takes the layer's size when it has changed. Between frames only.
void TakeSize(GraphicsContext *graphics) {
	const uint64_t size = g_size;
	CoreParameter &parameter = PSP_CoreParameter();
	const int width = (int)(size >> 32), height = (int)(uint32_t)size;
	if (width <= 0 || height <= 0 || (width == parameter.pixelWidth && height == parameter.pixelHeight)) {
		return;
	}
	parameter.pixelWidth = width;
	parameter.pixelHeight = height;
	g_display.Recalculate(width, height, 1.0f, 1.0f, 1.0f);
	SetBackbuffer(graphics->GetDrawContext(), width, height);
	if (gpu) {
		gpu->NotifyDisplayResized();
		gpu->NotifyRenderResized(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
	}
}

void BeginFrame(Draw::DrawContext *draw) {
	if (draw) {
		draw->BeginFrame(Draw::DebugFlags::NONE);
	}
	if (gpu) {
		gpu->BeginHostFrame(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
	}
}

void EndFrame(Draw::DrawContext *draw) {
	const auto &layout = g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape);
	if (gpu) {
		gpu->EndHostFrame();
	}
	if (draw) {
		if (gpu) {
			gpu->PrepareCopyDisplayToOutput(layout);
			draw->BindFramebufferAsRenderTarget(draw->GetPrimarySwapchain(), {Draw::RPAction::CLEAR, Draw::RPAction::DONT_CARE, Draw::RPAction::DONT_CARE}, "BackBuffer");
			gpu->CopyDisplayToOutput(layout);
#if POTOO_METAL
			PotooShareFrame((void *)(uintptr_t)draw->GetNativeObject(Draw::NativeObject::RENDER_MANAGER));
#endif
		}
		draw->EndFrame();
		draw->Present(Draw::PresentMode::FIFO);
	}
}

// Waits while paused. False once the game is ending.
bool WaitIfPaused() {
	std::unique_lock<std::mutex> guard(g_pauseLock);
	g_pauseChanged.wait(guard, [] { return !g_paused || g_ending; });
	return !g_ending;
}

void SavePicture() {
	GPUDebugBuffer buffer;
	u8 *converted = nullptr;
	if (gpu && gpu->GetCurrentFramebuffer(buffer, GPU_DBG_FRAMEBUF_DISPLAY)) {
		const u32 scale = std::max<u32>(buffer.GetScaleFactor(), 1);
		u32 width = 480 * scale, height = 272 * scale;
		if (const u8 *pixels = ConvertBufferToScreenshot(buffer, false, converted, width, height)) {
			Save888RGBScreenshot(Path(g_options.picture), ScreenshotFormat::PNG, pixels, width, height);
		}
	}
	delete[] converted;
}

const char *WhyNotPatched(PotooPatchResult result) {
	switch (result) {
	case PotooPatchResult::WRONG_DISC: return "The patch is for another disc.";
	case PotooPatchResult::DISC_UNREADABLE: return "The game could not be read.";
	case PotooPatchResult::NOT_WRITTEN: return "The patched game could not be written.";
	default: return "The patch could not be read.";
	}
}

void Play(GraphicsContext *graphics) {
	Path game(g_options.game);
	if (!g_options.patch.empty()) {
		const PotooPatchResult result = PotooPatchedDisc(game, Path(g_options.patch), Path(g_options.patched), [] { return !g_ending; });
		if (result == PotooPatchResult::STOPPED) {
			return;
		}
		if (result != PotooPatchResult::DONE) {
			Send(POTOO_EVENT_FAILED, 0, WhyNotPatched(result));
			return;
		}
		game = Path(g_options.patched);
	}
	CoreParameter parameter;
	parameter.cpuCore = (CPUCore)g_Config.iCpuCore;
	parameter.bUseVertexDecoderJit = g_options.jit;
	parameter.gpuCore = g_Config.bSoftwareRendering ? GPUCORE_SOFTWARE : GPUCORE_METAL;
	parameter.graphicsContext = graphics;
	parameter.enableSound = true;
	parameter.fileToStart = game;
	parameter.nandRoot = g_Config.nandRootDirectory;
	parameter.loadGameConfigs = false;  // The settings file is the only one.
	parameter.headLess = graphics->GetDrawContext() == nullptr;
	parameter.renderScaleFactor = 1;
	parameter.renderWidth = 480;
	parameter.renderHeight = 272;
	const uint64_t size = g_options.layer ? g_size.load() : 0;
	parameter.pixelWidth = size >> 32 ? (int)(size >> 32) : 480;
	parameter.pixelHeight = (uint32_t)size ? (int)(uint32_t)size : 272;
	g_display.Recalculate(parameter.pixelWidth, parameter.pixelHeight, 1.0f, 1.0f, 1.0f);

	PotooFollower follower(g_options.settings);
	std::string error;
	if (!PSP_InitStart(parameter)) {
		Send(POTOO_EVENT_FAILED, 0, "The game could not be opened.");
		return;
	}
	while (PSP_InitUpdate(&error) == BootState::Booting) {
		sleep_ms(1, "potoo-boot");
	}
	if (!PSP_IsInited()) {
		Send(POTOO_EVENT_FAILED, 0, error.c_str());
		return;
	}
	if (!g_options.others.empty()) {
		PotooOthersStick::Mount(g_Config.memStickDirectory, Path(g_options.others));
	}
	Send(POTOO_EVENT_STARTED, 0, g_paramSFO.GetDiscID().c_str());
	follower.Look();

	Draw::DrawContext *draw = graphics->GetDrawContext();
	int64_t frames = 0;
	coreState = CORE_RUNNING_CPU;
	BeginFrame(draw);
	while (WaitIfPaused() && (coreState == CORE_RUNNING_CPU || coreState == CORE_NEXTFRAME)) {
		SaveState::Process();
		const u32 held = g_buttons;
		__CtrlUpdateButtons(held, ~held);
		__CtrlSetAnalogXY(0, g_stickX, g_stickY);
		PSP_RunLoopWhileState();
		if (coreState == CORE_NEXTFRAME) {
			coreState = CORE_RUNNING_CPU;
			EndFrame(draw);
			g_frameTiming.PostSubmit();
			Send(POTOO_EVENT_FRAME, ++frames, nullptr);
			if (g_options.layer) {
				TakeSize(graphics);
			}
			if (frames % FRAMES_PER_LOOK == 0) {
				follower.Look();
			}
			BeginFrame(draw);
		}
	}
	// Anything but a powerdown is a crash: a bad memory access, or a program that could not be loaded.
	const bool stopped = !g_ending, crashed = stopped && coreState != CORE_POWERDOWN;
	EndFrame(draw);
	if (!g_options.picture.empty()) {
		SavePicture();
	}
	PSP_Shutdown(true);
	if (crashed) {
		Send(POTOO_EVENT_FAILED, 0, "The game crashed.");
	} else if (stopped) {
		Send(POTOO_EVENT_QUIT, 0, nullptr);
	}
}

void Run() {
	SetCurrentThreadName("PotooEngine");
	TimeInit();
	g_Config.Init();
	static bool logging = false;
	g_logManager.Init(&logging, true);
	Configure();
	g_threadManager.Init(cpu_info.num_cores, cpu_info.logical_cpu_count);
	g_VFS.Register("", new DirectoryReader(Path(g_options.assets)));
	g_i18nrepo.LoadIni(g_options.language);  // For the dialogs the console itself shows.
	Core_RegisterDebugOutputListeners([](DebugOutputChannel, std::string_view text) {
		Send(POTOO_EVENT_OUTPUT, 0, std::string(text).c_str());
	}, [](const DebugScreenshotDesc &) {});
	{
		std::lock_guard<std::mutex> guard(g_audioLock);
		g_resampler = new StereoResampler();
	}
	UpdateUIState(UISTATE_INGAME);

	std::string error;
	if (GraphicsContext *graphics = MakeGraphics(&error)) {
		Core_SetGraphicsContext(graphics);
		Play(graphics);
		graphics->NotifyEmuThreadExit();
		Core_SetGraphicsContext(nullptr);
		graphics->ShutdownSurface();
#if POTOO_METAL
		PotooShareEnd();
#endif
		graphics->ShutdownAPI();
		delete graphics;
	} else {
		Send(POTOO_EVENT_FAILED, 0, error.c_str());
	}

	{
		std::lock_guard<std::mutex> guard(g_audioLock);
		delete g_resampler;
		g_resampler = nullptr;
	}
	g_DownloadManager.CancelAll();
	Core_RegisterDebugOutputListeners(nullptr, nullptr);
	g_VFS.Clear();
	g_logManager.Shutdown();
	TimeShutdown();
	g_threadManager.Teardown();
}

}  // namespace

int32_t potoo_engine_api(void) {
	return POTOO_ENGINE_API;
}

bool potoo_engine_start(const char *config, PotooEventCallback callback, void *context) {
	Options options;
	if (!config || !ReadOptions(config, &options) || g_started.exchange(true)) {
		return false;
	}
	g_options = options;
	g_callback = callback;
	g_callbackContext = context;
	g_ending = false;
	g_paused = false;
	potoo_engine_input(0, 0.0f, 0.0f);
	PotooLanStart(g_hasNetwork ? &g_network : nullptr);
	g_thread = std::thread(Run);
	return true;
}

void potoo_engine_set_layer(void *layer) {
	g_layer = layer;
}

void potoo_engine_resize(int32_t width, int32_t height) {
	g_size = width > 0 && height > 0 ? (uint64_t)width << 32 | (uint32_t)height : 0;
}

void potoo_engine_input(uint32_t buttons, float x, float y) {
	g_buttons = buttons;
	g_stickX = std::clamp(x, -1.0f, 1.0f);
	g_stickY = std::clamp(y, -1.0f, 1.0f);
}

int32_t potoo_engine_audio(int16_t *out, int32_t frames, int32_t rate) {
	if (!out || frames <= 0) {
		return 0;
	}
	std::lock_guard<std::mutex> guard(g_audioLock);
	if (!g_resampler || rate <= 0) {
		std::fill(out, out + frames * 2, (int16_t)0);
		return 0;
	}
	return g_resampler->Mix(out, frames, false, rate);
}

void potoo_engine_pause(bool paused) {
	{
		std::lock_guard<std::mutex> guard(g_pauseLock);
		g_paused = paused;
	}
	g_pauseChanged.notify_all();
}

void potoo_engine_end(void) {
	if (!g_thread.joinable()) {
		return;
	}
	{
		std::lock_guard<std::mutex> guard(g_pauseLock);
		g_ending = true;
	}
	g_pauseChanged.notify_all();
	PotooLanStop();
	g_thread.join();
	g_layer = nullptr;
	g_size = 0;
	g_hasNetwork = false;
	g_started = false;
	Send(POTOO_EVENT_ENDED, 0, nullptr);
}

void potoo_engine_lan(const PotooLan *lan) {
	if (g_started) {
		return;
	}
	g_hasNetwork = lan && lan->datagram && lan->open && lan->send && lan->close;
	if (g_hasNetwork) {
		g_network = *lan;
	}
}

void potoo_engine_lan_datagram(uint32_t from, uint16_t from_port, uint16_t to_port, const void *data, int32_t length) {
	PotooLanDatagram(from, from_port, to_port, data, length);
}

uint32_t potoo_engine_lan_accept(uint32_t from, uint16_t from_port, uint16_t to_port) {
	return PotooLanAccept(from, from_port, to_port);
}

bool potoo_engine_lan_receive(uint32_t stream, const void *data, int32_t length) {
	return PotooLanReceive(stream, data, length);
}

void potoo_engine_lan_closed(uint32_t stream) {
	PotooLanClosed(stream);
}

void potoo_engine_lan_stop(void) {
	PotooLanStop();
}

// What PPSSPP asks of the program around it.
void NativeFrame(GraphicsContext *) {}
void NativeResized() {}
bool NativeSaveSecret(std::string_view, std::string_view) { return false; }
std::string NativeLoadSecret(std::string_view) { return ""; }
void System_LaunchUrl(LaunchUrlType, std::string_view) {}
std::string System_GetProperty(SystemProperty) { return ""; }
std::vector<std::string> System_GetPropertyStringVec(SystemProperty) { return {}; }
float System_GetPropertyFloat(SystemProperty prop) {
	switch (prop) {
	case SYSPROP_DISPLAY_SAFE_INSET_LEFT:
	case SYSPROP_DISPLAY_SAFE_INSET_RIGHT:
	case SYSPROP_DISPLAY_SAFE_INSET_TOP:
	case SYSPROP_DISPLAY_SAFE_INSET_BOTTOM:
		return 0.0f;  // The layer is already where it may be.
	default:
		return -1.0f;
	}
}
int64_t System_GetPropertyInt(SystemProperty prop) {
	return prop == SYSPROP_AUDIO_SAMPLE_RATE ? 48000 : -1;
}
bool System_GetPropertyBool(SystemProperty prop) {
	return prop == SYSPROP_CAN_JIT && g_options.jit;
}
void System_Notify(SystemNotification) {}
void System_PostUIMessage(UIMessage, std::string_view) {}
void System_RunOnMainThread(std::function<void()>) {}
std::vector<std::string> System_GetCameraDeviceList() { return {}; }
void System_AskForPermission(SystemPermission) {}
PermissionStatus System_GetPermissionStatus(SystemPermission) { return PERMISSION_STATUS_DENIED; }
void System_AudioGetDebugStats(char *buf, size_t size) {
	if (buf && size) {
		buf[0] = '\0';
	}
}
void System_AudioClear() {
	std::lock_guard<std::mutex> guard(g_audioLock);
	if (g_resampler) {
		g_resampler->Clear();
	}
}
void System_AudioPushSamples(const s32 *audio, int numSamples, float volume) {
	std::lock_guard<std::mutex> guard(g_audioLock);
	if (g_resampler) {
		g_resampler->PushSamples(audio, numSamples, volume);
	}
}
bool System_MakeRequest(SystemRequestType, int, const std::string &, const std::string &, int64_t, int64_t) { return false; }
#if !POTOO_METAL
bool potoo_engine_share(int32_t, int32_t, PotooPictureCallback, void *) { return false; }
#endif
#if PPSSPP_PLATFORM(IOS)
bool System_AudioRecordingIsAvailable() { return false; }
#endif
