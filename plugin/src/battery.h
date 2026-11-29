#pragma once

#include <filesystem>

// Phone battery of one character: drains while the screen is on (more for the camera, scanner and SolNet) and
// with the music app playing, plus a little standby drain per game hour. It only charges through the Charge app
// (Fill), at an outpost, aboard the home ship or in a player house.
//
// Saved as <character folder>\battery.txt ("level=<0..100>", "use=<percent per Use, comma separated>",
// "screen_seconds=<n>"). Loading an older save keeps the current level.
// Game thread only. This file does not use CommonLibSF.
namespace Battery
{
	enum Mode
	{
		kOff = 0,    // always full
		kLight = 1,  // half the drain (default)
		kReal = 2,
	};

	struct Load
	{
		bool screenOn = false;  // phone out
		bool camera = false;    // Camera page (viewfinder)
		bool radar = false;     // Scanner page
		bool online = false;    // SolNet signal while the screen is on
		bool music = false;     // Music app playing (also with the phone put away)
		int  brightness = 100;  // percent
	};

	// percent per real second with the screen on at full brightness, real mode (100 % in 2.5 hours)
	constexpr double kScreenPerSecond = 100.0 / (2.5 * 3600.0);
	// percent per game hour, real mode (6 % a game day)
	constexpr double kStandbyPerHour = 0.25;

	// open the battery of a character folder (saves the open one first); a missing file means full
	void                         Open(const std::filesystem::path& a_dir);
	const std::filesystem::path& Dir();

	// what used the battery since the last full charge (percent points), for the Charge app
	enum Use
	{
		kUseScreen,
		kUseCamera,
		kUseScanner,
		kUseWeb,
		kUseMusic,
		kUseStandby,
		kUseCount
	};
	struct Usage
	{
		double used[kUseCount] = {};
		double screenSeconds = 0;  // real seconds with the screen on
	};
	const Usage& UsageSinceFull();

	void Drain(double a_seconds, const Load& a_load, int a_mode);  // real seconds since the last call
	void Standby(double a_gameHours, int a_mode);                  // game hours passed in play (not sleep or travel)
	void Fill();

	double Level();    // 0..100
	int    Percent();  // rounded up: 0 only when empty
	bool   Empty();
	void   Save();     // writes the file if the level changed since the last save
}
