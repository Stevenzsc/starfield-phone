#pragma once

#include <mutex>

// ConstellationOS core.
//
// Layers (each its own folder / files):
//   os/svc/   system services: time, battery, signal, notifications, settings, language, storage. Fixed interfaces,
//             shared by built-in and external apps.
//   os/app.h  the App interface, the app registry and the app lifecycle (open / close / keys / draw / tick).
//   ui.cpp    system UI / window manager: status bar, home screen, transitions, banner, pop-ups, badges.
//   os/kit.h  UI kit: header, prompts, lists, selection box, block pages; os/gfx.h canvas, fonts, text.
//   apps/     the built-in apps, one file each.
//
// Threads: the game thread (SFSE task) feeds data and sends keys; the render thread draws. Both take the OS lock,
// so App methods called by the system (keys, draw, open / close) and service state need no locks of their own.
// This file does not use CommonLibSF.
namespace OS
{
	inline constexpr const char* kName = "ConstellationOS";
	inline constexpr const char* kVersion = "1.0.1";

	std::mutex& Lock();  // the OS lock

	// game thread, every tick: app lifecycle and events, settings saving, data feeds for the shown page (os/events.h)
	void Pump(bool a_phoneOut);
}
