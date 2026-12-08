#pragma once

// Per-save phone state: a character folder (PhoneBank\<character ID>) is snapshotted at every game save, keyed by the
// save's file name, and put back when that save is loaded. So the phone's progress (bank ledger, mail, forum,
// Crewline, messages, StarSpot, market listings, battery, app data) follows the save like the game world does.
//
// Store, inside the character folder (never part of a snapshot itself):
//   .state\objects\<fnv64 hex>-<size>   file contents, one copy per distinct content (shared by all snapshots)
//   .state\saves\<save name>.tsv        one snapshot: "SPSTATE1" line, "<object>\t<relative path>" lines, then
//                                       "END\t<count>" (a snapshot without it, or with anything wrong, is not used)
//
// No game code here (CI tests it: test/savestate_test.cpp). Not thread-safe: one call at a time. Files are copied
// before they are hashed, so a writer during Snapshot cannot store content under a wrong key; it can still leave
// its newest line out of the snapshot. Restore replaces files; writers must not hold the old content in memory.
#include <filesystem>
#include <set>
#include <string>

namespace SaveState
{
	// "Save12_6567F5C6_..." -> "6567F5C6"; "" when the name has no character ID (or it is 00000000)
	std::string CharacterOf(const std::string& a_save);
	// a save name usable as a file name: letters, digits, '_', '-', '.', at most 200 characters
	bool ValidName(const std::string& a_save);

	bool Has(const std::filesystem::path& a_dir, const std::string& a_save);
	// records the folder as it is now as a_save's snapshot; false (and a log line) on failure
	bool Snapshot(const std::filesystem::path& a_dir, const std::string& a_save);

	enum class Restored
	{
		kOk,          // the folder is now exactly the snapshot
		kNoSnapshot,  // no snapshot for that save: the folder is untouched
		kFailed       // a missing object or a write error: the folder may be partly restored
	};
	Restored Restore(const std::filesystem::path& a_dir, const std::string& a_save);

	// drops the snapshots of saves not in a_saves (save names without extension), then the objects no snapshot uses.
	// Does nothing when a_saves is empty. Returns the number of snapshots dropped.
	int Collect(const std::filesystem::path& a_dir, const std::set<std::string>& a_saves);

	// log hook (the plugin sends these to PhoneTest.log; tests print them)
	void SetLog(void (*a_log)(const std::string&));
}
