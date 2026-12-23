// PhoneTest - P0 spike for the hand-held phone mod.
//
// Question this answers: can an SFSE plugin make the player hold an AnimObject in FIRST person, the way the
// game shows the digipick while lock picking?
//
// How the game does it (Starfield.exe 1.16.244, see docs/p0-findings.md):
//   SecurityMenu (Address Library ID 92372) reads the default object SecurityMenuInitiateAction_DO
//   (= AACT ActionDigipickRaise 003A15E3), builds a BGSActionData on the stack {source = player, action = AACT}
//   and calls the global PerformAction function pointer (ID 936442). The idle under that action
//   (DigipickRaise 003A1975, graph Human_1stPersonRoot.agx) sends IdleDigiPicEquip to the 1st-person graph,
//   and the animation's AnimObjLoad annotation puts AnimObjectDigiPic in the hands.
//
// This plugin does the same from hotkeys:
//   F7  ActionDataSlateOpen  (0001901F)    F8  ActionDataSlateClose (000222CD)
//   F11 cycle the model of AnimObjectDataSlate (ANIO 0005AFB8) through the model= lines of PhoneTest.ini and re-open
//       twice so the new model is loaded (preload); the next F7
//       shows a different object. The .afx annotation picks the ANIO by editor ID, so a truly separate ANIO needs
//       a new 1st-person graph branch; swapping the model path is the P0 shortcut.
//   The screen shows N white squares at the top for model N of PhoneTest.ini (1 = first line).
//   Numpad: live placement tuner while open (tuner.cpp; it captures the object in the engine's attach call).
// (F9 is the game's quickload key; F5 quicksave. Don't bind those.)
// Results go to Documents\My Games\Starfield\SFSE\Logs\PhoneTest.log.

#include "pch.h"
#include "lang.h"
#include "call.h"
#include "dial.h"
#include "camera.h"
#include "hudcard.h"
#include "gamepad.h"
#include "padhook.h"
#include "scriptapps.h"
#include "gallery.h"
#include "media.h"
#include "music.h"
#include "reviews.h"
#include "screen.h"
#include "shops.h"
#include "textin.h"
#include "mousein.h"
#include "tuner.h"
#include "ui.h"
#include "apps/apps.h"
#include "apps/dice_rules.h"
#include "os/events.h"
#include "os/images.h"
#include "os/os.h"
#include "os/svc/time.h"
#include "quests.h"
#include "stats.h"
#include "extdata.h"
#include "wav.h"
#include "ledger.h"
#include "feed.h"
#include "net.h"
#include "ssnn.h"
#include "viewprobe.h"
#include "battery.h"
#include "saveprobe.h"
#include "savestate.h"

#include <cmath>
#include <mutex>
#include <set>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

extern "C" __declspec(dllimport) short __stdcall GetAsyncKeyState(int a_vkey);

namespace
{
	// Address Library IDs, game 1.16.244
	constexpr REL::ID kPerformActionPtr{ 936442 };    // Starfield.exe+0x5FAFE70, holds fn 0x19AA9A0 (ID 101974)
	constexpr REL::ID kActionDataVtblInput{ 393262 };  // BGSActionData::vftable (ActionInput part)  +0x4AFAE18
	constexpr REL::ID kActionDataVtblOutput{ 393260 }; // BGSActionData::vftable (ActionOutput part) +0x4AFAE08

	constexpr std::uint8_t kFormTypeAACT = 7;  // TESForm+0x2E, the game checks this before performing

	// Layout copied from the stack object in SecurityMenu (ID 92372), offsets verified in the disassembly.
	struct ActionData
	{
		void*         vtblInput;   // 00
		void*         source;      // 08 actor
		void*         target;      // 10
		RE::TESForm*  action;      // 18 AACT
		std::uint32_t unk20;       // 20
		std::uint32_t pad24;
		void*         vtblOutput;  // 28
		void*         str30;       // 30 BSFixedString (empty)
		void*         str38;       // 38 BSFixedString (empty)
		std::uint32_t unk40;       // 40
		std::uint32_t pad44;
		std::uint64_t unk48;       // 48
		std::uint64_t unk50;       // 50
		std::uint32_t unk58;       // 58
		std::uint32_t unk5C;       // 5C
		std::uint32_t unk60;       // 60
		std::uint8_t  spare[0x1C]; // extra zeroed room in case the real object is larger
	};
	static_assert(offsetof(ActionData, vtblOutput) == 0x28);
	static_assert(offsetof(ActionData, unk60) == 0x60);

	using PerformAction_t = bool (*)(ActionData*);

	struct Binding
	{
		int           vkey;
		std::uint32_t formID;
		const char*   name;
	};
	constexpr std::array<Binding, 2> kBindings{ {
		{ 0x76, 0x0001901F, "ActionDataSlateOpen" },   // F7
		{ 0x77, 0x000222CD, "ActionDataSlateClose" },  // F8
	} };

	constexpr int           kCycleKey = 0x7A;  // F11
	// The phone's own AnimObject: StarPhoneProMax.esm (light plugin) holds AnimObjectStarPhone, a copy of
	// AnimObjectDataSlate (ANIO 0005AFB8) with the phone model. The mod's 1st-person Equip_DataSlate.afx (player only)
	// loads it instead of the data slate, so NPCs reading a datapad never get the phone.
	constexpr const char* kPhoneANIO = "AnimObjectStarPhone";
	// Screen test texture (tools/make_test_assets.py): Textures\PhoneTest\PhoneScreenTest.dds
	constexpr std::uint32_t kScreenWidth = 756;
	constexpr std::uint32_t kScreenHeight = 1332;

	// Model list for F11: Data\SFSE\Plugins\PhoneTest.ini, "model=<path under Meshes>" lines, re-read on every press
	// (tools/make_test_assets.py writes it). Falls back to the vanilla slate.
	constexpr const char* kIniPath = "Data\\SFSE\\Plugins\\PhoneTest.ini";

	bool g_devKeys = false;    // dev_keys=1 in the ini: F11 model cycle + numpad tuner
	bool g_cameraAnim = true;  // camera_anim=0 in the ini: Camera page arm pose from runtime bone offsets, not the graph

	// screen_rotate=0|90|180|270, screen_mirror=0|1 and screen_aspect=<visible height / width> in PhoneTest.ini:
	// how the upright UI maps onto the texture.
	// Re-read on every open, so they can be changed while the game runs.
	void LoadScreenOptions()
	{
		std::ifstream in(kIniPath);
		std::string   line;
		int           rotate = 0;
		bool          mirror = false;
		float         aspect = 1.0f;
		float         inset[4] = { 0, 0, 0, 0 };  // left, top, right, bottom
		constexpr const char* insetKeys[4] = { "screen_inset_left=", "screen_inset_top=", "screen_inset_right=", "screen_inset_bottom=" };
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			if (line.rfind("screen_rotate=", 0) == 0) {
				rotate = std::atoi(line.c_str() + 14);
			} else if (line.rfind("screen_mirror=", 0) == 0) {
				mirror = std::atoi(line.c_str() + 14) != 0;
			} else if (line.rfind("screen_aspect=", 0) == 0) {
				aspect = static_cast<float>(std::atof(line.c_str() + 14));
			} else {
				for (int k = 0; k < 4; ++k) {
					const std::size_t n = std::strlen(insetKeys[k]);
					if (line.rfind(insetKeys[k], 0) == 0) {
						inset[k] = static_cast<float>(std::atof(line.c_str() + n));
					}
				}
			}
		}
		Ui::SetOrientation(rotate, mirror, aspect);
		Ui::SetInsets(inset[0], inset[1], inset[2], inset[3]);
		REX::INFO("screen: rotate {} mirror {} aspect {:.3f}", rotate, mirror, aspect);
	}

	// the apps' own settings in PhoneTest.ini (Settings > App settings): key=<number>, booleans 0 / 1
	struct IniInt
	{
		const char* key;
		int Ui::Settings::*field;
	};
	struct IniBool
	{
		const char* key;
		bool Ui::Settings::*field;
	};
	constexpr IniInt kIniInts[] = { { "shop_banner", &Ui::Settings::shopBanner }, { "shop_repeat", &Ui::Settings::shopRepeat },
		{ "shop_lang", &Ui::Settings::shopLang }, { "shop_sort", &Ui::Settings::shopSort }, { "msg_keep", &Ui::Settings::msgKeep },
		{ "scan_range", &Ui::Settings::scanRange }, { "mouse", &Ui::Settings::mouse }, { "mouse_speed", &Ui::Settings::mouseSpeed },
		{ "call_volume", &Ui::Settings::callVolume } };
	constexpr IniBool kIniBools[] = { { "shop_quest_reviews", &Ui::Settings::shopQuestReviews },
		{ "msg_objective", &Ui::Settings::msgObjective }, { "msg_quest_done", &Ui::Settings::msgQuestDone },
		{ "msg_level", &Ui::Settings::msgLevel }, { "msg_battery", &Ui::Settings::msgBattery }, { "msg_apps", &Ui::Settings::msgApps },
		{ "call_in", &Ui::Settings::callIn }, { "msg_banner", &Ui::Settings::msgBanner }, { "scan_dead", &Ui::Settings::scanDead }, { "scan_others", &Ui::Settings::scanOthers } };

	// "<key>=" at the start of a_line: the value after it
	const char* IniValue(const std::string& a_line, const char* a_key)
	{
		const std::size_t n = std::strlen(a_key);
		return a_line.size() > n && a_line.compare(0, n, a_key) == 0 && a_line[n] == '=' ? a_line.c_str() + n + 1 : nullptr;
	}

	bool AppIniLine(const std::string& a_line, Ui::Settings* a_into)
	{
		for (const auto& k : kIniInts) {
			if (const char* v = IniValue(a_line, k.key)) {
				if (a_into) a_into->*k.field = std::atoi(v);
				return true;
			}
		}
		for (const auto& k : kIniBools) {
			if (const char* v = IniValue(a_line, k.key)) {
				if (a_into) a_into->*k.field = std::atoi(v) != 0;
				return true;
			}
		}
		return false;
	}

	// brightness=<10..100> and open_key=<index into Ui's open-key choices> in PhoneTest.ini (Settings app)
	void LoadSettings()
	{
		std::ifstream in(kIniPath);
		std::string   line;
		Ui::Settings  st;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			if (line.rfind("brightness=", 0) == 0) {
				st.brightness = std::atoi(line.c_str() + 11);
			} else if (line.rfind("open_key=", 0) == 0) {
				st.openKey = std::atoi(line.c_str() + 9);
			} else if (line.rfind("sound=", 0) == 0) {
				st.sound = std::atoi(line.c_str() + 6) != 0;
			} else if (line.rfind("vibration=", 0) == 0) {
				st.vibration = std::atoi(line.c_str() + 10) != 0;
			} else if (AppIniLine(line, &st)) {
			} else if (line.rfind("music_volume=", 0) == 0) {
				st.musicVolume = std::atoi(line.c_str() + 13);
			} else if (line.rfind("music_shuffle=", 0) == 0) {
				st.musicShuffle = std::atoi(line.c_str() + 14) != 0;
			} else if (line.rfind("music_source=", 0) == 0) {
				st.musicSource = std::atoi(line.c_str() + 13);
			} else if (line.rfind("language=", 0) == 0) {
				if (const int m = Lang::ModeOf(line.c_str() + 9); m >= 0) st.language = m;
			} else if (line.rfind("pad_open=", 0) == 0) {
				st.padOpen = std::atoi(line.c_str() + 9);
			} else if (line.rfind("dev_keys=", 0) == 0) {
				g_devKeys = std::atoi(line.c_str() + 9) != 0;
			} else if (line.rfind("camera_anim=", 0) == 0) {
				g_cameraAnim = std::atoi(line.c_str() + 12) != 0;
			} else if (line.rfind("battery=", 0) == 0) {
				st.battery = std::atoi(line.c_str() + 8);
			} else if (line.rfind("casino=", 0) == 0) {
				st.casino = std::atoi(line.c_str() + 7) != 0;
			} else if (line.rfind("widgets=", 0) == 0) {
				st.widgets = line.substr(8);
			} else if (line.rfind("fade_id=", 0) == 0) {
				Stats::SetFadeNative(std::strtoull(line.c_str() + 8, nullptr, 10));  // Game.FadeOutGame, see stats.cpp
			}
		}
		Ui::SetSettings(st);
		const auto now = Ui::GetSettings();
		REX::INFO("settings: brightness {}% open key {}", now.brightness, Ui::OpenKeyName(now.openKey));
	}

	// the game's text language. The game's sLanguage:General setting names the strings files it loads ("en", "ja",
	// "ptbr", ...): that is the language of the game's text, unless a community translation replaced those files'
	// text. So the script of the Credits form's name (MISC 0000000F, read through GetFullName, ID 47496) wins when it
	// is not Latin: Cyrillic -> "ru", kana -> "ja", CJK ideographs -> "zhhans". The script cannot tell Japanese from
	// Chinese (a name may start with a kanji), so when the setting is "ja" or "zhhans" and the script is CJK, the
	// setting wins. Without the setting, the Latin names of the Credits form tell the remaining languages apart (not
	// German and Portuguese).
	void DetectGameLanguage()
	{
		std::string setting;
		if (auto* ini = RE::INISettingCollection::GetSingleton()) {
			if (const auto* s = ini->GetSetting("sLanguage:General"); s && s->GetType() == RE::Setting::Type::kString) {
				setting = std::string(s->GetString());
				for (auto& ch : setting) ch = char(std::tolower(static_cast<unsigned char>(ch)));
			}
		}
		Lang::SetStringsLanguage(setting);

		const char* name = nullptr;
		if (auto* credits = RE::TESForm::LookupByID(0x0000000F)) {
			using fn_t = const char* (*)(const RE::TESForm*);
			name = reinterpret_cast<fn_t>(REL::ID(47496).address())(credits);
		}
		const std::string text = name ? name : "";
		std::string       script;
		for (std::size_t i = 0; i < text.size(); ++i) {
			const auto b = static_cast<unsigned char>(text[i]);
			// UTF-8 lead bytes: 0xD0 / 0xD1 Cyrillic (U+0400..U+047F), 0xE3 0x82 / 0x83 kana, 0xE4..0xE9 CJK ideographs
			if (b == 0xD0 || b == 0xD1) {
				script = "ru";
				break;
			}
			if (b == 0xE3 && i + 1 < text.size() && (static_cast<unsigned char>(text[i + 1]) == 0x82 || static_cast<unsigned char>(text[i + 1]) == 0x83)) {
				script = "ja";
				break;
			}
			if (b >= 0xE4 && b <= 0xE9) {
				script = "zhhans";
				break;
			}
		}
		const auto  cjk = [](const std::string& a_code) { return a_code == "ja" || a_code == "zhhans"; };
		std::string code;
		if (!script.empty() && !(cjk(script) && cjk(setting))) {
			code = script;
		} else if (Lang::IsGameStringsCode(setting)) {
			code = setting;
		} else {
			static const std::pair<const char*, const char*> kNames[] = { { "Crédits", "fr" }, { "Créditos", "es" }, { "Crediti", "it" },
				{ "Kredyty", "pl" } };
			code = "en";
			for (const auto& [credits, lang] : kNames) {
				if (text == credits) code = lang;
			}
		}
		Lang::SetGameLanguage(code);
		REX::INFO("language: sLanguage:General '{}', game text '{}' -> {} (strings: {}, shown: {})", setting, text, code, Lang::StringsCode(),
			Lang::Code());
	}

	// rewrite the settings lines of the ini, keeping every other line
	void SaveSettings()
	{
		const auto               st = Ui::GetSettings();
		std::vector<std::string> lines;
		{
			std::ifstream in(kIniPath);
			std::string   line;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r') {
					line.pop_back();
				}
				const bool ours = line.rfind("brightness=", 0) == 0 || line.rfind("open_key=", 0) == 0 || line.rfind("sound=", 0) == 0 ||
				                  line.rfind("vibration=", 0) == 0 || line.rfind("music_volume=", 0) == 0 || line.rfind("language=", 0) == 0 ||
				                  line.rfind("pad_open=", 0) == 0 || line.rfind("battery=", 0) == 0 || line.rfind("music_shuffle=", 0) == 0 ||
				                  line.rfind("music_source=", 0) == 0 || line.rfind("casino=", 0) == 0 || line.rfind("widgets=", 0) == 0 ||
				                  AppIniLine(line, nullptr);
				if (!ours) {
					lines.push_back(line);
				}
			}
		}
		lines.push_back("brightness=" + std::to_string(st.brightness));
		lines.push_back("open_key=" + std::to_string(st.openKey));
		lines.push_back(std::string("sound=") + (st.sound ? "1" : "0"));
		lines.push_back(std::string("vibration=") + (st.vibration ? "1" : "0"));
		lines.push_back("music_volume=" + std::to_string(st.musicVolume));
		lines.push_back(std::string("music_shuffle=") + (st.musicShuffle ? "1" : "0"));
		lines.push_back("music_source=" + std::to_string(st.musicSource));
		lines.push_back("language=" + Lang::ModeIni(st.language));
		lines.push_back("pad_open=" + std::to_string(st.padOpen));
		lines.push_back("battery=" + std::to_string(st.battery));
		if (st.casino) lines.push_back("casino=1");
		lines.push_back("widgets=" + st.widgets);
		for (const auto& k : kIniInts) lines.push_back(std::string(k.key) + "=" + std::to_string(st.*k.field));
		for (const auto& k : kIniBools) lines.push_back(std::string(k.key) + "=" + (st.*k.field ? "1" : "0"));
		std::ofstream out(kIniPath, std::ios::trunc);
		for (const auto& l : lines) {
			out << l << '\n';
		}
		REX::INFO("settings saved: brightness {}% open key {}", st.brightness, Ui::OpenKeyName(st.openKey));
	}

	// While the phone is out, the game must not act on the buttons the phone uses (controller A / B / D-pad):
	// an input enable layer, the mechanism behind Papyrus InputEnableLayer.DisablePlayerControls (native
	// FUN_142024A90 calls EnableUserEvent ID 63121 / EnableOtherEvent ID 65852 on the layer; layer from
	// BSInputEnableManager::AllocateNewLayer ID 124211, manager ID 938036). Walking and looking stay enabled.
	RE::BSInputEnableLayer* g_inputLayer = nullptr;
	bool                    g_inputBlocked = false;

	// a_force: apply even if our state says it is applied. A save made with the phone out stores our layer's disabled
	// controls and the load restores them after our own reset (seen in game: no jumping after a load until the phone
	// was opened and put away again), so after a load the controls are enabled once more by force.
	void BlockGameInput(bool a_block, bool a_force = false)
	{
		if (a_block == g_inputBlocked && !a_force) {
			return;
		}
		auto* mgr = RE::BSInputEnableManager::GetSingleton();
		if (!mgr) {
			return;
		}
		if (!g_inputLayer && !mgr->AllocateNewLayer(&g_inputLayer, "PhoneTest")) {
			REX::WARN("input: could not allocate an input enable layer");
			return;
		}
		using UF = RE::USER_EVENT_FLAG;
		using OF = RE::OTHER_EVENT_FLAG;
		const auto user = UF::Fighting | UF::Sneaking | UF::Jumping;
		// Favorites alone did not stop the controller's quick menu (D-pad): every menu and action the pad could reach is
		// off; the FavoritesMenu is also closed if it opens anyway (Tick)
		const auto other = OF::Activate | OF::Favorites | OF::HandScanner | OF::VATS | OF::CamSwitch | OF::Journal | OF::FastTravel |
		                   OF::PipboyLight | OF::ZKey | OF::Takeoff | OF::Inventory | OF::GravJump;
		g_inputLayer->EnableUserEvent(user, !a_block, RE::USER_EVENT_SENDER_ID::Script);
		g_inputLayer->EnableOtherEvent(other, !a_block, RE::USER_EVENT_SENDER_ID::Script);
		// FarTravel must stay enabled: the game ends cruise mode as soon as a layer disables it (FUN_1413FDA60, checked
		// on every cruise update), unless some layer turned off "cruise mode requires far travel" (the SFBGS050
		// incursion quest does). Up to 1.5.3 the phone disabled it, so a restore still enables it: a save may hold it off.
		if (!a_block) {
			g_inputLayer->EnableOtherEvent(OF::FarTravel, true, RE::USER_EVENT_SENDER_ID::Script);
		}
		g_inputBlocked = a_block;
		REX::INFO("input: game controls {} (layer {})", a_block ? "blocked" : "restored", g_inputLayer->GetLayerID());
	}

	// A save stores the input layers. While the phone is out our layer has controls disabled, so a save made then would
	// load with them disabled (no jumping). At a save's Begin (SaveLoadEvent, sent right before the save is written) the
	// controls are enabled for the save and disabled again once it is done.
	bool g_inputOpenedForSave = false;
	void OpenInputForSave(bool a_saving)
	{
		if (a_saving && g_inputBlocked) {
			BlockGameInput(false);
			g_inputOpenedForSave = true;
		} else if (!a_saving && g_inputOpenedForSave) {
			// the save ran synchronously between Begin and its result: the phone is still out
			g_inputOpenedForSave = false;
			BlockGameInput(true);
		}
	}

	// The 1st-person graph's movement locks (graph variables, as ChronoMark's WristReset clears them on load and put-away):
	// a slate a loaded save put in the hands can leave them set after it is put away, and the player cannot walk. Returns
	// true if one was set (and is now cleared). Setter = what Papyrus SetAnimationVariableInt calls (FUN_140F0A370, ID 73224:
	// holder player+0x60, name, value, 0; the VM is used only for its error message); getter = holder vtable +0x98.
	bool ClearMovementLocks()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return false;
		}
		static const RE::BSFixedString names[] = { RE::BSFixedString("DisableAnimationDriven"), RE::BSFixedString("DisableAllowRotation") };
		static REL::Relocation<bool (*)(std::uintptr_t, const RE::BSFixedString*, std::int32_t, std::uint64_t)> set{ REL::ID(73224) };
		const auto holder = reinterpret_cast<std::uintptr_t>(player) + 0x60;
		using Get_t = bool (*)(std::uintptr_t, const RE::BSFixedString*, std::int32_t*);
		const auto get = (*reinterpret_cast<Get_t* const*>(holder))[0x98 / 8];
		bool       any = false;
		for (const auto& n : names) {
			std::int32_t v = 0;
			const bool   found = get(holder, &n, &v);
			REX::INFO("phone: graph variable {} = {}{}", n.c_str(), v, found ? "" : " (not found)");
			if (found && v != 0) {
				any = true;
				set(holder, &n, 0, 0);
			}
		}
		return any;
	}

	// controller rumble, if enabled in the Settings app
	void Buzz(float a_small, float a_big, float a_seconds)
	{
		if (Ui::GetSettings().vibration) {
			Stats::Rumble(a_small, a_big, a_seconds);
		}
	}

	// button sound (the game's own menu sounds) and a light tick on Enter
	void PlayFeedback(Ui::Feedback a_fb)
	{
		if (a_fb == Ui::Feedback::kNone) {
			return;
		}
		if (Ui::GetSettings().sound) {
			switch (a_fb) {
			case Ui::Feedback::kMove: Stats::PlayUiSound("UIMenuGeneralFocus"); break;
			case Ui::Feedback::kOpen:
			case Ui::Feedback::kAction: Stats::PlayUiSound("UIMenuGeneralOK"); break;
			case Ui::Feedback::kBack: Stats::PlayUiSound("UIMenuGeneralCancel"); break;
			default: break;
			}
		}
		if (a_fb == Ui::Feedback::kOpen || a_fb == Ui::Feedback::kAction) {
			Buzz(0.2f, 0.0f, 0.04f);
		}
	}

	std::vector<std::string> LoadModels()
	{
		std::vector<std::string> models;
		std::ifstream            in(kIniPath);
		std::string              line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') {
				line.pop_back();
			}
			if (line.rfind("model=", 0) == 0 && line.size() > 6) {
				models.push_back(line.substr(6));
			}
		}
		if (models.empty()) {
			models.emplace_back("AnimObjects\\AnimObjectDataSlate.nif");
		}
		return models;
	}

	std::array<bool, kBindings.size()> g_down{};
	bool                               g_cycleDown = false;
	std::size_t                        g_model = 0;
	std::atomic_bool                   g_ready{ false };
	bool                               g_open = false;
	bool                               g_preloaded = false;  // current model shown once (see QueuePreloadOpen)
	int                                g_refusedCloses = 0;  // closes refused in a row (outside game menus)
	bool                               g_openKeyDown = false;
	std::array<bool, 6>                g_navDown{};
	constexpr std::size_t              kStepPhotoMode = 99;  // Step::binding value: open the game's photo mode
	constexpr std::size_t              kStepAcceptMission = 98;  // Step::binding value: accept g_acceptQuest
	constexpr std::size_t              kStepViewThird = 97;      // Step::binding value: to 3rd person (graph rebuild)
	constexpr std::size_t              kStepViewFirst = 96;      // Step::binding value: back to 1st person
	constexpr std::size_t              kStepUnlock = 94;         // Step::binding value: clear movement locks after a load
	int                                g_recoverTries = 0;  // closes left for a slate a loaded save put in the hands
	std::uint32_t                      g_acceptQuest = 0;
	std::uint32_t                      g_acceptWatch = 0;  // accepted remotely: track it once its objectives show
	std::chrono::steady_clock::time_point g_acceptUntil{};
	bool                               g_charging = false;  // Charge app: the game is faded out, a key fills the battery

	// Timed follow-up actions (preload: a model that is not loaded yet is missing on its first open, so after a
	// model change we open, close and open again).
	struct Step
	{
		std::chrono::steady_clock::time_point at;
		std::size_t                           binding;
	};
	std::deque<Step> g_steps;

	// last successful open / close; the next one waits until its animation is over
	constexpr auto                        kActionGap = std::chrono::milliseconds(2500);
	std::chrono::steady_clock::time_point g_lastAction{};


	bool Perform(const Binding& a_b);

	// A game menu that takes the controls is up (pause menu, console, ...). The phone ignores its keys and buttons
	// then: B closes the pause menu and must not also put the phone away (the engine refuses the close while the menu
	// is up, which looked like a stale phone and gave the controls back with the phone still in hand).
	bool GameMenuOpen(bool a_ignoreFavorites = false)
	{
		static const RE::BSFixedString kMenus[] = { "PauseMenu", "Console", "MessageBoxMenu", "LoadingMenu", "DataMenu",
			"InventoryMenu", "MainMenu", "PhotoModeMenu", "DialogueMenu", "BarterMenu", "ContainerMenu",
			"SpaceshipEditorMenu", "SleepWaitMenu", "PickpocketMenu", "LockpickingMenu", "SecurityMenu", "FavoritesMenu",
			"GalaxyStarMapMenu", "WorkshopMenu", "SkillsMenu", "StatusMenu", "LevelUpMenu", "BookMenu", "TerminalMenu",
			"MonocleMenu" };
		static const RE::BSFixedString kFavorites{ "FavoritesMenu" };
		static auto next = std::chrono::steady_clock::time_point{};
		static bool open = false, openOther = false;  // any menu / any menu but the quick menu (FavoritesMenu)
		const auto  now = std::chrono::steady_clock::now();
		if (now >= next) {
			next = now + std::chrono::milliseconds(50);
			open = openOther = false;
			if (auto* ui = RE::UI::GetSingleton()) {
				for (const auto& m : kMenus) {
					if (ui->IsMenuOpen(m)) {
						open = true;
						if (m != kFavorites) {
							openOther = true;
							break;
						}
					}
				}
			}
		}
		return a_ignoreFavorites ? openOther : open;
	}

	void QueuePreloadOpen()
	{
		using namespace std::chrono_literals;
		// The equip/unequip animations must finish first: at 700 ms spacing most actions returned false (in game).
		constexpr auto gap = 2500ms;
		const auto     now = std::chrono::steady_clock::now();
		g_steps.clear();
		if (g_open) {
			g_steps.push_back({ now, 1 });            // close
			g_steps.push_back({ now + gap, 0 });      // open (loads the model)
			g_steps.push_back({ now + 2 * gap, 1 });  // close
			g_steps.push_back({ now + 3 * gap, 0 });  // open (shows it)
		} else {
			g_steps.push_back({ now, 0 });
			g_steps.push_back({ now + gap, 1 });
			g_steps.push_back({ now + 2 * gap, 0 });
		}
	}

	RE::TESObjectANIO* PhoneANIO()
	{
		static RE::TESObjectANIO* anio = nullptr;
		if (!anio) {
			anio = RE::TESForm::LookupByEditorID<RE::TESObjectANIO>(RE::BSFixedString{ kPhoneANIO });
		}
		return anio;
	}

	void CycleModel()
	{
		auto* anio = PhoneANIO();
		if (!anio) {
			REX::WARN("cycle: ANIO '{}' not found (StarPhoneProMax.esm not enabled?)", kPhoneANIO);
			return;
		}
		const auto models = LoadModels();
		g_model = (g_model + 1) % models.size();
		REX::INFO("cycle: model {}/{} '{}'", g_model + 1, models.size(), models[g_model]);
		anio->model = models[g_model].c_str();  // the phone's own AnimObject: NPCs never use it
		Screen::SetMarker(static_cast<std::uint32_t>(g_model + 1));
		QueuePreloadOpen();
		g_preloaded = true;
	}

	// The engine's PerformAction for the player, no phone state changes. Returns true when the engine performed it.
	bool PerformRaw(const Binding& a_b)
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		auto* form = RE::TESForm::LookupByID(a_b.formID);
		const auto fn = *reinterpret_cast<PerformAction_t*>(kPerformActionPtr.address());

		if (!player || !form || !fn) {
			REX::WARN("{}: missing player={} form={} fn={}", a_b.name, (void*)player, (void*)form, (void*)fn);
			return false;
		}
		const auto type = *reinterpret_cast<const std::uint8_t*>(reinterpret_cast<std::uintptr_t>(form) + 0x2E);
		if (type != kFormTypeAACT) {
			REX::WARN("{}: form {:08X} has type {} (expected AACT = {})", a_b.name, a_b.formID, type, kFormTypeAACT);
			return false;
		}

		ActionData data;
		std::memset(&data, 0, sizeof(data));
		data.vtblInput = reinterpret_cast<void*>(kActionDataVtblInput.address());
		data.vtblOutput = reinterpret_cast<void*>(kActionDataVtblOutput.address());
		data.source = player;
		data.action = form;

		return fn(&data);
	}

	// queue a close a little later unless one is queued already
	void RetryClose(std::chrono::milliseconds a_after)
	{
		for (const auto& s : g_steps) {
			if (s.binding == 1) return;
		}
		g_steps.push_back({ std::chrono::steady_clock::now() + a_after, 1 });
	}

	// queue a close for a slate a loaded save put in the hands: it runs only while we still think the phone is away and
	// tries are left, so it never puts away a phone the player has just taken out
	constexpr std::size_t kStepRecoverClose = 95;
	void RecoverClose(std::chrono::milliseconds a_after)
	{
		for (const auto& s : g_steps) {
			if (s.binding == kStepRecoverClose) return;
		}
		g_steps.push_back({ std::chrono::steady_clock::now() + a_after, kStepRecoverClose });
	}

	// black screen check: a few seconds after an open the screen texture must be ours, else tell the player why
	std::chrono::steady_clock::time_point g_screenCheckAt{};
	bool                                  g_blackWarned = false;  // once per game session

	Ui::Contact g_caller;  // whose incoming call rings now (formID 0: nobody's)
	int         g_callCard = 0;  // the HUD card of that call: 0 not needed, 1.. seconds waited for the picture, -1 shown

	struct CallTurn
	{
		std::chrono::steady_clock::time_point since{}, next{};  // waiting since; not before
	};
	std::map<std::uint32_t, CallTurn>     g_callTurns;  // by companion; empty again after a save load (HandleLoad)
	std::chrono::steady_clock::time_point g_nextCall{};  // between two companions

	// Returns true when the engine performed the action.
	bool Perform(const Binding& a_b)
	{
		const bool ok = PerformRaw(a_b);
		REX::INFO("{} ({:08X}) -> PerformAction returned {}", a_b.name, a_b.formID, ok);
		if (ok || a_b.formID == 0x0001901F) {
			g_refusedCloses = 0;
		}
		if (ok) {
			g_lastAction = std::chrono::steady_clock::now();
			const bool recovered = !g_open && a_b.formID != 0x0001901F && g_recoverTries > 0;
			g_recoverTries = 0;
			if (recovered) {
				// The slate a loaded save put in the hands is away, but the 1st-person graph may not go back to walking
				// (the player could move only while holding the phone; seen in game). Once the put-away animation is
				// over: clear the graph's movement locks; if none was set, switch the view (3rd person and back rebuilds
				// the graph, which fixed it by hand).
				REX::INFO("phone: slate from the loaded save put away; checking the movement locks in 1.5 s");
				g_steps.push_back({ g_lastAction + std::chrono::milliseconds(1500), kStepUnlock });
			}
			g_open = a_b.formID == 0x0001901F;
			if (g_open) {
				LoadScreenOptions();
				Ui::OnOpen();
				if (g_caller.formID) Ui::ShowIncoming(g_caller);  // taken out to answer
				ViewProbe::Run();  // second-view research: log the renderer's view / output tables
			}
			Screen::SetActive(g_open);
			Camera::SetActive(g_open);
			BlockGameInput(g_open);
			// the first open of a model may load the texture late: give it 4 s
			g_screenCheckAt = g_open ? g_lastAction + std::chrono::seconds(4) : std::chrono::steady_clock::time_point{};
		} else if (g_open && a_b.formID != 0x0001901F && GameMenuOpen()) {
			// a menu is up: the close comes again once it can run
			REX::INFO("phone: close refused while a game menu is open; trying again in 1 s");
			RetryClose(std::chrono::milliseconds(1000));
		} else if (g_open && a_b.formID != 0x0001901F && ++g_refusedCloses < 2) {
			// a refusal can be passing (the raise animation, a stagger): try once more before calling the state stale
			REX::INFO("phone: close refused; trying again in 1 s");
			RetryClose(std::chrono::milliseconds(1000));
		} else if (g_open && a_b.formID != 0x0001901F) {
			// The engine refuses to close a slate the player is not holding. That happens after a save was
			// loaded while the phone was open: our state survives the load, the player's hands do not.
			// Drop the stale state, otherwise every key press would only retry the close.
			REX::INFO("phone state was stale (not held any more, e.g. after a load); reset to closed");
			g_open = false;
			Screen::SetActive(false);
			Camera::SetActive(false);
			BlockGameInput(false);
		} else if (!g_open && a_b.formID == 0x0001901F) {
			// The other way round: a save made with the phone out loads with the slate back in the hands while we
			// think it is away, and the engine refuses every open. Put it away; the next open works.
			REX::INFO("phone: open refused, the slate may still be held (a save made with the phone out); putting it away");
			g_recoverTries = 1;
			RecoverClose(std::chrono::milliseconds(300));
		} else if (!g_open && g_recoverTries > 0 && --g_recoverTries > 0) {
			// the close after a load: refused while the loaded game is still settling (or nothing is held); try again
			RecoverClose(std::chrono::milliseconds(1500));
		}
		return ok;
	}

	// ---- Camera page hold animation ----
	// The phone's Camera page plays a 1st-person animation: the mod's Human_1stPersonRoot.agx adds a PhoneCamera
	// state to the dataslate state machine (Idle <-> PhoneCamera on events PhoneCameraIn / PhoneCameraOut, file
	// PhoneCamera_DataSlate.af; tools/make_camera_graph.py, tools/make_camera_anim.py).
	// Sending the event: PerformAction (FUN_1419AA9A0 -> FUN_1419AAAF0) picks the IDLE, writes its event name into the
	// action data (+0x30) and hands it to the actor's animation graph holder at actor +0x60, vtable slot 1 (+0x08):
	// fn(holder, BSFixedString* event, 0) -> bool. We call that directly. (Going through ActionDataSlateClose with the
	// IDLE's event swapped did reach the graph, but the action's own close handling put the phone away.)
	bool SendSlateEvent(bool a_in)
	{
		static const RE::BSFixedString in("PhoneCameraIn");
		static const RE::BSFixedString out("PhoneCameraOut");
		const RE::BSFixedString&       ev = a_in ? in : out;

		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player) {
			return false;
		}
		const auto holder = reinterpret_cast<std::uintptr_t>(player) + 0x60;
		using Notify_t = bool (*)(std::uintptr_t, const RE::BSFixedString*, std::uintptr_t);
		const auto fn = (*reinterpret_cast<Notify_t* const*>(holder))[1];
		const bool ok = fn(holder, &ev, 0);
		REX::INFO("camera hold: {} -> graph notify returned {}", ev.c_str(), ok);
		return ok;
	}

	// Camera page edges: enter / leave the PhoneCamera state. Without the animation (camera_anim=0, or the event did
	// not go through) the arm takes the runtime bone offsets as before. Closing the phone from the Camera page needs
	// nothing: the graph goes PhoneCamera -> Unequip on DataSlateClose.
	void CameraHoldTick(bool a_open, bool a_on)
	{
		static bool held = false;
		if (!a_open || !g_cameraAnim) {
			held = false;
			Tuner::SetArmOffsets(true);
			return;
		}
		if (a_on == held) {
			return;
		}
		held = a_on;
		const bool ok = SendSlateEvent(a_on);
		Tuner::SetArmOffsets(!(a_on && ok));
	}

	// PhoneTest.ini camera_crop=x0,y0,x1,y1 (fractions of the screen) and camera_hide_hud=0/1, re-read every second.
	// The Camera page zoom (Ui::CameraZoom, 1x .. 3x) shrinks that region around its centre, every tick.
	void CameraPageTick(bool a_on)
	{
		static bool  hudHidden = false;
		static auto  next = std::chrono::steady_clock::now();
		static bool  hideHud = true;
		static float r[4] = { 0.4019F, 0.00F, 0.9381F, 0.6287F };  // 1.06x of the 1.1.1 crop, 2% left, top edge
		static float applied[5] = {};
		if (a_on) {
			const float z = std::clamp(Ui::CameraZoom(), 1.0F, 3.0F);
			const float cx = (r[0] + r[2]) * 0.5F, cy = (r[1] + r[3]) * 0.5F;
			const float hw = (r[2] - r[0]) * 0.5F / z, hh = (r[3] - r[1]) * 0.5F / z;
			const float want[5] = { cx - hw, cy - hh, cx + hw, cy + hh, z };
			if (std::memcmp(want, applied, sizeof(want)) != 0) {
				Camera::SetCropRegion(want[0], want[1], want[2], want[3]);
				std::memcpy(applied, want, sizeof(want));
			}
		}
		if (a_on && std::chrono::steady_clock::now() >= next) {
			next = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			std::ifstream in(kIniPath);
			std::string   line;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r') {
					line.pop_back();
				}
				if (line.rfind("camera_crop=", 0) == 0) {
					float v[4];
					if (std::sscanf(line.c_str() + 12, "%f,%f,%f,%f", &v[0], &v[1], &v[2], &v[3]) == 4) {
						std::copy(std::begin(v), std::end(v), std::begin(r));
					}
				} else if (line.rfind("camera_hide_hud=", 0) == 0) {
					hideHud = line.size() > 16 && line[16] != '0';
				}
			}
		}
		const bool wantHidden = a_on && hideHud;
		if (wantHidden != hudHidden) {
			if (auto* q = RE::UIMessageQueue::GetSingleton()) {
				const auto res = q->AddMessage(RE::BSFixedString{ "HUDMenu" }, wantHidden ? RE::UI_MESSAGE_TYPE::kHide : RE::UI_MESSAGE_TYPE::kShow);
				REX::INFO("camera: HUDMenu {} -> {}", wantHidden ? "hide" : "show", res);
			}
			hudHidden = wantHidden;
		}
	}

	void OpenPhotoMode()
	{
		auto* q = RE::UIMessageQueue::GetSingleton();
		if (!q) {
			REX::WARN("camera: no UIMessageQueue");
			return;
		}
		const auto r = q->AddMessage(RE::BSFixedString{ "PhotoModeMenu" }, RE::UI_MESSAGE_TYPE::kShow);
		REX::INFO("camera: PhotoModeMenu show -> {}", r);
	}

	// start with the first phone model of the ini (line 2; line 1 is the vanilla slate)
	// Preload a model into the engine's model cache, so the AnimObject shows on its FIRST open (otherwise its async
	// load finishes after the animation's AnimObjDraw and the hand is empty). Same calls as FUN_14242CB10 /
	// FUN_142428F00 in Starfield.exe 1.16.244:
	//   NormalizePath  (ID 137147, FUN_1427DB100)(char buf[0x108], path, path, "meshes\\") -> normalized path
	//   MakeResourceID (ID 137049, FUN_1427D7580)(u32 id[3], normalized)                   -> BSResource ID
	//   DemandModel    (ID 127164, FUN_142428730)(id, &handle, &args{u32 0, u8 0x2D, u8 0}, 5)
	//                  -> 0 loaded, 6 queued (async); the handle keeps the entry alive, so we never release it.
	bool PreloadModel(const std::string& a_path)
	{
		using normalize_t = const char* (*)(char*, const char*, const char*, const char*);
		using makeId_t = void (*)(std::uint32_t*, const char*);
		using demand_t = int (*)(const std::uint32_t*, void**, void*, std::uint32_t);
		static const REL::Relocation<normalize_t> normalize{ REL::ID(137147) };
		static const REL::Relocation<makeId_t>    makeId{ REL::ID(137049) };
		static const REL::Relocation<demand_t>    demand{ REL::ID(127164) };

		alignas(16) char buf[0x110]{};
		const char*      norm = normalize(buf, a_path.c_str(), a_path.c_str(), "meshes\\");
		if (!norm) {
			REX::WARN("preload: could not normalize '{}'", a_path);
			return false;
		}
		alignas(8) std::uint32_t id[4]{};
		makeId(id, norm);
		struct Args
		{
			std::uint32_t a = 0;
			std::uint8_t  b = 0x2D;
			std::uint8_t  c = 0;
			std::uint16_t pad = 0;
		} args;
		static void* handle = nullptr;  // kept for the session
		const int    r = demand(id, &handle, &args, 5);
		REX::INFO("preload: '{}' ({}) -> {} handle {}", a_path, norm, r, handle);
		return (r == 0 || r == 6) && handle != nullptr;
	}

	void UseDefaultModel()
	{
		const auto models = LoadModels();
		if (models.size() < 2) {
			return;
		}
		if (auto* anio = PhoneANIO()) {
			g_model = 1;
			anio->model = models[1].c_str();  // the ini's model line wins over the plugin's
			Screen::SetMarker(2);
			REX::INFO("model: '{}' ({:08X}) uses '{}'", kPhoneANIO, anio->GetFormID(), models[1]);
			// cached already: skip the open/close/open preload sequence on the first open
			g_preloaded = PreloadModel(models[1]);
		} else {
			REX::ERROR("model: ANIO '{}' not found: StarPhoneProMax.esm is not enabled, the hand holds a data slate", kPhoneANIO);
		}
	}

	bool KeyEdge(int a_vk, bool& a_wasDown)
	{
		const bool down = (GetAsyncKeyState(a_vk) & 0x8000) != 0;
		const bool edge = down && !a_wasDown;
		a_wasDown = down;
		return edge;
	}

	// ---- phone navigation keys: up, down, left, right, enter, back ----
	// Defaults: arrows, Enter, Backspace. An optional Data\SFSE\Plugins\PhoneTest_keys.ini (its own file, so a mod
	// update does not overwrite it, and a separate patch can ship one) remaps them: "up=W" ... "back=Q". Values: a
	// letter or digit, a key name (Up, Down, Left, Right, Enter, Backspace, Space, Tab, Insert, Delete, Home, End,
	// PageUp, PageDown, F1..F12, Numpad0..Numpad9) or a virtual-key code (0x51 / 81).
	constexpr const char*      kKeysPath = "Data\\SFSE\\Plugins\\PhoneTest_keys.ini";
	std::array<int, 6>         g_navVk{ 0x26, 0x28, 0x25, 0x27, 0x0D, 0x08 };
	constexpr const char*      kNavNames[6] = { "up", "down", "left", "right", "enter", "back" };

	// a key from the file: its virtual-key code and the label shown in the phone's prompts (0 if not understood)
	int ParseKey(std::string a_text, std::string& a_label)
	{
		while (!a_text.empty() && (a_text.back() == ' ' || a_text.back() == '\t' || a_text.back() == '\r')) a_text.pop_back();
		while (!a_text.empty() && (a_text.front() == ' ' || a_text.front() == '\t')) a_text.erase(0, 1);
		if (a_text.empty()) return 0;
		if (a_text.size() == 1 && std::isalnum(static_cast<unsigned char>(a_text[0]))) {
			const char ch = char(std::toupper(static_cast<unsigned char>(a_text[0])));
			a_label = std::string(1, ch);
			return ch;  // VK_A.. = 'A'.., VK_0.. = '0'..
		}
		std::string low = a_text;
		for (auto& ch : low) ch = char(std::tolower(static_cast<unsigned char>(ch)));
		static const std::pair<const char*, int> names[] = {
			{ "up", 0x26 }, { "down", 0x28 }, { "left", 0x25 }, { "right", 0x27 }, { "enter", 0x0D }, { "return", 0x0D },
			{ "backspace", 0x08 }, { "space", 0x20 }, { "tab", 0x09 }, { "insert", 0x2D }, { "delete", 0x2E }, { "home", 0x24 },
			{ "end", 0x23 }, { "pageup", 0x21 }, { "pagedown", 0x22 },
		};
		for (const auto& [name, vk] : names) {
			if (low == name) {
				a_label = a_text;
				return vk;
			}
		}
		if (low.size() >= 2 && low.size() <= 3 && low[0] == 'f') {
			const int n = std::atoi(low.c_str() + 1);
			if (n >= 1 && n <= 12) {
				a_label = "F" + std::to_string(n);
				return 0x70 + n - 1;
			}
		}
		if (low.rfind("numpad", 0) == 0 && low.size() == 7 && std::isdigit(static_cast<unsigned char>(low[6]))) {
			a_label = "Num" + low.substr(6);
			return 0x60 + (low[6] - '0');
		}
		const int vk = int(std::strtol(low.c_str(), nullptr, 0));  // 0x51 or 81
		if (vk > 0 && vk < 0xFF) {
			a_label = a_text;
			return vk;
		}
		return 0;
	}

	void LoadNavKeys()
	{
		std::ifstream in(kKeysPath);
		if (!in) {
			return;  // no file: the defaults
		}
		std::array<std::string, 6> labels;
		std::string                line;
		while (std::getline(in, line)) {
			if (line.empty() || line[0] == ';' || line[0] == '#') continue;
			const auto eq = line.find('=');
			if (eq == std::string::npos) continue;
			std::string name = line.substr(0, eq);
			while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
			for (auto& ch : name) ch = char(std::tolower(static_cast<unsigned char>(ch)));
			for (int i = 0; i < 6; ++i) {
				if (name != kNavNames[i]) continue;
				std::string label;
				const int   vk = ParseKey(line.substr(eq + 1), label);
				if (vk) {
					g_navVk[i] = vk;
					labels[i] = label;
				} else {
					REX::WARN("keys: {}: '{}' is not a key; keeping the default", kNavNames[i], line.substr(eq + 1));
				}
			}
		}
		Ui::SetNavKeyLabels(labels);
		REX::INFO("keys: phone navigation from {}: up 0x{:X} down 0x{:X} left 0x{:X} right 0x{:X} enter 0x{:X} back 0x{:X}", kKeysPath,
			g_navVk[0], g_navVk[1], g_navVk[2], g_navVk[3], g_navVk[4], g_navVk[5]);
	}

	bool g_padNavHold = false;  // controller buttons used to open / close are still held

	constexpr float kBackHoldSeconds = 0.6f;  // Back held this long: the open app's first page

	constexpr float kMusicDuck = 0.10f;  // music volume factor during dialogue

	// a key or mouse button went down since the last check (checked every 50 ms; the task runs far more often)
	bool KeyboardUsed()
	{
		static std::array<bool, 256>                 was{};
		static std::chrono::steady_clock::time_point next{};
		const auto                                   now = std::chrono::steady_clock::now();
		if (now < next) {
			return false;
		}
		next = now + std::chrono::milliseconds(50);
		bool used = false;
		for (int vk = 0x01; vk < 0xFF; ++vk) {
			if (vk == 0x03 || vk == 0x07 || (vk >= 0xC3 && vk <= 0xDA)) {
				continue;  // cancel, reserved, VK_GAMEPAD_* (the pad must not count as keyboard)
			}
			const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
			used = used || (down && !was[std::size_t(vk)]);
			was[std::size_t(vk)] = down;
		}
		return used;
	}

	// Third person: the phone is a 1st-person hand-held object, so the view goes to 1st person for it and back to 3rd
	// person once it is put away. PlayerCamera::ForceFirstPerson ID 113397 (FUN_141E8C7B0) / ForceThirdPerson ID 113398
	// (FUN_141E8C840); camera state pointers at +0x188 (index 0 first person, 20 third person), current state +0x10
	// (CommonLibSF IsInFirstPerson / IsInThirdPerson); checked in Ghidra for 1.16.244, NOT yet verified in game.
	bool                                  g_restoreThird = false;  // the phone switched the view: go back to 3rd person
	std::chrono::steady_clock::time_point g_viewWaitUntil{};       // switching to 1st person for an open (0: not)
	std::chrono::steady_clock::time_point g_viewReached{};         // 1st person reached during that wait (0: not yet)
	std::chrono::steady_clock::time_point g_viewRestoreAt{};       // go back to 3rd person then (0: not)
	constexpr auto kViewSettle = std::chrono::milliseconds(400);   // 1st-person body ready before the raise animation
	constexpr auto kViewRestoreDelay = std::chrono::milliseconds(1500);  // after a close: the put-away animation

	// weapon out when the phone was asked for: holster it first, open once it is away (or after a timeout)
	std::chrono::steady_clock::time_point g_holsterUntil{};
	bool                                  g_holstering = false;
	// take the phone out or put it away (open key, controller gesture, B on the home screen)
	void TogglePhone(bool a_afterHolster = false)
	{
		if (!a_afterHolster && !g_open) {
			if (g_holstering) return;  // already putting the weapon away for the phone
			if (Stats::IsSneaking()) {  // the hand animation does not play crouched: no phone
				Stats::HudNotify(Tr("蹲下时无法使用手机"));
				return;
			}
			if (g_viewWaitUntil != std::chrono::steady_clock::time_point{}) return;  // already going to 1st person
			if (auto* cam = RE::PlayerCamera::GetSingleton(); cam && cam->IsInThirdPerson()) {
				// 1st person first; Tick opens the phone once the view is there
				REX::INFO("phone: third person, switching to first person first");
				cam->ForceFirstPerson();
				g_restoreThird = true;
				g_viewRestoreAt = {};
				g_viewReached = {};
				g_viewWaitUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
				return;
			}
			if (const int state = Stats::WeaponState(); state != 0) {
				REX::INFO("phone: weapon out (state {}), holstering first", state);
				Stats::SheatheWeapon();
				g_holstering = true;
				g_holsterUntil = std::chrono::steady_clock::now() + std::chrono::seconds(2);
				return;
			}
		}
		const auto ready = g_lastAction + kActionGap;
		if (std::chrono::steady_clock::now() < ready) {
			// the raise / lower animation is still playing: an action now freezes the view (seen in game) -> queue it
			g_steps.push_back({ ready, std::size_t(g_open ? 1 : 0) });
		} else if (g_open) {
			if (!Perform(kBindings[1]) && !g_open) {
				Perform(kBindings[0]);  // the close failed on a stale state: the user wants the phone, open it
			}
		} else if (!g_preloaded) {
			QueuePreloadOpen();  // first open of this model shows nothing; open, close, open
			g_preloaded = true;
		} else {
			Perform(kBindings[0]);
		}
	}

	// a job board refresh: count the missions a few seconds later (the story manager starts them on its own time)
	std::chrono::steady_clock::time_point g_refreshCheck{};

	// SolNet live pages: "@news", "@story:<quest form ID hex>", "@here", "@ship", "@me"
	std::vector<Web::Block> LivePage(const std::string& a_id)
	{
		if (a_id == "@ssnn") return Stats::News({});
		if (a_id.rfind("@ssnnlist:", 0) == 0) return Stats::News(a_id.substr(10));
		if (a_id.rfind("@ssnn:", 0) == 0) return Stats::NewsStory(std::uint32_t(std::strtoul(a_id.c_str() + 6, nullptr, 16)));
		if (a_id == "@here") return Stats::Blocks(Stats::Location());
		if (a_id == "@ship") {
			const auto rows = Stats::Ship();
			if (rows.empty()) return { Web::Paragraph(Tr("没有家园飞船")) };
			return Stats::Blocks(rows);
		}
		if (a_id == "@me") return Stats::Blocks(Stats::Character());
		if (a_id == "@bank") return Stats::Bank();
		if (a_id == "@timeline") return Stats::Timeline();
		if (a_id.rfind("@history:", 0) == 0) return Stats::History(std::size_t(std::strtoul(a_id.c_str() + 9, nullptr, 10)));
		if (a_id.rfind("@buy:", 0) == 0) return Stats::ShopOrder(a_id);
		if (a_id.rfind("@pay:", 0) == 0) return Stats::ShopPay(a_id);
		if (a_id == "@social") return Stats::Social();
		if (a_id.rfind("@friend:", 0) == 0) return Stats::Friend(std::uint32_t(std::strtoul(a_id.c_str() + 8, nullptr, 16)));
		if (a_id.rfind("@post:", 0) == 0) return Stats::FeedPost(std::strtoull(a_id.c_str() + 6, nullptr, 10));
		if (a_id.rfind("@reply:", 0) == 0) return Stats::FeedReply(a_id.substr(7));
		if (a_id == "@boards") return Quests::Boards();
		if (a_id == "@terminals") return Quests::Terminals();
		if (a_id.rfind("@missions:", 0) == 0) return Quests::Missions(a_id.substr(10));
		if (a_id.rfind("@accept:", 0) == 0) {
			// remote accept: put the phone away, then send the mission board's accept event; the mission's script
			// shows the game's own confirmation box
			const auto id = std::uint32_t(std::strtoul(a_id.c_str() + 8, nullptr, 16));
			// one request per mission at a time; after 10 s it can be sent again (the player may have said No)
			static std::map<std::uint32_t, std::chrono::steady_clock::time_point> sent;
			const auto now = std::chrono::steady_clock::now();
			if (auto it = sent.find(id); it != sent.end() && now - it->second < std::chrono::seconds(10)) {
				return { Web::Paragraph(Tr("已经发送过接取请求。")) };
			}
			sent[id] = now;
			g_acceptQuest = id;
			Perform(kBindings[1]);
			g_steps.push_back({ std::chrono::steady_clock::now() + std::chrono::milliseconds(1500), kStepAcceptMission });
			return { Web::Paragraph(Tr("正在接取…收起手机后会弹出确认框。")) };
		}
		if (a_id.rfind("@refresh:", 0) == 0) {
			// a board's terminal, from the phone: the mission system makes the board's missions again
			static std::map<std::string, std::chrono::steady_clock::time_point> last;
			const auto board = a_id.substr(9, a_id.find(':', 9) - 9);  // "@refresh:<board>:<n>"
			const auto now = std::chrono::steady_clock::now();
			if (auto it = last.find(board); it != last.end() && now - it->second < std::chrono::seconds(30)) {
				return { Web::Paragraph(Tr("刚刚刷新过，请稍后再试。")), Web::Link(Tr("返回任务板"), "@missions:" + board) };
			}
			last[board] = now;
			const auto r = Quests::RefreshBoard(board, Stats::CurrentLocationId());
			if (r.sent <= 0) return { Web::Paragraph(r.error), Web::Link(Tr("返回任务板"), "@missions:" + board) };
			g_refreshCheck = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			return { Web::Paragraph(Tr("已连接终端，正在生成任务。几秒后回到任务板查看。")), Web::Link(Tr("返回任务板"), "@missions:" + board) };
		}
		if (a_id.rfind("@mission:", 0) == 0) return Quests::Mission(std::uint32_t(std::strtoul(a_id.c_str() + 9, nullptr, 16)));
		// forum, mail, search
		if (a_id == "@forum") return Net::Forum(Stats::NetHours());
		if (a_id.rfind("@board:", 0) == 0) return Net::Board(a_id.substr(7), Stats::NetHours());
		if (a_id.rfind("@thread:", 0) == 0) return Net::Thread(a_id.substr(8), Stats::NetHours());
		if (a_id == "@mail") return Net::Inbox(Stats::NetHours());
		if (a_id.rfind("@maildel:", 0) == 0) return Net::DeleteMail(std::strtoull(a_id.c_str() + 9, nullptr, 10), false);
		if (a_id.rfind("@maildelok:", 0) == 0) return Net::DeleteMail(std::strtoull(a_id.c_str() + 11, nullptr, 10), true);
		if (a_id.rfind("@mail:", 0) == 0) return Net::Message(std::strtoull(a_id.c_str() + 6, nullptr, 10), Stats::NetHours());
		if (a_id.rfind("@search:", 0) == 0) return Stats::Search(a_id.substr(8));
		if (a_id == "@trending") return Stats::Trending();
		// market, bounties, weather, homes
		if (a_id == "@sell") return Stats::Market();
		if (a_id.rfind("@sell:", 0) == 0) return Stats::Market(a_id.substr(6));
		if (a_id.rfind("@sellitem:", 0) == 0) return Stats::MarketItem(a_id.substr(10));
		if (a_id.rfind("@list:", 0) == 0) return Stats::MarketSell(a_id);
		if (a_id.rfind("@unlist:", 0) == 0) return Stats::MarketCancel(a_id);
		if (a_id == "@bounty") return Stats::Bounty();
		if (a_id.rfind("@paybounty:", 0) == 0) return Stats::PayBounty(a_id);
		if (a_id == "@planet") return Stats::Planet();
		if (a_id == "@homes") return Stats::Homes();
		return { Web::Heading("404"), Web::Paragraph(Tr("页面不存在。")) };
	}

	// one navigation key for the phone UI, and what its action asks for
	void Navigate(Ui::Key a_key)
	{
		// an external app on screen sees the key first (StarPhoneAPI.h); a key it used goes no further
		if (Ui::ExtKeyFirst(a_key)) {
			PlayFeedback(a_key == Ui::Key::kEnter ? Ui::Feedback::kAction :
			             a_key == Ui::Key::kBack  ? Ui::Feedback::kBack :
			                                        Ui::Feedback::kMove);
			return;
		}
		Ui::Feedback fb = Ui::Feedback::kNone;
		Ui::Input(a_key, &fb);
		PlayFeedback(fb);
	}

	// The phone is out but its screen texture was never caught: the screen is black. The phone's own dialogs are drawn
	// on that screen, so the reason goes to the game's HUD (two notifications: what happened, what to do), once.
	void CheckBlackScreen()
	{
		using tp = std::chrono::steady_clock::time_point;
		if (g_blackWarned || !g_open || g_screenCheckAt == tp{} || std::chrono::steady_clock::now() < g_screenCheckAt) {
			return;
		}
		g_screenCheckAt = tp{};
		const auto d = Screen::Diagnose();
		if (d.cause == Screen::Diagnosis::kCaptured) {
			return;
		}
		// nothing seen yet may only be a slow first load (a look-alike is certain): look once more 6 s later
		static bool waited = false;
		if (d.cause == Screen::Diagnosis::kNotSeen && !waited) {
			waited = true;
			g_screenCheckAt = std::chrono::steady_clock::now() + std::chrono::seconds(6);
			REX::INFO("black screen check: no screen texture yet, looking again in 6 s");
			return;
		}
		g_blackWarned = true;
		char        what[256];
		const char* fix = "";
		switch (d.cause) {
		case Screen::Diagnosis::kDownscaled:
			std::snprintf(what, sizeof(what), Tr("手机黑屏：屏幕贴图被缩小成了 %ux%u（应为 %ux%u）"), d.width, d.height, kScreenWidth, kScreenHeight);
			fix = Tr("贴图优化 mod 改了 PhoneScreenTest.dds：让它跳过这个文件，再重装 StarPhone");
			break;
		case Screen::Diagnosis::kConverted:
			std::snprintf(what, sizeof(what), "%s", Tr("手机黑屏：屏幕贴图被转换成了压缩格式"));
			fix = Tr("贴图压缩工具改了 PhoneScreenTest.dds：让它跳过这个文件，再重装 StarPhone");
			break;
		case Screen::Diagnosis::kNoHooks:
			std::snprintf(what, sizeof(what), "%s", Tr("手机黑屏：屏幕组件无法启动（D3D12）"));
			fix = Tr("详情见 PhoneTest.log");
			break;
		default:
			std::snprintf(what, sizeof(what), "%s", Tr("手机黑屏：游戏没有加载手机屏幕贴图"));
			if (Gallery::MyGamesDataShadowsScreen()) {
				// Nexus report: the game read loose files only from Documents\My Games\Starfield\Data
				fix = Tr("把 StarPhone 的 Textures、Meshes、Materials 文件夹放进 文档\\My Games\\Starfield\\Data");
			} else {
				fix = Tr("可能与 OptiScaler、帧生成、ReShade 等图形 mod 冲突，或贴图文件没有安装");
			}
			break;
		}
		static constexpr const char* kCauses[] = { "captured", "no hooks", "downscaled", "converted", "not seen" };
		REX::WARN("black screen: {} (look-alike {}x{} format {}); told the player: {} / {}", kCauses[int(d.cause)], d.width, d.height,
			d.format, what, fix);
		Stats::HudNotify(what);
		Stats::HudNotify(fix);
	}

	// ---- save loads ----
	// SaveLoadEvent (BSTGlobalEvent source, ID 82710): the save / load request dispatcher (FUN_1418501B0) sends Begin
	// synchronously right before it saves or loads, and the result after. At a load's Begin the old world still
	// exists: the tuner drops its scene references then (they outlived the load and crashed the game after loading a
	// save made on the Camera page). Our own state is reset at the next Tick; once the load succeeded, the slate the
	// save put back in the hands is put away and the view switched (see g_recoverTries).
	std::atomic_bool g_loadBegun{ false };
	std::atomic_bool g_loadDone{ false };
	// Save and quit (to the main menu or desktop): after the save the game tears the world down. Nothing of ours may
	// touch game objects from then on until a load succeeded: a crash in a reference's destructor right after
	// "save and quit to main menu" with the phone out (2026-12-03, Starfield.exe+B225E5, ~5 s after the save) had the
	// phone's data feeds (signal: nearby actors by handle, looked up and released) still running through the teardown.
	std::atomic_bool g_noWorld{ false };
	std::atomic_bool g_loadQuiet{ false };  // a save load began: quest changes stay silent a while once the game runs
	bool             g_recoverAfterLoad = false;  // the phone was out when the load began

	// ---- per-save phone state (savestate.cpp) ----
	// The character folder is snapshotted after every save, under the save's file name, and the loaded save's
	// snapshot is put back after a load (StateTick, first in Tick: before the 1 s poll reads or writes the folder).
	// A save with no snapshot (made before this, or on another PC) leaves the folder as it is.
	std::mutex                            g_stateLock;    // the two names below (sink thread -> Tick)
	std::string                           g_stateSaved;   // a save was written: snapshot it
	std::string                           g_stateLoaded;  // a load succeeded: restore it ("?" = read its name at the tick)
	std::chrono::steady_clock::time_point g_stateCollectAt{};

	// drop the snapshots of saves that are gone (the game rotates autosaves and quicksaves away)
	void StateCollect(const std::filesystem::path& a_dir, const std::string& a_id)
	{
		const auto folder = Stats::SaveFolder();
		std::set<std::string> saves;
		bool                  mine = false;
		std::error_code       ec;
		if (!folder.empty()) {
			for (auto it = std::filesystem::directory_iterator(folder, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
				if (it->path().extension() != L".sfs") continue;  // (names never end in .sfs: seen in game)
				const auto u8 = it->path().stem().u8string();
				std::string name(u8.begin(), u8.end());
				if (SaveState::CharacterOf(name) == a_id) mine = true;
				saves.insert(std::move(name));
			}
		}
		if (ec) {  // a partial list would drop snapshots of saves that exist
			REX::WARN("savestate: cannot list {}: {}; snapshots kept", folder.string(), ec.message());
			return;
		}
		if (!mine) {  // no save of this character there (another save location?): keep every snapshot
			REX::INFO("savestate: no save of {} in {}; snapshots kept", a_id, folder.string());
			return;
		}
		SaveState::Collect(a_dir, saves);
	}

	void StateSnapshot(const std::string& saved);

	void StateTick()
	{
		std::string saved, loaded;
		{
			std::lock_guard lk(g_stateLock);
			saved.swap(g_stateSaved);
			loaded.swap(g_stateLoaded);
		}
		if (!loaded.empty()) {
			if (loaded == "?") loaded = SaveProbe::CurrentSaveName();
			const auto id = SaveState::CharacterOf(loaded);
			const auto dir = Stats::CharacterDirOf(id);
			if (id.empty() || dir.empty()) {
				REX::INFO("savestate: loaded '{}': no character folder; phone data kept as it is", loaded);
			} else if (!SaveState::Has(dir, loaded)) {
				REX::INFO("savestate: no snapshot for {} (made before per-save state, or elsewhere); phone data kept as it is", loaded);
			} else {
				// drop what the modules read from the folder, without writing it back, then replace the folder
				Stats::ForgetCharacter();
				Battery::Forget();
				Shops::ForgetCharacter();
				SaveState::Restored r;
				{
					std::lock_guard lk(OS::Lock());
					r = SaveState::Restore(dir, loaded);
				}
				Ui::ExtForgetCharacter();
				if (r != SaveState::Restored::kOk) REX::WARN("savestate: restoring {} did not fully succeed ({})", loaded, int(r));
			}
		}
		if (!saved.empty()) StateSnapshot(saved);
	}

	// a save was written: record the character folder under its name
	void StateSnapshot(const std::string& saved)
	{
		{
			const auto id = SaveState::CharacterOf(saved);
			const auto dir = Stats::CharacterDirOf(id);
			if (id.empty() || dir.empty()) {
				REX::INFO("savestate: saved '{}': no character folder; no snapshot", saved);
				return;
			}
			Battery::Save();
			Shops::Flush();
			{
				std::lock_guard lk(OS::Lock());
				SaveState::Snapshot(dir, saved);
			}
			const auto now = std::chrono::steady_clock::now();
			if (now >= g_stateCollectAt) {
				g_stateCollectAt = now + std::chrono::minutes(10);
				StateCollect(dir, id);
			}
		}
	}

	class SaveLoadSink : public RE::BSTEventSink<RE::SaveLoadEvent>
	{
	public:
		RE::BSEventNotifyControl ProcessEvent(const RE::SaveLoadEvent& a_event, RE::BSTEventSource<RE::SaveLoadEvent>*) override
		{
			using Op = RE::SaveLoadEvent::OpType;
			using St = RE::SaveLoadEvent::Status;
			const auto op = a_event.opType;
			const bool load = op == Op::kLoadMostRecent || op == Op::kQuickload || op == Op::kLoad || op == Op::kLoadNamedFile;
			const bool save = op == Op::kAutosave || op == Op::kQuicksave || op == Op::kManualSave || op == Op::kExitSaveToMainMenu ||
			                  op == Op::kExitSaveToDesktop;
			if (save) {
				// the save is written right after Begin: our layer must not be saved with controls disabled
				if (a_event.status == St::kBegin || g_inputOpenedForSave) {
					REX::INFO("saveload: save op {} status {}", int(op), int(a_event.status));
				}
				OpenInputForSave(a_event.status == St::kBegin);
				const bool quit = op == Op::kExitSaveToMainMenu || op == Op::kExitSaveToDesktop;
				if (a_event.status != St::kBegin && a_event.status != St::kFailed) {
					// the save is written: its name is in the manager now (seen in game with status 1)
					auto name = SaveProbe::CurrentSaveName();
					if (!name.empty() && quit) {
						// save and quit: Tick may never run again (quit to desktop); the 1 s poll is already stopped
						// (g_noWorld, set at Begin), so the snapshot is taken here
						StateSnapshot(name);
					} else if (!name.empty()) {
						std::lock_guard lk(g_stateLock);
						g_stateSaved = std::move(name);
					}
				}
				if (quit && a_event.status == St::kBegin && !g_noWorld.exchange(true)) {
					// the world goes away after this save: drop our scene references now, like at a load's Begin, and
					// close the phone (HandleLoad); a save made with the phone out is recovered after the next load
					Stats::DialDropQuests();
					REX::INFO("saveload: save and quit; phone work stops until a save is loaded");
					Screen::SetActive(false);
					Camera::SetActive(false);
					Tuner::ForgetForLoad();
					Quests::Reset();
					Shops::Forget();
					g_loadBegun = true;
				}
				return RE::BSEventNotifyControl::kContinue;
			}
			if (!load) {
				return RE::BSEventNotifyControl::kContinue;
			}
			REX::INFO("saveload: load op {} status {}", int(op), int(a_event.status));
			if (a_event.status == St::kBegin) {
				Screen::SetActive(false);
				Camera::SetActive(false);
				Tuner::ForgetForLoad();
				Quests::Reset();
				Shops::Forget();
				Stats::DialDropQuests();  // the loaded save's scripts put their numbers in service again
				g_loadBegun = true;
				g_loadQuiet = true;
			} else if (a_event.status == St::kLoadSucceeded) {
				g_noWorld = false;
				g_loadDone = true;
				// the file a Load (op 6) is loading, seen in game; other loads: the manager's current name at the next tick
				auto name = op == Op::kLoad ? SaveProbe::LoadingSaveName() : std::string{};
				std::lock_guard lk(g_stateLock);
				g_stateLoaded = name.empty() ? std::string("?") : std::move(name);
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};
	SaveLoadSink g_saveLoadSink;

	// in Tick, first: the state a load leaves behind
	void HandleLoad()
	{
		if (g_loadBegun.exchange(false)) {
			if (g_open) {
				REX::INFO("phone: a save load began while the phone was out; reset to closed");
				g_recoverAfterLoad = true;
			}
			g_open = false;
			Screen::SetActive(false);
			Camera::SetActive(false);
			BlockGameInput(false);
			g_steps.clear();
			g_holstering = false;
			g_screenCheckAt = {};
			Call::Stop();  // a story heard in the game before the load does not count in the loaded one
			for (Call::Result r; Call::TakeResult(r);) {}
		}
		if (g_loadDone.exchange(false)) {
			// the loaded save may have been made with the phone out, whatever our state was before the load (seen in
			// game: a save made earlier with the phone out, loaded while the phone was away). Its disabled controls
			// came back with it: enable them again. A slate it put in the hands is put away (retried while the loaded
			// game settles; refused, and harmless, when the hands are empty), then the view is switched so the player
			// can walk again (Perform).
			REX::INFO("phone: save loaded (phone was {} before); restoring controls, putting away a slate the save may hold",
				g_recoverAfterLoad ? "out" : "away");
			g_recoverAfterLoad = false;
			// what companions waited for or were told belongs to the game before the load
			g_callTurns.clear();
			g_nextCall = {};
			if (g_caller.formID) {
				Call::Stop();
				g_caller = {};
				g_callCard = 0;
				HudCard::Hide();
			}
			BlockGameInput(false, true);
			g_recoverTries = 5;
			RecoverClose(std::chrono::milliseconds(1500));
		}
	}

	// The mouse on the phone (Settings > Mouse; mousein.h): the motion moves a cursor over the screen that selects
	// what it points at, a left click acts there, right click is Back (held: the app's first page), the wheel scrolls
	// (on the home screen: the pages), side buttons Left / Right. The middle button gives the motion back to the view
	// (and takes it again); then left click is Enter. On the Camera page the motion turns the view: left click takes
	// the photo, right click goes back, the wheel zooms.
	bool g_cursorWanted = true;  // cursor mode: the motion moves the cursor (else the view)

	void MouseTick(bool a_menu)
	{
		using Clock = std::chrono::steady_clock;
		const auto now = Clock::now();
		const auto set = Ui::GetSettings();
		const bool phone = g_open && g_steps.empty() && !a_menu && !g_noWorld.load();
		static bool wasPhone = false;
		if (phone && !wasPhone) g_cursorWanted = true;  // every time the phone comes out: the cursor
		wasPhone = phone;
		// the game window's procedure has to be ours to see the packets (textin.cpp subclasses it)
		static bool              hooked = false;
		static Clock::time_point nextHook{};
		if (phone && set.mouse != 0 && !hooked && now >= nextHook) {
			hooked = TextIn::HookWindow();
			nextHook = now + std::chrono::seconds(5);
			REX::INFO("mouse: game window {}", hooked ? "hooked" : "not found yet");
		}
		const bool on = phone && hooked && set.mouse != 0;
		int        camW = 0, camH = 0;
		const bool camera = on && Ui::CameraTarget(camW, camH);  // the viewfinder: aim with the view
		const bool cursor = on && g_cursorWanted && !camera;
		MouseIn::SetMode(!on ? MouseIn::kOff : cursor ? MouseIn::kCursor : MouseIn::kButtons);
		static bool shown = false;
		if (cursor != shown) {
			shown = cursor;
			Ui::PointerShow(cursor);
		}
		const auto in = MouseIn::Take();
		// probe line: packets the phone kept from the game and the ones that still reached it
		static int              kept = 0, passed = 0;
		static Clock::time_point nextLog{};
		kept += in.kept;
		passed += in.passed;
		if (phone && set.mouse != 0 && now >= nextLog) {
			if (nextLog != Clock::time_point{} && (kept || passed)) REX::INFO("mouse: {} packets kept from the game, {} passed (mode {})", kept, passed, set.mouse);
			kept = passed = 0;
			nextLog = now + std::chrono::seconds(10);
		}
		static int               wheel = 0, hwheel = 0;
		static int               spin = 0;  // notches in a row, each soon after the last (a fast spin)
		static Clock::time_point lastNotch{};
		static Clock::time_point rightSince{};
		static bool              rightHoldDone = false;
		static bool              wasOn = false;
		if (on != wasOn) Ui::SetMousePrompts(on);  // the prompts name the mouse buttons while it is on
		wasOn = on;
		if (!phone || set.mouse == 0) {
			wheel = hwheel = spin = 0;
			rightSince = {};
			return;
		}
		if (in.pressed || in.wheel || in.hwheel || (cursor && (in.dx || in.dy))) {
			Ui::SetPadPrompts(false);
			Ui::SetMousePrompts(true);  // back from the keyboard (the arrows set the key prompts again)
		}
		if ((in.pressed & MouseIn::kMiddle) && !camera) {
			g_cursorWanted = !g_cursorWanted;
			REX::INFO("mouse: middle button, the motion goes to the {}", g_cursorWanted ? "phone's cursor" : "view");
		}
		if (cursor && (in.dx || in.dy)) {
			const float k = Svc::Settings::kMouseSpeeds[std::size_t(std::clamp(set.mouseSpeed, 0, int(std::size(Svc::Settings::kMouseSpeeds)) - 1))];
			Ui::PointerMove(float(in.dx) * k, float(in.dy) * k);
		}
		// wheel: one step per notch (a free-spinning wheel sends less than a notch at a time). In a list a fast spin
		// goes faster: from the 3rd quick notch on 2 rows a notch, from the 6th 3. A page whose prompts name only ←→
		// (a photo, the scanner's range) takes it as Left / Right; the tilted wheel is Left / Right everywhere.
		wheel += in.wheel;
		for (; wheel >= 120 || wheel <= -120; wheel -= wheel > 0 ? 120 : -120) {
			const bool up = wheel > 0;
			spin = (now - lastNotch < std::chrono::milliseconds(90)) ? spin + 1 : 1;
			lastNotch = now;
			const int steps = spin >= 6 ? 3 : spin >= 3 ? 2 : 1;
			if (camera) Navigate(up ? Ui::Key::kRight : Ui::Key::kLeft);  // zoom in / out
			else if (cursor && Ui::AtHome()) Ui::HomeFlip(up ? -1 : 1);  // home: the pages
			else if (Ui::Wheel(up ? steps : -steps)) {}  // a page (StarSpot, SolNet, app pages) scrolls itself
			else if (Ui::WheelSideways()) Navigate(up ? Ui::Key::kLeft : Ui::Key::kRight);
			else {
				for (int i = 0; i < steps; ++i) Navigate(up ? Ui::Key::kUp : Ui::Key::kDown);
			}
		}
		hwheel += in.hwheel;
		for (; hwheel >= 120 || hwheel <= -120; hwheel -= hwheel > 0 ? 120 : -120) {
			if (cursor && Ui::AtHome()) Ui::HomeFlip(hwheel > 0 ? 1 : -1);
			else Navigate(hwheel > 0 ? Ui::Key::kRight : Ui::Key::kLeft);
		}
		if (in.pressed & MouseIn::kLeft) {
			if (cursor) {
				Ui::Key key = Ui::Key::kEnter;
				if (Ui::PointerClick(&key)) Navigate(key);
			} else {
				Navigate(Ui::Key::kEnter);
			}
		}
		if (in.pressed & MouseIn::kRight) {
			Navigate(Ui::Key::kBack);
			rightSince = now;
			rightHoldDone = false;
		}
		// right button held: the open app's first page (once per press)
		if (!(in.held & MouseIn::kRight)) {
			rightSince = {};
		} else if (rightSince != Clock::time_point{} && !rightHoldDone && now - rightSince >= std::chrono::duration<float>(kBackHoldSeconds)) {
			rightHoldDone = true;
			Navigate(Ui::Key::kBackHold);
		}
		if (in.pressed & MouseIn::kX1) Navigate(Ui::Key::kLeft);
		if (in.pressed & MouseIn::kX2) Navigate(Ui::Key::kRight);
	}

	// the card of the call on the HUD, with the avatar set in Contacts; asked again each second until the picture is read
	void CallCard()
	{
		const auto photo = Ui::ContactPhoto(g_caller);
		const auto image = photo.empty() ? nullptr : Images::Get(photo, 256, 256);
		if (!photo.empty() && !image && ++g_callCard <= 4) return;
		g_callCard = -1;
		const auto    key = Ui::OpenKeyName(Ui::GetSettings().openKey);
		char          text[256];
		HudCard::Card card;
		card.call = true;
		card.head = Tr("来电…");
		std::snprintf(text, sizeof(text), Tr("按 %s 接听"), key);
		card.tag = text;
		card.name = g_caller.name;
		card.score = g_caller.dial.empty() ? std::string(Tr("想和你当面谈谈")) : g_caller.where;
		if (image && !image->px.empty()) card.face = image->px, card.faceW = image->w, card.faceH = image->h;
		if (HudCard::Show(std::move(card), 30000)) return;
		std::snprintf(text, sizeof(text), Tr("%s 来电：按 %s 接听"), g_caller.name.c_str(), key);  // no HUD to draw on
		Stats::HudNotify(text);
	}

	// A companion who waits to talk in person (the game shows their quest's "talk to" objective then) and is not close by
	// calls the player: the phone rings for 30 s, answering plays one of the lines the game has for this. Nothing in
	// the game is changed; the talk itself happens in person. Once a second, game thread.
	void CompanionCalls(bool a_quiet)
	{
		using Clock = std::chrono::steady_clock;
		auto&      turns = g_callTurns;
		auto&      nextCall = g_nextCall;
		const auto now = Clock::now();
		// the player just talked to them on the phone: they do not call right after
		if (const auto v = Call::Get(); v.id && !v.incoming && (v.phase == Call::Phase::kTalking || v.phase == Call::Phase::kMenu)) {
			auto& t = turns[v.id];
			t.next = std::max(t.next, now + std::chrono::minutes(10));
		}
		if (g_caller.formID) {
			const auto v = Call::Get();
			const bool ours = v.incoming && v.id == g_caller.formID;
			if (ours && v.phase == Call::Phase::kIncoming) {
				if (g_open) {
					HudCard::Hide();
					g_callCard = 0;
				} else if (g_callCard > 0) {
					CallCard();
				}
				static int beat = 0;
				if (++beat % 2) Buzz(0.35f, 0.35f, 0.25f);
				return;
			}
			nextCall = now + std::chrono::minutes(5);
			if (g_caller.dial.empty()) {
				auto& t = turns[g_caller.formID];
				t.next = now + std::chrono::minutes(ours && !v.missed ? 90 : 30);  // answered, else missed, declined or cut off
				if (ours && v.missed) Ui::PushMessage(Tr("未接来电"), g_caller.name + Tr("想和你当面谈谈"));
			} else if (!ours || v.missed) {  // a quest's number: it stays ready, the player can call back
				if (ours) Ui::PushMessage(Tr("未接来电"), g_caller.name + " " + g_caller.where);
				Stats::DialMissed(g_caller.dial);
			}
			REX::INFO("call: from {:08X} {}", g_caller.formID, !ours ? "declined or cut off" : v.missed ? "missed" : "answered");
			g_caller = {};
			g_callCard = 0;
			HudCard::Hide();
			return;
		}
		if (a_quiet) return;
		// not in a fight or crouched, in a menu or a conversation, on another call, or while an app is used
		auto busy = [] {
			return Stats::WeaponState() != 0 || Stats::IsSneaking() || GameMenuOpen() || Call::Active() || !g_steps.empty() || (g_open && !Ui::AtHome()) ||
			       (Ui::GetSettings().battery != Battery::kOff && Battery::Percent() <= 0);
		};
		auto ring = [](const Ui::Contact& a_who) {
			g_caller = a_who;
			REX::INFO("call: {:08X} '{}' calls the player", a_who.formID, a_who.name);
			if (g_open) {
				Ui::ShowIncoming(a_who);
			} else {
				g_callCard = 1;
				CallCard();
			}
		};
		// somebody of a quest (dial.h): the quest asked for it, so it waits for a quiet moment and nothing else
		if (Ui::Contact who; Stats::DialCaller(who)) {
			if (!Ui::GetSettings().callIn) {  // the player wants no calls: only the note that they tried
				Ui::PushMessage(Tr("未接来电"), who.name + " " + who.where);
				Stats::DialMissed(who.dial);
			} else if (!busy()) {
				if (Stats::DialCall(who.dial, true)) ring(who);
				else Stats::DialMissed(who.dial);
			}
			return;
		}
		if (!Ui::GetSettings().callIn) return;
		static int tick = 0;
		if (++tick % 5) return;
		const auto waiting = Stats::CompanionsWaiting();
		std::erase_if(turns, [&](const auto& t) {
			return t.second.next < now && std::none_of(waiting.begin(), waiting.end(), [&](const auto& c) { return c.formID == t.first; });
		});
		for (const auto& c : waiting) {
			auto& t = turns[c.formID];
			if (c.distance >= 0 || !c.reach) {  // with the player: they say it themselves; on another world: no live call
				t.since = {};
				continue;
			}
			if (t.since == Clock::time_point{}) t.since = now;
			if (now - t.since < std::chrono::seconds(60) || now < t.next || now < nextCall) continue;
			if (busy()) return;
			if (!Stats::StartCall(c.formID, true)) {
				t.next = now + std::chrono::minutes(30);
				continue;
			}
			ring(c);
			return;
		}
	}

	// Runs on the game's task queue: poll the hotkeys, act on key-down edges.
	void Tick()
	{
		if (!g_ready.load()) {
			return;
		}
		HandleLoad();
		StateTick();  // per-save phone state: before anything reads or writes the character folder
		if (g_noWorld) {
			Call::Stop();
			return;  // save and quit: the world is being torn down (see g_noWorld); keys and feeds wait for a load
		}
		CheckBlackScreen();
		// ConstellationOS: app lifecycle and events, data feeds for the shown page (providers: InstallProviders)
		OS::Pump(g_open);
		// external apps' requests (StarPhoneAPI Fetch / Action) and topics; nothing to do without apps
		if (Ui::ExtCount() > 0) ExtData::Tick();
		// a game menu has the controls: keys and buttons are its own (edges are still consumed)
		const bool menu = GameMenuOpen();
		// typing for an external app (StarPhoneAPI TextCapture): the real keyboard and the IME go to the app (textin.cpp)
		{
			for (auto& e : TextIn::Take()) {
				const int type = e.kind == TextIn::Event::kText ? Ui::kExtChar : e.kind == TextIn::Event::kKey ? Ui::kExtEditKey : Ui::kExtCompose;
				Ui::ExtTyped(type, std::move(e.text), e.vk, e.mods);
			}
			const bool want = g_open && g_steps.empty() && !menu && !g_noWorld.load() && Ui::ExtCaptureWanted();
			if (want != TextIn::Active()) Ui::ExtCaptureChanged(TextIn::Enable(want));
		}
		// open key (Settings app; default F7) toggles the phone; F8 also puts it away
		if (KeyEdge(Ui::OpenKeyVk(Ui::GetSettings().openKey), g_openKeyDown) && g_steps.empty() && !menu) {
			TogglePhone();
		}
		if (KeyEdge(kBindings[1].vkey, g_down[1]) && g_open && !menu) {
			Perform(kBindings[1]);
		}

		// controller: the chosen gesture toggles the phone; D-pad / A / B navigate while it is out
		Gamepad::Update();
		{
			static auto nextPadLog = std::chrono::steady_clock::now();
			if (g_open && std::chrono::steady_clock::now() >= nextPadLog) {
				nextPadLog = std::chrono::steady_clock::now() + std::chrono::seconds(10);
				REX::INFO("pad: {}", Gamepad::DebugLine());
			}
		}
		// button prompts follow the device in use: any pad button or stick -> A / B; any key or mouse button -> keys
		if (Gamepad::Active()) {
			Ui::SetPadPrompts(true);
		} else if (KeyboardUsed()) {
			Ui::SetPadPrompts(false);
		}
		// the gesture only takes the phone out; with the pad, B puts it away (on the home screen). Holding D-pad down to
		// scroll must not close it.
		// The D-pad opens the game's quick menu (FavoritesMenu) on its own: a gesture held through it still counts, the
		// quick menu is closed and the phone comes out once it is gone.
		static std::chrono::steady_clock::time_point padOpenAt{};
		if (Gamepad::OpenGesture(Gamepad::Open(Ui::GetSettings().padOpen)) && g_steps.empty() && !g_open && !GameMenuOpen(true)) {
			if (menu) {
				static const RE::BSFixedString kFavorites{ "FavoritesMenu" };
				if (auto* q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(kFavorites, RE::UI_MESSAGE_TYPE::kHide);
				padOpenAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
				REX::INFO("input: pad gesture over the quick menu: closed it, phone next");
			} else {
				TogglePhone();
			}
			g_padNavHold = true;  // the gesture's buttons are still down: no navigation until they are released
		}
		if (padOpenAt != std::chrono::steady_clock::time_point{} && std::chrono::steady_clock::now() >= padOpenAt) {
			if (!menu) {
				padOpenAt = {};
				if (!g_open && g_steps.empty()) TogglePhone();
			} else if (std::chrono::steady_clock::now() >= padOpenAt + std::chrono::seconds(2)) {
				padOpenAt = {};  // the quick menu stayed: give up
				REX::INFO("input: quick menu still open, phone not taken out");
			}
		}
		if (menu) {
			g_padNavHold = true;  // buttons pressed in the menu (B closes it) do nothing on the phone until released
		} else if (g_padNavHold && Gamepad::Any() == 0) {
			g_padNavHold = false;
		}

		MouseTick(menu);

		// phone navigation: arrows, Enter, Backspace by default (unbound in the game by default); PhoneTest_keys.ini
		if (g_open && g_steps.empty()) {
			constexpr Ui::Key keys[] = { Ui::Key::kUp, Ui::Key::kDown, Ui::Key::kLeft, Ui::Key::kRight, Ui::Key::kEnter, Ui::Key::kBack };
			for (std::size_t i = 0; i < std::size(keys); ++i) {
				if (KeyEdge(g_navVk[i], g_navDown[i]) && !menu && !TextIn::Active()) {  // typing: the keys are the app's
					Ui::SetPadPrompts(false);
					Ui::SetMousePrompts(false);
					Navigate(keys[i]);
				}
			}
			// Back held: the open app's first page (once per press)
			{
				static std::chrono::steady_clock::time_point since{};
				static bool                                  done = false;
				if (!(GetAsyncKeyState(g_navVk[5]) & 0x8000) || menu || TextIn::Active()) {
					since = {};
					done = menu;  // held through the menu: not a new press
				} else if (since == std::chrono::steady_clock::time_point{}) {
					since = std::chrono::steady_clock::now();
				} else if (!done && std::chrono::steady_clock::now() - since >= std::chrono::duration<float>(kBackHoldSeconds)) {
					done = true;
					Navigate(Ui::Key::kBackHold);
				}
			}
			if (!g_padNavHold) {
				constexpr std::pair<std::uint32_t, Ui::Key> padNav[] = {
					{ Gamepad::kUp, Ui::Key::kUp }, { Gamepad::kDown, Ui::Key::kDown }, { Gamepad::kLeft, Ui::Key::kLeft },
					{ Gamepad::kRight, Ui::Key::kRight },
				};
				for (const auto& [button, key] : padNav) {
					if (Gamepad::Repeat(button)) {
						Ui::SetPadPrompts(true);
						Navigate(key);
					}
				}
				if (Gamepad::Pressed(Gamepad::kA)) {
					Ui::SetPadPrompts(true);
					Navigate(Ui::Key::kEnter);
				}
				if (Gamepad::Pressed(Gamepad::kB)) {
					Ui::SetPadPrompts(true);
					if (Ui::AtHome()) {
						TogglePhone();  // B on the home screen puts the phone away
					} else {
						Navigate(Ui::Key::kBack);
					}
				}
				// B held: the open app's first page (once per press)
				static bool padHoldDone = false;
				if (!Gamepad::Down(Gamepad::kB)) {
					padHoldDone = false;
				} else if (!padHoldDone && Gamepad::HeldFor(Gamepad::kB) >= kBackHoldSeconds) {
					padHoldDone = true;
					Navigate(Ui::Key::kBackHold);
				}
			}
		} else {
			for (auto& d : g_navDown) {
				d = false;
			}
		}
		const bool cycle = (GetAsyncKeyState(kCycleKey) & 0x8000) != 0;
		if (cycle && !g_cycleDown && g_devKeys) {
			CycleModel();
		}
		g_cycleDown = cycle;

		if (g_refreshCheck.time_since_epoch().count() && std::chrono::steady_clock::now() >= g_refreshCheck) {
			g_refreshCheck = {};
			Quests::LogBoards("after refresh");
		}

		// the game's quick menu (FavoritesMenu, the D-pad wheel) must not come up over the phone: close it
		if (g_open) {
			static auto next = std::chrono::steady_clock::now();
			if (std::chrono::steady_clock::now() >= next) {
				next = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
				static const RE::BSFixedString kFavorites{ "FavoritesMenu" };
				auto*                          ui = RE::UI::GetSingleton();
				if (ui && ui->IsMenuOpen(kFavorites)) {
					if (auto* q = RE::UIMessageQueue::GetSingleton()) q->AddMessage(kFavorites, RE::UI_MESSAGE_TYPE::kHide);
					REX::INFO("input: FavoritesMenu opened over the phone, closed");
				}
			}
		}

		// third person (TogglePhone): open once the view is 1st person and has settled; back to 3rd person after a close
		{
			using tp = std::chrono::steady_clock::time_point;
			const auto now = std::chrono::steady_clock::now();
			auto*      cam = RE::PlayerCamera::GetSingleton();
			if (g_viewWaitUntil != tp{}) {
				if (g_viewReached == tp{} && cam && cam->IsInFirstPerson()) g_viewReached = now;
				if (g_viewReached != tp{} && now - g_viewReached >= kViewSettle) {
					g_viewWaitUntil = {};
					g_viewReached = {};
					if (!g_open && !menu) TogglePhone();
				} else if (now >= g_viewWaitUntil) {
					REX::INFO("phone: no first person view after 2 s, not opening");
					g_viewWaitUntil = {};
					g_viewReached = {};
					g_restoreThird = false;
				}
			}
			static bool wasOpen = false;
			if (g_open && !wasOpen) {
				g_viewRestoreAt = {};  // open again (or the preload's second open): stay in 1st person
			} else if (!g_open && wasOpen && g_restoreThird) {
				g_viewRestoreAt = now + kViewRestoreDelay;
			}
			wasOpen = g_open;
			// the phone did not come out after the switch (a menu at that moment, crouching, a failed open): go back to
			// 3rd person anyway, instead of keeping the flag for some later 1st-person session
			if (g_restoreThird && g_viewWaitUntil == tp{} && g_viewRestoreAt == tp{} && !g_open && g_steps.empty() && !g_holstering) {
				g_viewRestoreAt = now + kViewRestoreDelay;
			}
			if (g_viewRestoreAt != tp{} && now >= g_viewRestoreAt && !g_open && g_steps.empty() && !g_holstering && !menu) {
				g_viewRestoreAt = {};
				g_restoreThird = false;
				if (cam && cam->IsInFirstPerson()) {
					REX::INFO("phone: back to third person");
					cam->ForceThirdPerson();
				}
			}
		}

		// holstering for the phone: open 0.25 s after the weapon is away (the hands are free by then). Still out after
		// 2 s: no open (a phone raised over a drawn weapon sits in the wrong place); the player is told to put it away.
		if (g_holstering) {
			static bool away = false;
			const auto  now = std::chrono::steady_clock::now();
			const int   state = Stats::WeaponState();
			if (state == 0 && !away) {
				away = true;
				g_holsterUntil = now + std::chrono::milliseconds(250);
			}
			if (now >= g_holsterUntil) {
				const bool open = away;
				away = false;
				g_holstering = false;
				if (open) {
					TogglePhone(true);
				} else {
					REX::INFO("phone: weapon still out (state {}) after 2 s, open cancelled", state);
					Stats::HudNotify(Tr("请先收起武器"));
				}
			}
		}

		if (!g_steps.empty() && std::chrono::steady_clock::now() >= g_steps.front().at) {
			const auto b = g_steps.front().binding;
			g_steps.pop_front();
			if (b == kStepPhotoMode) {
				OpenPhotoMode();
			} else if (b == kStepAcceptMission) {
				if (Quests::AcceptMission(g_acceptQuest)) {
					g_acceptWatch = g_acceptQuest;
					g_acceptUntil = std::chrono::steady_clock::now() + std::chrono::minutes(3);
				}
			} else if (b == kStepUnlock) {
				if (!g_open) {
					if (ClearMovementLocks()) {
						REX::INFO("phone: movement locks cleared");
					} else if (auto* cam = RE::PlayerCamera::GetSingleton(); cam && cam->IsInFirstPerson()) {
						REX::INFO("phone: no movement lock set; switching the view to reset the 1st-person graph");
						const auto now = std::chrono::steady_clock::now();
						g_steps.push_front({ now + std::chrono::milliseconds(500), kStepViewFirst });
						g_steps.push_front({ now, kStepViewThird });
					}
				}
			} else if (b == kStepRecoverClose) {
				if (!g_open && g_recoverTries > 0) {
					Perform(kBindings[1]);
				}
			} else if (b == kStepViewThird || b == kStepViewFirst) {
				if (auto* cam = RE::PlayerCamera::GetSingleton(); cam && !g_open) {
					if (b == kStepViewThird && cam->IsInFirstPerson()) {
						cam->ForceThirdPerson();
					} else if (b == kStepViewFirst && cam->IsInThirdPerson()) {
						cam->ForceFirstPerson();
					}
				}
			} else {
				Perform(kBindings[b]);
			}
		}

		// Camera page: the phone takes its camera pose, the HUD is hidden and the viewfinder crops the main frame
		// (the second render view, ViewProbe::Tick, is off: it drew characters and ships only partly)
		{
			int        cw = 0, ch = 0;
			const bool cameraPage = g_open && Ui::CameraTarget(cw, ch);
			CameraHoldTick(g_open, cameraPage);
			Tuner::Tick(g_open, g_devKeys, cameraPage);
			CameraPageTick(cameraPage);
		}

		// battery: drain once a second (the screen with the shown app, music); warnings at 20 % and 5 %
		static auto nextBattery = std::chrono::steady_clock::now();
		static auto lastBattery = std::chrono::steady_clock::now();
		if (std::chrono::steady_clock::now() >= nextBattery) {
			const auto now = std::chrono::steady_clock::now();
			nextBattery = now + std::chrono::seconds(1);
			const double secs = std::min(5.0, std::chrono::duration<double>(now - lastBattery).count());
			lastBattery = now;
			// a fade left behind (the phone dropped by a load while charging): bring the picture back
			if (g_charging && !g_open) {
				g_charging = false;
				Stats::FadeGame(false);
			}
			if (const auto dir = Stats::CharacterDir(); !dir.empty() && dir != Battery::Dir()) {
				Battery::Open(dir);
				REX::INFO("battery: character battery opened at {:.1f}%", Battery::Level());
			}
			const int      mode = Ui::GetSettings().battery;
			Battery::Load  load;
			load.screenOn = g_open && !g_charging;
			if (load.screenOn) {  // the shown app's own drain (every app has one, see Ui's kApps)
				float drain = 0;
				Ui::ShownApp(load.app, drain);
				load.appDrain = drain;
			}
			load.music = Music::Get().playing;
			load.brightness = Ui::GetSettings().brightness;
			// the level last shown (the standby drain in the clock poll below also lowers it)
			static int before = 100;
			Battery::Drain(secs, load, mode);
			const int pct = mode == Battery::kOff ? 100 : Battery::Percent();
			if (pct < before) {
				if (pct == 0) {
					REX::INFO("battery: empty");
					if (Music::Get().playing) Music::Toggle();  // the music stops with the phone
				}
			}
			before = pct;
			Ui::SetBattery(pct, g_open && Stats::CanCharge());
			if (g_open) {
				const auto& u = Battery::UsageSinceFull();
				Ui::SetBatteryUsage(std::vector<std::pair<std::string, double>>(u.used.begin(), u.used.end()), u.screenSeconds, mode == Battery::kOff);
			}
			static int saveTick = 0;
			if (++saveTick % 30 == 0) Battery::Save();
		}

		// photo "GPS": keep the current location for photo tags; tag photo mode photos as they appear
		static auto nextGeo = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		if (std::chrono::steady_clock::now() >= nextGeo) {
			nextGeo = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			const auto here = Stats::CurrentGeo();
			Gallery::SetCurrentGeo(here);
			// external apps (StarPhoneAPI Query / StoreGet): game data and the save folders, only while any app is
			// registered
			static int extTick = 0;
			if (Ui::ExtCount() > 0 && (g_open || ++extTick % 10 == 0)) {  // every second while the phone is out
				auto data = Stats::WebVars();
				char buf[64];
				data["gps"] = here.gps ? "1" : "0";
				std::snprintf(buf, sizeof(buf), "%.5f", here.lat);
				data["lat"] = here.gps ? buf : "";
				std::snprintf(buf, sizeof(buf), "%.5f", here.lon);
				data["lon"] = here.gps ? buf : "";
				std::snprintf(buf, sizeof(buf), "%.4f", Stats::NetHours());
				data["game_hours"] = buf;
				{  // the in-game calendar: "2330-01-01" and "14:30"
					const auto& now = Svc::Time::Get();
					std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u", now.year, now.month + 1, now.day);
					data["game_ymd"] = buf;
					char clock[16];
					Svc::Time::Clock(clock);
					data["game_time"] = clock;
				}
				std::snprintf(buf, sizeof(buf), "%08X", Stats::CurrentLocationId());
				data["location_id"] = buf;
				data["sneaking"] = Stats::IsSneaking() ? "1" : "0";
				data["weapon_drawn"] = Stats::WeaponState() == 3 ? "1" : "0";
				if (Ui::GetSettings().musicSource == 1) {  // the Music app plays the system's media (Spotify, ...)
					const auto m = Media::Get();
					data["music_title"] = m.title.empty() ? "" : m.artist.empty() ? m.title : m.title + " - " + m.artist;
					data["music_playing"] = m.playing ? "1" : "0";
				} else {
					const auto music = Music::Get();
					data["music_title"] = music.index >= 0 && music.index < int(music.titles.size()) ? music.titles[std::size_t(music.index)] : "";
					data["music_playing"] = music.playing ? "1" : "0";
				}
				const float alt = Stats::PlayerAltitude();
				std::snprintf(buf, sizeof(buf), "%.0f", alt);
				data["altitude"] = std::isfinite(alt) ? buf : "";
				float celsius = NAN, atm = NAN, g = NAN;
				const bool onPlanet = Stats::PlanetWeather(celsius, atm, g);
				auto       num = [&](float a_v, const char* a_fmt) {
                    if (!onPlanet || !std::isfinite(a_v)) return std::string{};
                    std::snprintf(buf, sizeof(buf), a_fmt, a_v);
                    return std::string(buf);
				};
				data["temperature"] = num(celsius, "%.0f");
				data["pressure"] = num(atm, "%.2f");
				data["gravity"] = num(g, "%.2f");
				Ui::ExtSetGameData(std::move(data));
				const auto chr = Stats::CharacterDir();
				Ui::ExtSetDataDirs(std::filesystem::path("Data\\SFSE\\Plugins\\PhoneTest\\appdata").wstring(),
					chr.empty() ? std::wstring{} : (chr / "apps").wstring());
			}
			static int geoTick = 0;
			if (++geoTick % 2 == 0) {
				for (const auto& [path, geo] : Gallery::PollNewPhotoModePhotos()) {
					const auto place = Gallery::PlaceTitle(geo);
					REX::INFO("gallery: photo mode photo tagged '{}' gps {} {} {}", place, geo.gps, geo.lat, geo.lon);
				ExtData::PhotoTaken("photo_mode");
					Stats::HudNotify(place.empty() ? Tr("照片已保存（位置未知）") : Tr("照片已记录位置：") + place);
				}
			}
		}

		// Music app: lower the music while the player is in a conversation (DialogueMenu open), 4 checks a second.
		// UI::IsMenuOpen = ID 130475 (UI*, BSFixedString*), UI singleton ID 937580.
		static auto nextDuck = std::chrono::steady_clock::now();
		if (std::chrono::steady_clock::now() >= nextDuck) {
			nextDuck = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
			static const RE::BSFixedString kDialogueMenu{ "DialogueMenu" };
			auto*                          ui = RE::UI::GetSingleton();
			const bool                     talking = ui && ui->IsMenuOpen(kDialogueMenu);
			static bool                    wasTalking = false;
			if (talking != wasTalking) {
				wasTalking = talking;
				if (talking) Stats::MeetTalker();  // Crewline: the person talked to is now someone the player knows
				if (talking) Call::Stop();  // someone in front of the player comes before the phone
			}
			const bool  duck = talking || Call::Active();  // or on the phone
			static bool wasDuck = false;
			if (duck != wasDuck) {
				wasDuck = duck;
				Music::SetDuck(duck ? kMusicDuck : 1.0f);
				REX::INFO("music: dialogue {} -> volume x{}", duck ? "started" : "ended", duck ? kMusicDuck : 1.0f);
			}
		}

		// in-game calendar (home screen, calendar app, message time stamps), twice a second; also while the phone
		// is put away, so messages get the right time
		static auto   nextTime = std::chrono::steady_clock::now();
		static double gameHours = -1;  // game time at the last message poll, in hours
		if (std::chrono::steady_clock::now() >= nextTime) {
			nextTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
			if (auto* cal = RE::Calendar::GetSingleton()) {
				Ui::SetGameTime(cal->GetYear(), cal->GetMonth(), cal->GetDay(), cal->GetHour());
			}
		}

		// Messages app: objective changes and level-ups, once a second
		static auto nextPoll = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		// Not in the main menu or a loading screen: no game is running there, and the main menu can reload every form
		// (Creations / load order changes; a Nexus user crashed there with the quest scan holding freed forms).
		static const RE::BSFixedString kMainMenu{ "MainMenu" }, kLoadingMenu{ "LoadingMenu" };
		auto*      pollUi = RE::UI::GetSingleton();
		const bool noGame = !pollUi || pollUi->IsMenuOpen(kMainMenu) || pollUi->IsMenuOpen(kLoadingMenu);
		static bool wasNoGame = false;
		if (noGame && !wasNoGame) {
			Quests::Reset();  // scan again once a game runs: the forms may have been rebuilt meanwhile
			if (const auto v = Call::Get(); !g_caller.dial.empty() && v.id == g_caller.formID && v.phase == Call::Phase::kIncoming) {
				Stats::DialRing(g_caller.dial);  // still ringing at a loading screen: a quest's call rings again after it
			}
			Call::Stop();
			g_caller = {};
			HudCard::Hide();
		}
		wasNoGame = noGame;
		if (noGame) {
			nextPoll = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			gameHours = -1;  // the first poll in the game records the state without messages
		}
		if (std::chrono::steady_clock::now() >= nextPoll) {
			nextPoll = std::chrono::steady_clock::now() + std::chrono::seconds(1);
			double hours = gameHours;
			if (auto* cal = RE::Calendar::GetSingleton()) {
				hours = ((double(cal->GetYear()) * 12 + cal->GetMonth()) * 31 + cal->GetDay()) * 24 + cal->GetHour();
			}
			// a save load (or fast travel, sleep) moves the game clock: record the new state without messages
			const bool silent = gameHours < 0 || hours < gameHours || hours - gameHours > 2.0;
			const bool clockJump = gameHours >= 0 && silent;  // not a loading screen alone (a door shows one too)
			const double gameHoursWas = gameHours;
			if (silent && gameHours >= 0 && g_open) {
				// a save load (the clock jumped) drops the phone from the hands: drop our open state and give the
				// controls back, else the blocked controls would outlive the phone
				REX::INFO("phone: game clock jumped while the phone was out (load?); reset to closed");
				g_open = false;
				Screen::SetActive(false);
				Camera::SetActive(false);
				BlockGameInput(false);
				// a save made with the phone out puts the slate back in the hands, dead (we think it is away): put it
				// away once the loaded game runs (refused, and harmless, when the hands are empty; the first try 1.5 s after
				// was refused in game while the load settled, so up to 5 tries 1.5 s apart)
				BlockGameInput(false, true);
				g_recoverTries = 5;
				RecoverClose(std::chrono::milliseconds(1500));
			}
			// battery standby drain over game time as it runs (about 20 game seconds a real second); a jump (sleep,
			// waiting, fast travel, a load) costs nothing
			if (gameHours >= 0 && hours > gameHours && hours - gameHours < 0.05) Battery::Standby(hours - gameHours, Ui::GetSettings().battery);
			gameHours = hours;
			Stats::BankTick(silent);  // SolNet bank ledger
			Stats::FeedTick(silent);  // Crewline
			Stats::MarketTick();      // second-hand market sales
			Stats::DialTick();        // dial pad: chapters heard, parcels for the ship
			// StarSpot: the shop the player is in. Silent on a clock jump only: walking through a door into a shop's own
			// cell shows a loading screen and is an arrival; a save load is Shops::Forget's
			Shops::Tick(g_open, clockJump, gameHoursWas < 0);
			if (g_acceptWatch) {
				if (Quests::HasShownObjective(g_acceptWatch)) {
					// the player confirmed: track it like the board does, so its target shows on the HUD and the map
					Quests::SetTracked(g_acceptWatch, true);
					Stats::FeedEvent("mission", Quests::Name(g_acceptWatch), "");
					REX::INFO("missions: {:08X} accepted remotely, now tracked", g_acceptWatch);
					g_acceptWatch = 0;
				} else if (std::chrono::steady_clock::now() > g_acceptUntil) {
					REX::INFO("missions: {:08X} was not accepted (declined?)", g_acceptWatch);
					g_acceptWatch = 0;
				}
			}
			// a loaded game sets some objectives a few seconds after it runs (radiant quests such as the Terran
			// incursions pick a new target on every load): those are not news either
			static auto loadQuietUntil = std::chrono::steady_clock::time_point{};
			if (g_loadQuiet.exchange(false)) loadQuietUntil = std::chrono::steady_clock::now() + std::chrono::seconds(15);
			const bool questQuiet = silent || std::chrono::steady_clock::now() < loadQuietUntil;
			CompanionCalls(questQuiet);
			bool       buzz = false;
			for (auto& ch : Quests::PollChanges(questQuiet)) {
				REX::INFO("message: {} | {}", ch.title, ch.text);
				if (ch.kind) Stats::FeedEvent(ch.kind == 1 ? "quest_new" : ch.kind == 2 ? "quest_done" : "quest_fail", ch.quest.empty() ? ch.title : ch.quest, ch.goal);
				ExtData::QuestChange(ch.kind, ch.quest.empty() ? ch.title : ch.quest, ch.goal);
				const auto st = Ui::GetSettings();  // Messages' options: which changes become messages
				if (ch.kind == 1 ? !st.msgObjective : !st.msgQuestDone) continue;
				Ui::PushMessage(std::move(ch.title), std::move(ch.text));
				buzz = true;
			}
			static int lastLevel = 0;
			const int  level = Stats::PlayerLevel();
			// a level reached again after loading an older save was announced already: once per level
			if (!silent && lastLevel > 0 && level == lastLevel + 1 && !Net::HasMail("level", std::to_string(level))) {
				Stats::FeedEvent("level", std::to_string(level), "");
				ExtData::LevelUp(level);
				if (Ui::GetSettings().msgLevel) {
					Ui::PushMessage(Tr("角色"), Tr("升级到 ") + std::to_string(level) + Tr(" 级"));
					buzz = true;
				}
			}
			if (buzz) {
				Buzz(0.25f, 0.45f, 0.3f);  // new message (the game plays its own quest / level sounds)
			}
			lastLevel = level;
		}
	}

	// ConstellationOS data feeds (os/events.h): what each page shows, loaded on the game thread while it is on
	// screen; the return value is the delay until the next refresh (ms)
	void InstallProviders()
	{
		// StarSpot: the player's review, the new reviews seen (apps/reviews.cpp)
		OS::Handle("starspot:", [](const std::string& a_cmd) { Shops::Command(a_cmd); });
		// Charge app: fade the whole game to black; the next key fills the battery and puts the phone away
		OS::Handle("charge:start", [](const std::string&) {
			g_charging = true;
			Stats::FadeGame(true);
			Buzz(0.2f, 0.0f, 0.1f);
			REX::INFO("battery: charging at {:.1f}%", Battery::Level());
		});
		OS::Handle("charge:finish", [](const std::string&) {
			g_charging = false;
			Battery::Fill();
			Battery::Save();
			Ui::SetBattery(100, true);
			Stats::FadeGame(false);
			Stats::HudNotify(Tr("手机已充满"));
			// put the phone away once the picture is back
			g_steps.push_back({ std::chrono::steady_clock::now() + std::chrono::milliseconds(1100), 1 });
			REX::INFO("battery: full");
		});
		OS::Handle("phone:away", [](const std::string&) { TogglePhone(); });  // empty battery: Back
		// external apps (StarPhoneAPI Sound / Vibrate), with the player's Settings
		OS::Handle("ext:sound:", [](const std::string& a_cmd) {
			if (!Ui::GetSettings().sound) return;
			const auto name = a_cmd.substr(10);
			if (name == "move") Stats::PlayUiSound("UIMenuGeneralFocus");
			else if (name == "ok") Stats::PlayUiSound("UIMenuGeneralOK");
			else if (name == "back") Stats::PlayUiSound("UIMenuGeneralCancel");
			else Stats::PlayUiSound(name.c_str());
		});
		OS::Handle("ext:wav:", [](const std::string& a_cmd) {  // StarPhoneAPI PlayFile, with the key sounds setting
			if (Ui::GetSettings().sound) Wav::Play(a_cmd.substr(8));
		});
		OS::Handle("ext:rumble:", [](const std::string& a_cmd) {
			float strength = 0, seconds = 0;
			if (std::sscanf(a_cmd.c_str() + 11, "%f:%f", &strength, &seconds) == 2) Buzz(strength, strength, seconds);
		});
		// Camera app: the shutter (the photo comes from the same source as the viewfinder: the second view once it
		// renders), and photo mode (put the phone away, then open photo mode once the hand is down)
		OS::Handle("camera:shoot", [](const std::string&) {
			Camera::RequestPhoto();
			Buzz(0.6f, 0.0f, 0.08f);  // shutter click
			Stats::FeedEvent("photo", "", "");
			ExtData::PhotoTaken("phone");
		});
		OS::Handle("camera:photomode", [](const std::string&) {
			Perform(kBindings[1]);
			g_steps.push_back({ std::chrono::steady_clock::now() + std::chrono::milliseconds(1500), kStepPhotoMode });
		});
		// Quests app: track / untrack ("track:<form ID>:<0|1>"), then show the new state at once
		OS::Handle("track:", [](const std::string& a_cmd) {
			const auto id = std::uint32_t(std::strtoul(a_cmd.c_str() + 6, nullptr, 16));
			if (!id) return;
			Quests::SetTracked(id, a_cmd.back() == '1');
			Ui::SetQuests(Quests::CollectActive(200));
		});
		// Contacts app: talk to them on the phone (call.h)
		OS::Handle("call:", [](const std::string& a_cmd) {
			const auto id = std::uint32_t(std::strtoul(a_cmd.c_str() + 5, nullptr, 16));
			if (!Stats::StartCall(id)) Ui::SetCallResult(Tr("无法接通"));
		});
		// or a number of the dial pad ("dial:<key>", dial.h)
		OS::Handle("dial:", [](const std::string& a_cmd) {
			if (!Stats::DialCall(a_cmd.substr(5))) Ui::SetCallResult(Tr("无法接通"));
		});
		// or bring the crew member to the player
		OS::Handle("summon:", [](const std::string& a_cmd) {
			const auto id = std::uint32_t(std::strtoul(a_cmd.c_str() + 7, nullptr, 16));
			if (id && Stats::Summon(id)) {
				Ui::SetCallResult(Tr("“收到，马上到。”"));
				Buzz(0.3f, 0.3f, 0.2f);
			}
		});
		// Dice app: the balance while it is on screen, and one round settled at the throw
		// ("dice:bet:<d1><d2><d3>:<zone>=<credits>,..."): the payout is worked out again here from the rules
		OS::Provide("dice:credits", [](const std::string&) {
			Apps::DiceSetCredits(Stats::PlayerCredits());
			return 500;
		});
		OS::Handle("dice:bet:", [](const std::string& a_cmd) {
			DiceRules::Dice dice{};
			DiceRules::Bets bets{};
			bool            ok = a_cmd.size() >= 13 && a_cmd[12] == ':';
			for (int i = 0; ok && i < 3; ++i) dice[std::size_t(i)] = a_cmd[std::size_t(9 + i)] - '0';
			ok = ok && DiceRules::Valid(dice);
			for (std::size_t at = 13; ok && at < a_cmd.size();) {
				char*      end = nullptr;
				const long zone = std::strtol(a_cmd.c_str() + at, &end, 10);
				if (*end != '=' || zone < 0 || zone >= DiceRules::kZoneCount) ok = false;
				const long amount = ok ? std::strtol(end + 1, &end, 10) : 0;
				if (amount <= 0 || amount > DiceRules::kRoundCap || (*end != ',' && *end)) ok = false;
				if (ok) bets[std::size_t(zone)] += int(amount);
				at = std::size_t(end - a_cmd.c_str()) + (*end ? 1 : 0);
			}
			const long long stake = DiceRules::Stake(bets);
			if (!ok || stake <= 0 || stake > DiceRules::kRoundCap || !Stats::DiceBet(stake, DiceRules::Back(bets, dice))) {
				REX::INFO("dice: round refused '{}'", a_cmd);
				Apps::DiceRefused();
				return;
			}
			Buzz(0.25f, 0.15f, 0.12f);  // the dice leave her hand
		});
		// StarSpot: the shop the player is in (also pushed by the once-a-second poll), a merchant's credits, quest checks
		OS::Provide("shops:near", [](const std::string&) {
			Apps::ReviewsSetNear(Shops::Here(), Shops::Near());
			return 1000;
		});
		OS::Provide("shops:credits:", [](const std::string& a_topic) {
			const int shop = std::atoi(a_topic.c_str() + 14);
			Apps::ReviewsSetCredits(shop, Shops::Credits(shop));
			return 2000;
		});
		OS::Provide("shops:conds", [](const std::string&) {
			Apps::ReviewsSetConds(Shops::Conditions());
			return 3000;
		});
		OS::Provide("quests", [](const std::string&) {
			auto list = Quests::CollectActive(200);
			REX::INFO("quests: {} active with displayed objectives", list.size());
			Ui::SetQuests(std::move(list));
			return 2000;
		});
		OS::Provide("info:", [](const std::string& a_topic) {
			const auto page = a_topic.substr(5);
			if (page == "mail") {  // SolNet's home widget: unread mails and the newest one
				const double hours = Stats::NetHours();
				const auto   m = Net::LatestMail(hours);
				Ui::SetInfo(Ui::Info::kMail, { { "unread", std::to_string(Net::UnreadMail(hours)) }, { "subject", m.subject }, { "from", m.from },
					{ "date", m.date }, { "read", m.read ? "1" : "0" } });
				return 2000;
			}
			if (page == "card") {  // Profile's home widget: where, the planet's temperature and gravity, credits
				const auto geo = Stats::CurrentGeo();
				float      celsius = NAN, atm = NAN, g = NAN;
				const bool onPlanet = Stats::PlanetWeather(celsius, atm, g);
				char       buf[64] = "";
				std::string weather;
				if (onPlanet && std::isfinite(celsius)) std::snprintf(buf, sizeof(buf), "%.0f °C", celsius), weather = buf;
				if (onPlanet && std::isfinite(g)) std::snprintf(buf, sizeof(buf), "%.2f g", g), weather += (weather.empty() ? "" : " · ") + std::string(buf);
				const long long credits = Stats::PlayerCredits();
				std::string     cr;
				if (credits >= 0) {
					cr = std::to_string(credits);
					for (int i = int(cr.size()) - 3; i > 0; i -= 3) cr.insert(std::size_t(i), ",");
				}
				std::vector<Ui::InfoRow> rows;
				rows.push_back({ "place", !geo.place.empty() ? geo.place : !geo.planet.empty() ? geo.planet : geo.system });
				rows.push_back({ "where", !geo.place.empty() && !geo.planet.empty() && geo.place != geo.planet ? geo.planet : geo.system });
				rows.push_back({ "weather", weather });
				rows.push_back({ "credits", cr });
				Ui::SetInfo(Ui::Info::kCard, std::move(rows));
				return 2000;
			}
			if (page == "character") Ui::SetInfo(Ui::Info::kCharacter, Stats::Character());
			else if (page == "ship") Ui::SetInfo(Ui::Info::kShip, Stats::Ship());
			else if (page == "map") Ui::SetInfo(Ui::Info::kMap, Stats::Location());
			else if (page == "outposts") Ui::SetInfo(Ui::Info::kOutposts, Stats::Outposts());
			return 1000;
		});
		OS::Provide("contacts", [](const std::string&) {
			Ui::SetContacts(Stats::Contacts());
			return 2000;
		});
		OS::Provide("dialpad", [](const std::string&) {
			Ui::SetDial(Stats::DialStates());
			return 2000;
		});
		OS::Provide("radar:", [](const std::string& a_topic) {
			Ui::SetRadar(Stats::Radar(float(std::atoi(a_topic.c_str() + 6))));
			return 250;
		});
		// SolNet signal (also the status bar) and page variables while the phone is out
		OS::Provide("signal", [](const std::string&) {
			const auto sig = Stats::NetSignal();
			static int lastBars = -1;
			if (sig.bars != lastBars) {
				lastBars = sig.bars;
				REX::INFO("web: signal {} ({})", sig.bars, sig.source);
			}
			Ui::SetSignal(sig.bars, sig.source);
			Ui::SetWebVars(Stats::WebVars());
			return 1000;
		});
		// SolNet live pages, each on its own schedule
		OS::Provide("@", [](const std::string& id) {
			// quest scans every 5 s; an order page keeps its pay token for a while; payments and accepts run once
			const bool slow = id == "@ssnn" || id.rfind("@ssnnlist:", 0) == 0 || id == "@boards" || id == "@social" || id.rfind("@ssnn:", 0) == 0 ||
			                  id.rfind("@missions:", 0) == 0 || id.rfind("@mission:", 0) == 0 || id.rfind("@friend:", 0) == 0 || id.rfind("@post:", 0) == 0 ||
			                  id == "@forum" || id.rfind("@board:", 0) == 0 || id.rfind("@thread:", 0) == 0 || id.rfind("@mail", 0) == 0 ||
			                  id.rfind("@search:", 0) == 0 || id == "@trending" || id == "@bounty" || id == "@homes";
			const bool once = id.rfind("@pay:", 0) == 0 || id.rfind("@reply:", 0) == 0 || id.rfind("@maildelok:", 0) == 0 || id.rfind("@accept:", 0) == 0 || id.rfind("@refresh:", 0) == 0 ||
			                  id.rfind("@list:", 0) == 0 || id.rfind("@unlist:", 0) == 0 || id.rfind("@paybounty:", 0) == 0;
			const bool order = id.rfind("@buy:", 0) == 0 || id.rfind("@sellitem:", 0) == 0 || id == "@bounty" || id == "@sell" || id.rfind("@sell:", 0) == 0;
			Ui::SetWeb(id, LivePage(id));
			return once ? 24 * 3600 * 1000 : order ? 30000 : slow ? 5000 : 1000;
		});
	}

	void OnMessage(SFSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}
		// SFSE for Starfield has no load-game message; press the keys only after a save is loaded.
		if (a_msg->type == SFSE::MessagingInterface::kPostDataLoad) {
			// The screen texture hooks need a D3D12 device's vtables, taken from a throwaway device. Made here, when the
			// game's own device exists, not at plugin load: a device made before the game's could be taken for the game's
			// by DXGI / D3D12 wrappers (OptiScaler frame generation, Luma; a report of the game not starting). The
			// screen texture is made when the phone is first opened, and the view target only after ArmViewTarget, both
			// later than this.
			Screen::Install(kScreenWidth, kScreenHeight, [](const char* a_msg) { REX::INFO("{}", a_msg); });
			Screen::WatchViewTarget(ViewProbe::kTargetWidth, ViewProbe::kTargetHeight);
			if (const auto* tasks = SFSE::GetTaskInterface()) {
				Tuner::Load();
				DetectGameLanguage();
				LoadSettings();
				LoadNavKeys();
				InstallProviders();
				Shops::Init();  // StarSpot: the shops' merchants, cells and chests (forms are loaded now)
				UseDefaultModel();
				tasks->AddPermanentTask([]() { Tick(); });
				if (auto* src = RE::SaveLoadEvent::GetEventSource()) {
					src->RegisterSink(&g_saveLoadSink);
					REX::INFO("saveload: listening for save loads");
				}
				g_ready = true;
				REX::INFO("hotkey task installed (open key {} toggles the phone, F8 puts it away, F11 cycles the model)",
					Ui::OpenKeyName(Ui::GetSettings().openKey));
			} else {
				REX::ERROR("no task interface; hotkeys disabled");
			}
		}
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse, { .trampoline = true, .trampolineSize = 256 });
	REX::INFO("PhoneTest loaded; PerformAction ptr at Starfield.exe+0x{:X}", kPerformActionPtr.offset());
	Ui::Init([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Ui::ExtSetDataDirs(std::filesystem::path("Data\\SFSE\\Plugins\\PhoneTest\\appdata").wstring(), {});  // apps' saved values
	Svc::Settings::SetSaver([](const Svc::Settings::Values&) { SaveSettings(); });  // changes made on the phone
	Ledger::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Feed::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Net::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Ssnn::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Call::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Call::LoadTable("Data\\SFSE\\Plugins\\PhoneTest\\web\\calls.tsv");
	Dial::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Dial::Load("Data\\SFSE\\Plugins\\PhoneTest\\dial");
	Music::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	TextIn::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	Media::SetLog([](const char* a_msg) { REX::INFO("{}", a_msg); });
	SaveState::SetLog([](const std::string& a_msg) { REX::INFO("{}", a_msg); });
	Lang::Init("Data\\SFSE\\Plugins\\PhoneTest\\lang");  // more UI languages (*.tsv); the folder is optional
	Ui::LoadWeb("Data\\SFSE\\Plugins\\PhoneTest\\web");  // extra SolNet sites (*.json); the folder is optional
	Reviews::Load("Data\\SFSE\\Plugins\\PhoneTest\\reviews", [](const char* a_msg) { REX::INFO("{}", a_msg); });  // StarSpot
	Apps::ReviewsLoaded();
	Camera::Install([](const char* a_msg) { REX::INFO("{}", a_msg); });
	HudCard::Install();  // StarSpot's arrival card on the HUD
	Tuner::Install();
	Stats::InstallPhotoModeHook();
	PadHook::Install();
	ScriptApps::Install();
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
