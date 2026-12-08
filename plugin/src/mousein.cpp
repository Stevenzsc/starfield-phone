// The mouse on the phone: raw mouse packets taken from the game while the phone is out (mousein.h).

#include "mousein.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <mutex>

namespace
{
	std::atomic_int       g_mode{ MouseIn::kOff };
	std::atomic_ullong    g_beat{ 0 };  // GetTickCount64 of the last SetMode
	std::mutex            g_lock;
	MouseIn::Input        g_in;
	unsigned              g_ours = 0;  // buttons whose press the phone took (their release is the phone's too)

	constexpr ULONGLONG kStale = 250;  // ms without SetMode: the game gets everything again

	// RAWMOUSE usButtonFlags: down / up bit pairs in Button order
	constexpr USHORT kDown[5] = { RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_DOWN,
		RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_5_DOWN };
	constexpr USHORT kUp[5] = { RI_MOUSE_LEFT_BUTTON_UP, RI_MOUSE_RIGHT_BUTTON_UP, RI_MOUSE_MIDDLE_BUTTON_UP,
		RI_MOUSE_BUTTON_4_UP, RI_MOUSE_BUTTON_5_UP };
}

namespace MouseIn
{
	void SetMode(Mode a_mode)
	{
		g_mode = int(a_mode);
		g_beat = GetTickCount64();
	}

	Input Take()
	{
		std::lock_guard lk(g_lock);
		Input out = g_in;
		g_in = {};
		g_in.held = out.held;
		return out;
	}

	bool OnRawInput(void* a_hrawinput)
	{
		RAWINPUT   raw{};
		UINT       size = sizeof(raw);
		const UINT got = GetRawInputData(static_cast<HRAWINPUT>(a_hrawinput), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
		if (got == UINT(-1) || raw.header.dwType != RIM_TYPEMOUSE) return false;
		int mode = g_mode.load();
		if (GetTickCount64() - g_beat.load() > kStale) mode = kOff;

		const RAWMOUSE& m = raw.data.mouse;
		const USHORT    flags = m.usButtonFlags;
		std::lock_guard lk(g_lock);
		if (mode == kOff) {
			// the phone let go: releases of its presses are harmless for the game (its bits were never set)
			g_ours = 0;
			g_in.held = 0;
			return false;
		}
		bool keep = false;  // a part of this packet is the phone's
		bool pass = false;  // a part of it must reach the game (a release of a press the game saw)
		for (int b = 0; b < 5; ++b) {
			const unsigned bit = 1u << b;
			if (flags & kDown[b]) {
				g_in.pressed |= bit;
				g_in.held |= bit;
				g_ours |= bit;
				keep = true;
			}
			if (flags & kUp[b]) {
				if (g_ours & bit) {
					g_ours &= ~bit;
					g_in.held &= ~bit;
					keep = true;
				} else {
					pass = true;
				}
			}
		}
		if (flags & RI_MOUSE_WHEEL) {
			g_in.wheel += static_cast<SHORT>(m.usButtonData);
			keep = true;
		}
		if (flags & RI_MOUSE_HWHEEL) {
			g_in.hwheel += static_cast<SHORT>(m.usButtonData);
			keep = true;
		}
		if (mode == kCursor) {
			if (!(m.usFlags & MOUSE_MOVE_ABSOLUTE)) {  // a tablet / remote desktop: no relative motion to follow
				g_in.dx += m.lLastX;
				g_in.dy += m.lLastY;
			}
			keep = true;
		}
		if (pass || !keep) {
			if (keep || mode == kCursor) ++g_in.passed;
			return false;
		}
		++g_in.kept;
		return true;
	}
}
