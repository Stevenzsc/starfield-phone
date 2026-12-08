#pragma once

#include <filesystem>
#include <map>
#include <string>

// Phone battery of one character: drains while the screen is on (the screen, plus the shown app's own drain) and
// with music playing, plus a little standby drain per game hour. It only charges through the Charge app (Fill), at
// an outpost, aboard the home ship or in a player house.
//
// Saved as <character folder>\battery.txt: "level=<0..100>", "screen_seconds=<n>" and one
// "use\t<name>\t<percent>" line per user since the last full charge. Loading an older save keeps the current level.
// Game thread only. This file does not use CommonLibSF.
namespace Battery
{
	enum Mode
	{
		kOff = 0,    // always full
		kLight = 1,  // half the drain (default)
		kReal = 2,
	};

	// what uses the battery now
	struct Load
	{
		bool        screenOn = false;   // phone out
		std::string app = "主屏幕";      // shown app (the screen's drain is counted for it)
		double      appDrain = 0;       // the app's own drain on top of the screen (screen at full brightness = 1)
		bool        music = false;      // music playing (also with the phone put away)
		int         brightness = 100;   // percent
	};

	// usage names besides the apps
	constexpr const char* kMusicUse = "后台音乐";  // music playback
	constexpr const char* kStandbyUse = "待机";

	// percent per real second with the screen on at full brightness, real mode (100 % in 2.5 hours)
	constexpr double kScreenPerSecond = 100.0 / (2.5 * 3600.0);
	// music playback, relative to the screen at full brightness
	constexpr double kMusicDrain = 0.3;
	// percent per game hour, real mode (6 % a game day)
	constexpr double kStandbyPerHour = 0.25;

	// open the battery of a character folder (saves the open one first); a missing file means full
	void                         Open(const std::filesystem::path& a_dir);
	const std::filesystem::path& Dir();

	// what used the battery since the last full charge (percent points by app / use name), for the Charge app
	struct Usage
	{
		std::map<std::string, double> used;
		double                        screenSeconds = 0;  // real seconds with the screen on
	};
	const Usage& UsageSinceFull();

	void Drain(double a_seconds, const Load& a_load, int a_mode);  // real seconds since the last call
	void Standby(double a_gameHours, int a_mode);                  // game hours passed in play (not sleep or travel)
	void Fill();

	double Level();    // 0..100
	int    Percent();  // rounded up: 0 only when empty
	bool   Empty();
	void   Save();     // writes the file if the level changed since the last save
	void   Forget();   // drop the open character without saving (its folder is about to be replaced: per-save state)
}
