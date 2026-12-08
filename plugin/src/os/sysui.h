#pragma once

#include "os/gfx.h"
#include "os/input.h"

// ConstellationOS system UI: the on-screen keyboard and dialogs that apps open over themselves (OS::OpenKeyboard,
// OS::OpenDialog in os/app.h). The window manager gives them the keys first, draws them over the app's page and
// closes them when the app leaves the screen. OS lock held for every call.
// This file does not use CommonLibSF.
namespace SysUi
{
	bool Open();               // a keyboard or a dialog is shown
	bool Key(OS::Key a_key);   // a key for the open one; false: not used (no overlay, or a key it ignores)
	void Draw(Gfx::Canvas& c);  // over the page (whole safe area)
	bool Point(int a_id);       // the mouse cursor over its target a_id (Kit::kHitSysUi + ...): select it
	void Close();              // without calling back
}
