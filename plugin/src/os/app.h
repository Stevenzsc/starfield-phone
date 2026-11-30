#pragma once

#include "os/gfx.h"
#include "os/input.h"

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

	class App
	{
	public:
		explicit constexpr App(const AppInfo& a_info) noexcept : info(a_info) {}
		virtual ~App() = default;
		App(const App&) = delete;
		App& operator=(const App&) = delete;

		const AppInfo info;

		virtual void OnOpen() {}
		virtual void OnClose() {}
		virtual bool OnKey(Key) { return false; }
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

	// app registry: the built-in apps in tile order (filled once at startup, before the phone opens)
	void                 Register(App& a_app);
	std::span<App* const> Apps();
	App*                 Find(const char* a_id);

	void Invalidate();  // redraw the screen (any thread)

	// window manager: slide the next frame in as a deeper page (a_dir > 0) or back out (a_dir < 0); OS lock held
	void Transition(int a_dir);

	// window manager, from OnKey: leave the app for the home screen (the system sends OnClose)
	void GoHome();
}
