#pragma once

#include <span>

// Settings service: the phone's settings (Settings app, Music volume), saved in PhoneTest.ini by the game side.
// Get / Set with the OS lock held. A change made on the phone calls Changed(): the saver set with SetSaver then runs
// on the game thread without the OS lock (OS::Pump), once per batch of changes.
// This file does not use CommonLibSF.
namespace Svc::Settings
{
	struct Values
	{
		int  brightness = 100;   // percent, 10..100
		int  openKey = 0;        // index into OpenKeys()
		bool sound = true;       // button sounds
		bool vibration = true;   // controller rumble
		int  musicVolume = 60;   // Music app, percent
		bool musicShuffle = false;  // Music app: random order (own files)
		int  musicSource = 0;       // Music app: 0 own files (PhoneMusic), 1 the system's media sessions (SMTC)
		int  language = 2;       // Lang mode: 0 auto (game text language), 1 中文, 2 English (default), 3+ files
		int  padOpen = 1;        // Gamepad::Open: how the controller takes the phone out (0 off)
		int  battery = 1;        // Battery::Mode: 0 off, 1 light, 2 real
		bool casino = false;     // the hidden dice app is installed (from its SolNet forum link)
		bool shopBanner = true;  // StarSpot: a banner (phone out) or HUD note (phone away) when the player enters a shop
	};

	const Values& Get();
	void          Set(const Values& a_values);  // clamps each value, applies the language and the music volume

	void Changed();                                  // a change made on the phone: save it
	void SetSaver(void (*a_save)(const Values&));    // game side: writes the ini
	void SaveIfChanged();                            // OS::Pump, without the OS lock

	// keys that can open the phone (numpad keys are the placement tuner's; F5 / F9 are quicksave / quickload)
	struct OpenKey
	{
		int         vk;    // Windows virtual-key code
		const char* name;
	};
	std::span<const OpenKey> OpenKeys();

	inline constexpr const char* kBatteryModes[] = { "关闭", "轻度", "真实" };  // Chinese source text
}
