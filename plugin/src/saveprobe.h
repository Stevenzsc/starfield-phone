#pragma once

#include <string>

// Diagnostics only: logs what identifies a save at each SaveLoadEvent (save file names in the save/load manager, the
// player's played-time milliseconds), to check the static-analysis offsets in game before per-save phone state is
// built on them. PhoneTest.log lines start with "saveprobe:".
namespace SaveProbe
{
	void Log(const char* a_when, int a_op, int a_status);  // diagnostics, not called (in-game check done 2026-12-08)

	// verified in game 2026-12-08: BGSSaveLoadManager +0x70 = the current save file name (after a save's success event:
	// the file just written; on the first tick after a load's success: the file loaded); **(+0x58) = the file a Load
	// (op 6) is loading, during the load. "" when unreadable.
	std::string CurrentSaveName();
	std::string LoadingSaveName();
}
