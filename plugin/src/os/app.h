#pragma once

#include "os/gfx.h"
#include "os/input.h"

#include <span>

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
	};

	// app registry: the built-in apps in tile order (filled once at startup, before the phone opens)
	void                 Register(App& a_app);
	std::span<App* const> Apps();
	App*                 Find(const char* a_id);

	void Invalidate();  // redraw the screen (any thread)
}
