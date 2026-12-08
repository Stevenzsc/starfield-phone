#pragma once

#include <string>
#include <vector>

// Typing with the real keyboard and the IME, for an external app that asked for it (StarPhoneAPI TextCapture).
// While on, the game window's procedure is subclassed: keyboard WM_INPUT key presses are kept from the game (key
// releases still pass, so nothing stays held), WM_CHAR and IME results become text, editing keys become key events,
// and the IME's unfinished text (with its candidate list, when the IME gives one) is passed on so the app can draw it.
// The game's raw keyboard registration is changed for the time (no RIDEV_NOLEGACY: WM_KEYDOWN / WM_CHAR are needed)
// and an IME context is attached to the window; both are put back on Enable(false).
// This file does not use CommonLibSF. Enable / Take: game thread. The window procedure runs on the window's thread.
namespace TextIn
{
	struct Event
	{
		enum Kind
		{
			kText = 1,     // text = typed text (UTF-8)
			kKey = 2,      // vk = virtual-key code, mods = 1 shift / 2 ctrl / 4 alt
			kCompose = 3,  // text = composition JSON { "text", "cursor", "cand", "sel" }
		};
		int         kind = kText;
		std::string text;
		int         vk = 0, mods = 0;
	};

	bool               Enable(bool a_on);  // true if it is on afterwards
	bool               Active();
	bool               HookWindow();  // subclass the game window now (game thread); the mouse needs it without typing
	std::vector<Event> Take();  // events since the last call
	void               SetLog(void (*a_log)(const char*));
}
