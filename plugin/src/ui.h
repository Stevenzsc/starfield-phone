#pragma once

#include "os/input.h"
#include "os/svc/settings.h"
#include "web.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace OS
{
	class App;
}

// Phone home screen, rendered on the CPU into the screen texture (see screen.cpp).
// Thread use: Set* from the game's task thread, Render from the render thread (internally locked).
namespace Ui
{
	using LogFn = void (*)(const char* a_message);

	// Load the font (a CJK system font) and prepare the renderer. Returns false if no font could be loaded.
	bool Init(LogFn a_log);

	// In-game calendar, shown in the status bar and the big clock. a_month is the game's 0-based month.
	void SetGameTime(std::uint32_t a_year, std::uint32_t a_month, std::uint32_t a_day, float a_hour);

	// How the logical (upright) screen maps onto the texture: rotation in degrees (0/90/180/270), a mirror, and the
	// visible screen's height / width (the UI is drawn at that aspect, then stretched over the whole texture).
	void SetOrientation(int a_rotateDeg, bool a_mirror, float a_aspect);

	// Safe area: fractions of the upright screen hidden by the slate's frame (left, top, right, bottom).
	// The background fills the whole screen; the UI is drawn inside the safe area.
	void SetInsets(float a_left, float a_top, float a_right, float a_bottom);

	// ---- navigation ----
	using Key = OS::Key;
	// what a key press did, for the button sound / rumble
	enum class Feedback
	{
		kNone,    // key not used here
		kMove,    // selection, scroll or value changed
		kOpen,    // a deeper page opened
		kBack,    // back to a shallower page
		kAction,  // Enter did something on this page
	};
	void   Input(Key a_key, Feedback* a_feedback = nullptr);  // from the game's task thread while the phone is open
	void   OnOpen();          // phone taken out: back to the home screen
	bool   Animating();       // a page transition or the banner is moving: write the screen at a higher rate
	bool   AtHome();          // the home screen is shown (controller B there puts the phone away)
	void   SetPadPrompts(bool a_pad);  // button prompts as controller buttons (A / B) instead of keys
	// the mouse cursor on the screen (Settings > Mouse: cursor), from the game's task thread. PointerMove: screen pixels;
	// what comes under it is selected (App::OnPoint). PointerClick: the key a click there means (Enter on what it
	// selected, Enter / Back on a prompt), to send through the usual navigation; false = nothing there.
	void   PointerShow(bool a_on);
	void   PointerMove(float a_dx, float a_dy);
	bool   PointerClick(Key* a_key);
	int    PointerHover();   // the target under the cursor (Kit::Hit id; INT_MIN: none), for the preview
	bool   HomeFlip(int a_dir);
	bool   Wheel(int a_notches);  // the open app scrolls its content itself (a_notches > 0 = up); false: it takes arrows  // the home screen: the previous (-1) / next (1) page; false when not there or no such page
	void   SetMousePrompts(bool a_on);  // the mouse is in use: prompts show its buttons (left, right, wheel)
	bool   WheelSideways();  // the page on screen names only ←→ in its prompts: the wheel is Left / Right there
	// keyboard prompts for remapped navigation keys (PhoneTest_keys.ini): up, down, left, right, enter, back; an empty
	// label keeps the default (arrows, "Enter", Backspace). Set once at load.
	void   SetNavKeyLabels(const std::array<std::string, 6>& a_labels);

	// ---- settings (Settings app; saved in PhoneTest.ini) ----
	using Settings = Svc::Settings::Values;
	Settings    GetSettings();
	void        SetSettings(const Settings& a_settings);
	int         OpenKeyCount();
	int         OpenKeyVk(int a_index);  // Windows virtual-key code
	const char* OpenKeyName(int a_index);

	// ---- Quests app ----
	struct Objective
	{
		std::string text;
		int         state = 1;  // 1 in progress, 2 completed, 3 failed
	};
	struct QuestEntry
	{
		std::string              name;
		std::string              group;       // quest type shown as a section header ("主线", "派系", ...)
		std::vector<std::string> objectives;  // in-progress, displayed objectives
		std::vector<Objective>   details;     // every displayed objective, in quest order (details page)
		std::uint32_t            formID = 0;
		bool                     tracked = false;  // Quest.IsActive: shown in the HUD / compass
	};
	// the quest under the selection on the Quests page (formID 0 if none)
	void SetQuests(std::vector<QuestEntry> a_quests);  // from the game's task thread

	// ---- info apps (Character, Ship, Star map): label / value rows, optional bar, section headers ----
	struct InfoRow
	{
		std::string label;
		std::string value;
		float       fraction = -1.0f;  // 0..1 draws a bar under the row
		bool        header = false;     // section header (label only)
	};
	enum class Info
	{
		kNone,
		kCharacter,
		kShip,
		kMap,
		kOutposts,
		kCard,  // Profile's home widget ("info:card"): rows place, where, weather, credits (label = key)
		kMail,  // SolNet's home widget ("info:mail"): rows unread, subject, from, date, read (label = key)
	};
	void SetInfo(Info a_page, std::vector<InfoRow> a_rows);  // empty = not available
	// the rows of a page and whether they came since it was last asked for (OS lock held)
	const std::vector<InfoRow>& InfoRows(Info a_page, bool* a_fresh = nullptr);

	// ---- Contacts app (crew of the home ship) ----
	struct Contact
	{
		std::string   name;
		std::string   where;            // planet / location, or "附近 12 m"
		std::uint32_t formID = 0;
		float         distance = -1.0f;  // metres when loaded near the player, else -1
		bool          dead = false;
		std::uint32_t npc = 0;        // base NPC form ID
		bool          talk = false;   // the phone knows their conversation (call.h): Enter calls them
		bool          wants = false;  // a companion with something to say in person (the game's own objective)
		bool          reach = true;   // on the player's world or ship: a live call gets through
		bool          far = false;    // in another star system: a call sends a courier (courier.h); where says what is known
		std::string   dial;           // a number of the dial pad instead (dial.h), formID is its Id
	};
	void    SetContacts(std::vector<Contact> a_list);  // from the game's task thread
	void    SetCallResult(std::string a_text);         // line shown on the call screen
	struct DialState  // a number of the dial pad (dial.h) for this character
	{
		std::string key;
		std::string where;           // the world they can be called on, "" = everywhere; far: what is known of it
		bool        called = false;
		bool        news = false;    // called before, and there is more to hear
		bool        reach = true;    // a live call gets through from here
		bool        far = false;     // in another star system, see Contact::far
	};
	void SetDial(std::vector<DialState> a_list);
	std::wstring ContactPhoto(const Contact& a_who);   // their avatar for Images::Get: the photo set in Contacts, else the game's portrait
	void    ShowIncoming(const Contact& a_who);        // the phone is out: Contacts opens on their incoming call

	// ---- Scanner app ----
	struct Blip
	{
		std::string name;
		float       right = 0, forward = 0;  // metres relative to the player's heading
		float       distance = 0;
		int         kind = 0;  // 0 neutral, 1 hostile, 2 crew, 3 dead
	};
	void SetRadar(std::vector<Blip> a_blips);  // nearest first

	// ---- battery (status bar, Charge app) ----
	// a_percent 0..100 (0 = empty: the phone only shows the Charge page); a_canCharge: at an outpost, aboard the home
	// ship or in a player house. From the game's task thread, once a second.
	void SetBattery(int a_percent, bool a_canCharge);
	// what used the battery since the last full charge: (Chinese name, percent points), and the screen-on time;
	// a_drainOff: the battery setting is off (nothing drains)
	void SetBatteryUsage(std::vector<std::pair<std::string, double>> a_uses, double a_screenSeconds, bool a_drainOff);
	// the app on screen, for the battery: its Chinese name and its own drain (App::drain); the home screen is
	// "主屏幕" with no drain of its own
	void ShownApp(std::string& a_name, float& a_drain);

	// ---- Messages app ----
	// add a message (stamped with the current game date / time); shows a banner while the phone is open
	void PushMessage(std::string a_title, std::string a_text);
	void FlashBanner(std::string a_title, std::string a_text);  // the banner only, no message kept
	// the character's message file (UTF-8 path): the newest 100 messages are kept there; loads it when it changes
	void SetMessageFile(const std::string& a_file);
	// show pop-up ad a_ad (index in Web::Ads()) now; the browser shows them by chance on forum pages (UiPreview)
	void ShowAdPopup(int a_ad);
	int  UnreadMessages();

	// ---- SolNet browser (sites: web.h) ----
	void LoadWeb(const char* a_folder);                // built-in sites + a_folder\*.json; call before the phone opens
	void SetSignal(int a_bars, std::string a_source);  // 0..4 bars; a_source = Chinese source text ("飞船中继")
	// live pages ("@news", "@story:0001ABCD", "@here", ...) are asked for as data-feed topics while shown (os/events.h)
	void        SetWeb(const std::string& a_id, std::vector<Web::Block> a_blocks);
	void        SetWebVars(std::map<std::string, std::string> a_vars);  // {name}, {credits}, ...

	// ---- external apps (plugin/include/StarPhoneAPI.h, wrapped by api.cpp) ----
	// tiles after the built-in apps; their pages are SolNet blocks (Web::ParsePage). Any thread unless noted.
	// event types and keys, same values as STARPHONE_EVENT_* / STARPHONE_KEY_*
	constexpr int kExtOpen = 1, kExtClose = 2, kExtLink = 3, kExtKey = 4, kExtLanguage = 5, kExtPhone = 6, kExtText = 7,
	              kExtDialog = 8, kExtTimer = 9, kExtFetch = 10, kExtAction = 11, kExtTopic = 12, kExtMessage = 13,
	              kExtChar = 14, kExtEditKey = 15, kExtCompose = 16, kExtCapture = 17;
	struct ExtEvent
	{
		int         type = 0;
		int         app = -1;
		std::string target;
		int         key = 0;    // kExtKey: 1 up, 2 down, 3 left, 4 right, 5 enter, 6 back
		int         value = 0;  // kExtLanguage: 1 / 2; kExtPhone: 1 out / 0 away; kExtText: 1 entered / 0 cancelled;
		                        // kExtDialog: button 0 / 1, -1 Back
		std::string text;       // kExtText: the text typed; kExtFetch / kExtAction: the answer (JSON or an error);
		                        // kExtTopic: the topic's data (JSON); kExtMessage: what the other app sent
	};
	struct ExtAppDesc
	{
		std::string id, nameZh, nameEn;
		int         icon = 0;      // Segoe Fluent / MDL2 code point, 0 = the name's first character
		float       drain = 0.1f;  // battery drain while shown (App::drain)
		std::string dir;           // folder for relative picture paths (UTF-8)
		bool        localPaths = false;  // may name absolute local paths ("img", PlayFile): native plugins, not scripts
		bool        settings = false;  // listed in Settings > App settings (opens with kExtOpen target "settings")
		std::function<int(const ExtEvent&)> onEvent;  // on the game thread; kExtKey: 1 = used
	};
	struct ExtState
	{
		int  battery = 100, signal = -1, language = 2, shownApp = -1;
		bool canCharge = false, phoneOut = false;
	};
	int  ExtRegister(const ExtAppDesc& a_desc);                // app handle (slot), -1 if refused; same id = update
	bool ExtSetPage(int a_app, const std::string& a_json);     // false: unknown app or bad JSON (logged)
	bool ExtShown(int a_app);                                  // its page is on screen (as of the last ExtPump)
	void ExtNotify(int a_app, std::string a_title, std::string a_text);  // a message; empty title = the app's name
	void ExtSetBadge(int a_app, int a_count);                  // tile badge, 0 hides
	ExtState ExtGetState();
	// game thread, every tick: sends the queued events (open / close / links, language and phone changes) to the
	// apps; a_phoneOut = phone shown
	void ExtPump(bool a_phoneOut);
	// game thread, before Input: offers the key to the external app on screen; true = it used the key (skip Input)
	bool ExtKeyFirst(Key a_key);
	void ExtLog(const char* a_text);  // a line in PhoneTest.log
	// system UI over the app's page (only while it is on screen): -1 if not shown. Results come as kExtText /
	// kExtDialog events with target a_tag. An empty a_button1 = one button.
	int ExtOpenKeyboard(int a_app, std::string a_tag, std::string a_hint, std::string a_text, int a_maxLen);
	int ExtOpenDialog(int a_app, std::string a_tag, std::string a_title, std::string a_text, std::string a_button0, std::string a_button1);
	// kExtTimer events with target a_tag every a_ms (a_repeat) or once; a_ms 0 stops it. They come with the phone away
	// too. -1: unknown app or too many timers.
	int ExtSetTimer(int a_app, std::string a_tag, int a_ms, bool a_repeat);
	// a picture the app drew (RGBA8), shown by "img": "mem:<name>"; empty a_rgba removes it
	int ExtSetImage(int a_app, const std::string& a_name, std::vector<std::uint8_t> a_rgba, int a_w, int a_h);
	// a button sound ("move", "ok", "back", or a game UI sound event name) / controller rumble, if the player has them
	// on in Settings (OS::Send "ext:sound:<name>" / "ext:rumble:<strength>:<seconds>", handled by the game side)
	void ExtSound(int a_app, const std::string& a_name);
	void ExtVibrate(int a_app, float a_strength, float a_seconds);
	// the app's saved values: a_scope 0 = all characters, 1 = the current character (-1 while none is loaded).
	// Set with a_value nullptr removes the key. Get: false if missing.
	int  ExtStoreSet(int a_app, const std::string& a_key, const std::string* a_value, int a_scope);
	bool ExtStoreGet(int a_app, const std::string& a_key, std::string& a_value, int a_scope);
	// game side: where saved values go (global folder; the character's folder, empty while none is loaded)
	void ExtSetDataDirs(std::wstring a_global, std::wstring a_character);
	// the character's saved values were replaced on disk (per-save state): read them again when next asked
	void ExtForgetCharacter();
	// game data for the apps (name, level, credits, system, planet, place, date, ...), set by the game side about once a
	// second while any external app is registered; Query: false for an unknown key
	int  ExtCount();
	void ExtSetGameData(std::map<std::string, std::string> a_data);
	bool ExtQuery(const std::string& a_key, std::string& a_value);
	// Settings > App settings: the apps that have settings (handle, label); open one on its settings page (OS lock held)
	std::vector<std::pair<int, std::string>> ExtSettingsApps();
	void                                     ExtOpenSettings(int a_app);

	// ---- API v1 additions: data on request, actions, topics, app to app (see StarPhoneAPI.h) ----
	// Fetch: slow or large game data by key; the game side answers with ExtAnswer(kExtFetch, ...). -1 unknown key.
	int ExtFetch(int a_app, const std::string& a_key, const std::string& a_tag);
	// Action: the phone acts for the app. Sensitive actions ask the player once (a dialog while the app is on screen)
	// and remember the answer; -1 unknown action, -2 not allowed (denied, or no way to ask now).
	int ExtAction(int a_app, const std::string& a_action, const std::string& a_args, const std::string& a_tag);
	// a request for the game side (Fetch or an allowed Action); identical fetches of one key are merged
	struct ExtRequest
	{
		bool                                    action = false;
		std::string                             key;   // fetch key, or the action name
		std::string                             args;  // action arguments (JSON)
		std::vector<std::pair<int, std::string>> to;   // (app, tag) to answer
		std::string                             appId; // action: the asking app's id, for the log
	};
	std::vector<ExtRequest> ExtTakeRequests();  // game thread, every tick (cheap when empty)
	void ExtAnswer(int a_type, int a_app, const std::string& a_tag, bool a_ok, std::string a_text);  // any thread
	// topics: the game side publishes only topics somebody subscribed to (ExtTopics is cheap: a cached set)
	int                      ExtSubscribe(int a_app, const std::string& a_topic, bool a_on);
	std::vector<std::string> ExtTopics();
	bool                     ExtWants(const char* a_topic);
	void                     ExtPublish(const std::string& a_topic, std::string a_json);
	// app to app: kExtMessage to the app with id a_to (target = sender id); -1 if there is none
	int ExtSend(int a_app, const std::string& a_to, std::string a_text);
	// open an app (by id) on a path: it gets kExtOpen with target = a_path; built-in apps open on their first page
	bool ExtOpenApp(const std::string& a_id, const std::string& a_path);
	bool ExtOpenAppLocked(const std::string& a_id, const std::string& a_path);  // the same, OS lock held (SolNet "app:" links)
	// an app's name in another language (Lang::Code), shown on its tile
	int ExtSetName(int a_app, const std::string& a_code, const std::string& a_name);
	// a short line on the home screen under the date (empty clears); apps' lines take turns every 5 s
	int         ExtSetWidget(int a_app, std::string a_text);
	std::string ExtWidget();  // OS lock held (the home screen draws it)
	int         ExtSetCard(int a_app, std::string a_json);  // StarPhoneAPI SetCard: the app's home widget
	// play a .wav of the app (relative to its dir), if the player has key sounds on; -1 not found
	int ExtPlayFile(int a_app, const std::string& a_path);
	// typing with the real keyboard (StarPhoneAPI TextCapture): the app asks, the game side (main.cpp) turns textin.cpp
	// on while ExtCaptureWanted, tells the result with ExtCaptureChanged and passes what was typed with ExtTyped
	int  ExtTextCapture(int a_app, bool a_on);  // -1: start refused (page not shown)
	bool ExtCaptureWanted();                    // an app on screen wants typing (and the phone is out, no system UI)
	void ExtCaptureChanged(bool a_on);          // kExtCapture to the app; off also forgets the request
	void ExtTyped(int a_type, std::string a_text, int a_key, int a_value);  // kExtChar / kExtEditKey / kExtCompose
	// Settings > App permissions: (app label, action, allowed) and forgetting every answer
	std::vector<std::tuple<std::string, std::string, bool>> ExtPermissions();
	void                                                    ExtResetPermissions();

	// ---- Camera app (fed from the Present hook, see camera.cpp) ----
	// true while the Camera page is shown; a_w x a_h = viewfinder size in canvas pixels (its aspect sets the crop)
	bool CameraTarget(int& a_w, int& a_h);
	void SetCameraFrame(std::vector<std::uint8_t> a_rgba, int a_w, int a_h);  // RGBA8, a_w x a_h
	void SetCameraStatus(std::string a_text);                                  // short toast ("已保存 ...")
	void CameraPhotoSaved();  // any thread: a phone photo was written (an app that opened the camera gets it back)
	// OS lock held: after the next photo the camera goes back to a_app (an external app's "open_camera"); nullptr: stays
	void CameraReturnTo(OS::App* a_app);
	float CameraZoom();  // 1.0 .. 3.0, Left / Right on the Camera page; the crop shrinks around its centre
	int   CameraFilter();  // colour filter index (Camera::kFilterNames), Down on the Camera page cycles it

	// Write the current frame into an R8G8B8A8 texture-sized buffer (a_pitch bytes per row).
	// Returns false if the UI is not ready (no font).
	bool Render(std::uint8_t* a_dst, std::uint32_t a_pitch, std::uint32_t a_width, std::uint32_t a_height);
}
