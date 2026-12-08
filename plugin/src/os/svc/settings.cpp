#include "os/svc/settings.h"
#include "os/gfx.h"
#include "os/os.h"

#include "gamepad.h"
#include "lang.h"
#include "music.h"

#include <algorithm>
#include <atomic>
#include <iterator>

namespace
{
	Svc::Settings::Values g_values;
	std::atomic_bool      g_dirty{ false };
	void (*g_save)(const Svc::Settings::Values&) = nullptr;

	constexpr Svc::Settings::OpenKey kOpenKeys[] = {
		{ 0x76, "F7" }, { 0x75, "F6" }, { 0x79, "F10" }, { 0x2D, "Insert" }, { 0x24, "Home" }, { 0x23, "End" },
	};
}

namespace Svc::Settings
{
	const Values& Get() { return g_values; }

	void Set(const Values& a_values)
	{
		Values v = a_values;
		v.brightness = std::clamp(v.brightness, 10, 100);
		v.theme = std::clamp(v.theme, 0, int(Gfx::Theme::kCount) - 1);
		v.openKey = std::clamp(v.openKey, 0, int(std::size(kOpenKeys)) - 1);
		v.musicVolume = std::clamp(v.musicVolume, 0, 100);
		v.musicSource = std::clamp(v.musicSource, 0, 1);
		v.language = std::clamp(v.language, 0, Lang::ModeCount() - 1);
		v.padOpen = std::clamp(v.padOpen, 0, int(Gamepad::Open::kCount) - 1);
		v.battery = std::clamp(v.battery, 0, 2);
		v.mouse = std::clamp(v.mouse, 0, int(std::size(kMouseModes)) - 1);
		v.mouseSpeed = std::clamp(v.mouseSpeed, 0, int(std::size(kMouseSpeeds)) - 1);
		v.shopBanner = std::clamp(v.shopBanner, 0, 3);
		v.shopRepeat = std::clamp(v.shopRepeat, 0, int(std::size(kShopRepeatMinutes)) - 1);
		v.shopLang = std::clamp(v.shopLang, 0, 2);
		v.shopSort = std::clamp(v.shopSort, 0, 2);
		v.msgKeep = std::clamp(v.msgKeep, 0, int(std::size(kMsgKeep)) - 1);
		v.scanRange = std::clamp(v.scanRange, 0, int(std::size(kScanRanges)) - 1);
		Lang::SetMode(v.language);
		Gfx::SetTheme(Gfx::Theme(v.theme));
		Music::SetVolume(v.musicVolume);
		Music::SetShuffle(v.musicShuffle);
		g_values = v;
	}

	void Changed() { g_dirty = true; }

	void SetSaver(void (*a_save)(const Values&)) { g_save = a_save; }

	void SaveIfChanged()
	{
		if (!g_dirty.exchange(false) || !g_save) return;
		Values v;
		{
			std::lock_guard lk(OS::Lock());
			v = g_values;
		}
		g_save(v);
	}

	std::span<const OpenKey> OpenKeys() { return kOpenKeys; }
}
