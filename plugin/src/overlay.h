#pragma once

#include <cstdint>
#include <vector>

// A card drawn straight onto the game's picture while the phone is put away (StarSpot's arrival note). At Present
// time (camera.cpp's hook) the card, converted to the back buffer's format and colour space, is copied into the top
// of the back buffer on the swap chain's own queue: opaque, sliding in and out.
//
// This file does not use CommonLibSF.
namespace Overlay
{
	using LogFn = void (*)(const char* a_message);
	void SetLog(LogFn a_log);

	// show a card (RGBA8, sRGB) for a_ms milliseconds; replaces any card shown
	void Show(std::vector<std::uint8_t> a_rgba, int a_w, int a_h, int a_ms);
	void Hide();
	// the back buffer's height (0 before a frame was seen), for sizing the card
	int  ScreenHeight();
	// frames were presented lately in a format the card can be copied into
	bool Ready();

	// for camera.cpp's hooks
	void Present(void* a_swapChain);       // IDXGISwapChain*
	void SetColorSpace(int a_colorSpace);  // DXGI_COLOR_SPACE_TYPE from IDXGISwapChain3::SetColorSpace1
}
