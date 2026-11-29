#pragma once

// ConstellationOS input: the phone's keys (keyboard arrows / Enter / Backspace, controller D-pad / A / B).
// This file does not use CommonLibSF.
namespace OS
{
	enum class Key
	{
		kUp,
		kDown,
		kLeft,
		kRight,
		kEnter,
		kBack,
		kBackHold  // Back held down: the open app's first page (handled by the system, never sent to an app)
	};
}
