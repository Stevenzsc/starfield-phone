#pragma once

// Diagnostics only: logs what identifies a save at each SaveLoadEvent (save file names in the save/load manager, the
// player's played-time milliseconds), to check the static-analysis offsets in game before per-save phone state is
// built on them. PhoneTest.log lines start with "saveprobe:".
namespace SaveProbe
{
	void Log(const char* a_when, int a_op, int a_status);
}
