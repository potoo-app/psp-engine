#include "potoo/follow.h"

#include <algorithm>
#include <sys/stat.h>

#include "Common/Data/Format/JSONReader.h"
#include "Common/File/FileUtil.h"
#include "Common/File/Path.h"
#include "Core/Config.h"
#include "Core/ConfigValues.h"
#include "Core/CoreParameter.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/HLE/sceUtility.h"
#include "Core/System.h"
#include "GPU/GPUCommon.h"

static std::string StampOf(const Path &file) {
	struct stat info;
	if (stat(file.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
		return "";
	}
#ifdef __APPLE__
	const struct timespec &written = info.st_mtimespec;
#else
	const struct timespec &written = info.st_mtim;
#endif
	return std::to_string(written.tv_sec) + "." + std::to_string(written.tv_nsec) + " " + std::to_string(info.st_size) + " " + std::to_string(info.st_ino);
}

static bool TakeSettings(const std::string &text) {
	json::JsonReader reader(text.c_str(), text.size());
	if (!reader.ok()) {
		return false;
	}
	const json::JsonGet root = reader.root();

	const std::string filtering = root.getStringOr("filtering", "auto");
	g_Config.iTexFiltering = filtering == "nearest" ? TEX_FILTER_FORCE_NEAREST
		: filtering == "linear" ? TEX_FILTER_FORCE_LINEAR
		: filtering == "best" ? TEX_FILTER_AUTO_MAX_QUALITY : TEX_FILTER_AUTO;
	g_Config.iInternalResolution = std::clamp(root.getInt("scale", 0), 0, 10);
	const int skip = root.getInt("frameSkip", 0);
	g_Config.bAutoFrameSkip = skip < 0;
	g_Config.iFrameSkip = std::clamp(skip < 0 ? 1 : skip, 0, 8);
	g_Config.iButtonPreference = root.getStringOr("confirm", "cross") == std::string("circle") ? PSP_SYSTEMPARAM_BUTTON_CIRCLE : PSP_SYSTEMPARAM_BUTTON_CROSS;
	g_Config.iAltSpeedPercent1 = g_Config.bEnableWlan ? 100 : std::clamp(root.getInt("speed", 100), 25, 1000);
	PSP_CoreParameter().fpsLimit = g_Config.iAltSpeedPercent1 == 100 ? FPSLimit::NORMAL : FPSLimit::CUSTOM1;

	if (gpu) {
		gpu->NotifyConfigChanged();
		gpu->NotifyRenderResized(g_Config.GetDisplayLayoutConfig(DeviceOrientation::Landscape));
	}
	return true;
}

void PotooFollower::Look() {
	if (!settings_.empty()) {
		const Path file(settings_);
		const Stamp stamp = StampOf(file);
		std::string text = "{}";  // Without the file everything is as usual.
		// One that is only half there is read again next time.
		if (stamp != settingsStamp_ && (stamp.empty() || File::ReadTextFileToString(file, &text)) && TakeSettings(text)) {
			settingsStamp_ = stamp;
		}
	}

	const std::string game = g_paramSFO.GetDiscID();
	if (!PSP_IsInited() || game.empty()) {
		return;
	}
	const Stamp stamp = StampOf(GetSysDirectory(DIRECTORY_CHEATS) / (game + ".ini"));
	if (stamp != cheatsStamp_) {
		cheatsStamp_ = stamp;
		g_Config.bEnableCheats = !stamp.empty() && !g_Config.bEnableWlan;
		g_Config.bReloadCheats = true;
	}
}
