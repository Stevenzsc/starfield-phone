#pragma once

// The mouse on the phone (Settings > Mouse). Starfield reads the mouse only as raw input: its window procedure
// (FUN_141880C70, 1.16.244) registers the keyboard (usage 6) and the mouse (usage 2) with flags 0 on WM_CREATE and
// hands every WM_INPUT to FUN_1422D7A00, which for a mouse packet calls FUN_1422FAE50: button bits (+0x81 of the mouse
// device), the wheel (+0x82) and the summed motion (+0x84 / +0x88) all come from those packets. A packet that the
// subclassed window procedure (textin.cpp) answers itself never reaches the game: no look, no shot, no wheel.
// Button releases of presses the game saw still pass, so nothing stays held.
// This file does not use CommonLibSF. SetMode / Take: game thread. OnRawInput: the window's thread.
namespace MouseIn
{
	enum Mode
	{
		kOff = 0,      // every packet goes to the game
		kButtons = 1,  // button presses and the wheel are the phone's; motion still turns the view
		kCursor = 2,   // everything is the phone's (the motion moves the phone's cursor)
	};

	enum Button
	{
		kLeft = 1,
		kRight = 2,
		kMiddle = 4,
		kX1 = 8,
		kX2 = 16,
	};

	struct Input
	{
		int      dx = 0, dy = 0;  // motion kept from the game (kCursor), in mouse counts
		int      wheel = 0;       // wheel kept from the game, WHEEL_DELTA (120) per notch, > 0 away from the user
		int      hwheel = 0;      // tilted wheel, WHEEL_DELTA per notch, > 0 to the right
		unsigned pressed = 0;     // buttons that went down (Button bits)
		unsigned held = 0;        // buttons down now that the phone took
		int      kept = 0;        // packets kept from the game
		int      passed = 0;      // mouse packets the game got while the phone took some (releases, motion)
	};

	// Called every game tick: what the phone takes now. When the calls stop (a load, a stalled tick) the window
	// stops taking packets 250 ms after the last one.
	void  SetMode(Mode a_mode);
	Input Take();  // since the last call

	// the subclassed window procedure, for each WM_INPUT: true = answered here (the game must not see it)
	bool OnRawInput(void* a_hrawinput);
}
