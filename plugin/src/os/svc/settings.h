#pragma once

#include <span>
#include <string>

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
		int  mouse = 0;          // the mouse on the phone (mousein.h): 0 off, 1 the cursor (old ini value 2 = 1)
		int  mouseSpeed = 2;     // cursor speed: index into kMouseSpeeds
		int  callVolume = 100;   // voices on the phone (Contacts), percent
		bool callIn = true;      // companions who wait to talk call the player
		bool casino = false;     // the hidden dice app is installed (from its SolNet forum link)
		// StarSpot (its page in App settings)
		int  shopBanner = 1;          // arrival note: 0 off, 1 always, 2 phone out only (banner), 3 phone away only (HUD)
		int  shopRepeat = 1;          // the same shop again after: index into kShopRepeatMinutes
		bool shopQuestReviews = true;  // reviews that change with quest progress
		int  shopLang = 0;            // review text: 0 the phone's language, 1 Chinese, 2 English
		int  shopSort = 0;            // a shop's reviews: 0 newest, 1 best first, 2 worst first
		// Messages: what becomes a message, the banner, how many are kept
		bool msgObjective = true;  // new objectives
		bool msgQuestDone = true;  // objectives completed or failed
		bool msgLevel = true;
		bool msgBattery = true;
		bool msgApps = true;    // external apps (StarPhoneAPI)
		bool msgBanner = true;  // the banner that drops in with a new message
		int  msgKeep = 1;       // index into kMsgKeep
		// Scanner
		int  scanRange = 1;  // index into kScanRanges
		bool scanDead = true;
		bool scanOthers = true;  // neither hostile nor crew
		// home-screen widgets (Settings > Home widgets): app ids in the order shown, comma separated, kMaxWidgets at most
		std::string widgets = "music,quests,messages,profile";
	};

	inline constexpr int kMaxWidgets = 4;

	inline constexpr int   kShopRepeatMinutes[] = { 5, 15, 30, 60 };
	inline constexpr int   kMsgKeep[] = { 50, 100, 200 };
	inline constexpr float kScanRanges[] = { 25.0f, 50.0f, 100.0f, 200.0f };  // metres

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
	inline constexpr const char* kMouseModes[] = { "关", "光标" };               // Chinese source text
	inline constexpr float       kMouseSpeeds[] = { 0.2f, 0.3f, 0.45f, 0.7f, 1.0f };  // screen pixels per mouse count
}
