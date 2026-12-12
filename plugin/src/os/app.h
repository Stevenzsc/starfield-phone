#pragma once

#include "os/gfx.h"
#include "os/input.h"

#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

// ConstellationOS apps.
//
// An app is one object (apps/<name>.cpp) that keeps its own state. The system calls it with the OS lock held:
//   OnOpen   game thread: the player launched it from the home screen
//   OnClose  game thread: it left the screen (Back to the home screen, another app, the phone put away)
//   OnKey    game thread, while it is on screen: true = the key was used; false = the system's default (Back closes
//            the app). Back held (Key::kBackHold) never reaches an app: the system reopens it from the home screen.
//   Draw     render thread: the app's page below the status bar, a_top = first free row
//   Tick     game thread, every frame while it is on screen, WITHOUT the OS lock (game calls, slow work); take
//            OS::Lock() around state that Draw reads, then OS::Invalidate()
// After changing what it shows outside OnKey / OnOpen, an app calls OS::Invalidate() so the screen is redrawn.
// This file does not use CommonLibSF.
namespace OS
{
	struct AppInfo
	{
		const char* id;      // stable ASCII id ("calendar")
		const char* nameZh;  // tile label, Chinese source text (Tr gives the English name)
		const char* glyph;   // tile letter when the icon font is missing
		int         icon;    // Segoe Fluent / MDL2 code point
		float       drain;   // battery drain while shown, on top of the screen (screen at full brightness = 1); > 0
	};

	// a home-screen widget card (ui.cpp draws the ones picked in Settings > Home widgets above the app tiles of the
	// first home page; Enter on a card opens its app)
	struct Card
	{
		std::string title;        // small line at the top ("" = the app's label)
		std::string text;         // the main line
		std::string sub;          // a dim second line
		float       bar = -1.0f;  // 0..1: a progress bar along the bottom
		int         icon = 0;     // Fluent / MDL2 code point (0 = the app's icon)
	};

	class App
	{
	public:
		explicit constexpr App(const AppInfo& a_info) noexcept : info(a_info) {}
		virtual ~App() = default;
		App(const App&) = delete;
		App& operator=(const App&) = delete;

		AppInfo info;  // fixed for a built-in app; an external app (apps/ext.cpp) renames itself when it registers again

		virtual void OnOpen() {}
		virtual void OnClose() {}
		virtual bool OnKey(Key) { return false; }
		// the mouse cursor came over a target the app drew with Kit::Hit: select it and return true (a click there is
		// then Enter); false: nothing to select. OS lock held.
		virtual bool OnPoint(int /*a_id*/) { return false; }
		// the mouse wheel over the app, a_notches > 0 = up: scroll the content itself (a desktop page) and return
		// true; false: the wheel stands for the arrow keys there instead. OS lock held.
		virtual bool OnWheel(int /*a_notches*/) { return false; }
		virtual void Draw(Gfx::Canvas& c, int a_top) = 0;
		virtual void Tick() {}
		// game data the app shows right now, as data-feed topics (os/events.h); asked every tick while it is on
		// screen, OS lock held
		virtual void Wants(std::vector<std::string>&) const {}
		// draw over the whole screen (no status bar), e.g. the Charge app with an empty battery; asked every frame
		virtual bool FullScreen() const { return false; }
		// a counter of what the app shows that changes without a key (progress, a new frame): the system redraws when
		// it changes; asked every frame, OS lock held
		virtual unsigned Seq() const { return 0; }
		// button prompts drawn in the status bar instead of along the bottom (an app whose bottom edge is hidden, e.g. the
		// Camera in the photo pose): (key, label) as for Kit::Prompts; asked while drawing, OS lock held
		virtual void BarPrompts(std::vector<std::pair<const char*, const char*>>&) const {}
		// the tile: its label (nullptr = Tr(info.nameZh)) and the number on its corner (0 = none); asked while drawing
		virtual const char* Label() const { return nullptr; }
		virtual int         Badge() const { return 0; }
		// new-message banners may drop over the app (Messages: no, it shows the list)
		virtual bool Banners() const { return true; }
		// the app's own settings, a page in Settings > App settings: one (label, value) row each, both shown as given
		// (translated); Left / Right (Enter: next) call ChangeOption, which saves (Svc::Settings::Changed). OS lock held.
		virtual void Options(std::vector<std::pair<std::string, std::string>>&) const {}
		virtual void ChangeOption(int /*a_row*/, int /*a_dir*/) {}
		// a home-screen widget: HasCard = the app offers one (Settings lists it); GetCard fills what it shows now
		// (render thread, OS lock held; false = nothing yet, the card shows the app's name only); CardWants names the
		// data-feed topics the card needs while the home screen is shown (OS lock held)
		virtual bool HasCard() const { return false; }
		virtual bool GetCard(Card&) const { return false; }
		virtual void CardWants(std::vector<std::string>&) const {}
		// opened by Enter on its card, right after OnOpen: may go straight to the card's page (Push is fine here)
		virtual void OnCardOpen() {}

		// ---- navigation stack: the app's screens (its own ids, root = 0) ----
		// Push / Pop slide the new screen in or out like the built-in pages. When OnKey leaves Back unused, the system
		// pops a screen, and closes the app at the root. Reopening the app (from the home screen) starts at the root.
		int         Screen() const { return m_nav[m_depth - 1]; }
		int         Depth() const { return m_depth; }
		void        Push(int a_screen);
		void        Pop();
		void        ResetNav() { m_depth = 1; }
		// a selection-box id for SelBox that is unique to this app's screen (the box slides only within one screen)
		int         SelId() const { return 0x10000 + (m_slot << 8) + Screen(); }

	private:
		friend void Register(App& a_app);
		static constexpr int kMaxDepth = 8;
		int                  m_nav[kMaxDepth]{};
		int                  m_depth = 1;
		int                  m_slot = 0;  // registry index
	};

	// app registry in tile order: the built-in apps at startup (before the phone opens), then external apps as they
	// register (OS lock held)
	void                 Register(App& a_app);
	std::span<App* const> Apps();
	App*                 Find(const char* a_id);

	void Invalidate();  // redraw the screen (any thread)

	// window manager: slide the next frame in as a deeper page (a_dir > 0) or back out (a_dir < 0); OS lock held
	void Transition(int a_dir);

	// window manager, from OnKey: leave the app for the home screen (the system sends OnClose)
	void GoHome();

	// the app on screen (nullptr: the home screen); OS lock held
	App* Shown();

	// ---- system UI over the app on screen (os/sysui.cpp), from OnKey: it takes the keys until it closes, and closes
	// with the app. Callbacks run on the game thread with the OS lock held. ----
	// on-screen keyboard; Enter on its search key calls a_done with the text (spaces trimmed, never empty). a_hint:
	// Chinese source text shown while the field is empty. Back deletes, and closes it when the text is empty.
	void OpenKeyboard(const char* a_hint, std::function<void(const std::string&)> a_done);
	// the same with every option
	struct KeyboardSetup
	{
		std::string                             hint;           // Chinese source text (Tr), or any text
		std::string                             text;           // already typed
		std::string                             enter = "搜索";  // the Enter key's label (Tr)
		std::size_t                             maxLen = 24;
		bool                                    allowEmpty = false;  // Enter with no text calls done("")
		std::function<void(const std::string&)> done;
		std::function<void()>                   cancel;  // Back with no text (not when the app leaves the screen)
	};
	void OpenKeyboard(KeyboardSetup a_setup);
	// the app on screen leaves for another app (external apps: Settings opens one on its settings page); OS lock held
	void Launch(App& a_app);
	// a dialog with two buttons: a_done(0 or 1), -1 for Back
	struct Dialog
	{
		std::string               badge, title, text;  // badge: small gold line at the top ('广告')
		std::string               buttons[2];
		std::function<void(int)> done;
	};
	void OpenDialog(Dialog a_dialog);
}
