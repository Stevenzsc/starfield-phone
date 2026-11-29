#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Bank ledger of one character (SolNet bank): every credit change, kept in rolling segment files with a summary
// index, and split into timeline branches so loading an older save does not mix two futures.
//
// Folder (one per character ID): seg-00001.tsv ... (kSegmentLines entries each, append only), index.tsv (one line
// per sealed segment and branch: entry range, totals, last balance), branches.tsv (one line per branch: parent and
// fork point). Only the index, the branches and the open segment are read at start; older segments are read when
// a page needs them.
//
// Branches: when the game clock jumps (a save was loaded, or the first look of a session) the ledger looks for the
// newest entry at or before the current game time with the current balance. If it is the last entry of its branch,
// that branch goes on; if it is inside a branch, a new branch forks there; if only the time fits, a branch forks at
// the newest earlier entry with a "save loaded" correction; with no earlier entry at all a new root branch starts.
// The current timeline is the current branch plus each ancestor up to its fork point.
//
// Game thread only. This file does not use CommonLibSF.
namespace Ledger
{
	constexpr std::size_t kSegmentLines = 2000;

	void SetLog(void (*a_log)(const char*));

	struct Entry
	{
		std::uint64_t seq = 0;      // 1, 2, ... over the whole ledger
		std::uint32_t branch = 0;   // 1, 2, ...
		double        hours = -1;   // game time in hours (-1 unknown: imported from the old single-file ledger)
		long long     delta = 0, balance = 0;
		bool          load = false;  // a jump correction (save loaded), not a transaction
		std::string   date, place, what;
	};

	struct Branch
	{
		std::uint32_t id = 0, parent = 0;  // parent 0: a root
		std::uint64_t forkSeq = 0;         // the parent's last entry that belongs to this timeline
		double        hours = -1;          // game time when the branch started
		long long     balance = 0;
		std::string   date, note;
	};

	struct Totals
	{
		long long   in = 0, out = 0;  // transactions only (no load corrections)
		std::size_t count = 0;        // entries, corrections included
	};

	// open (or create) the ledger in a_dir; with no ledger there yet, the old single-file ledger a_legacy (lines of
	// character a_legacyName) is imported as branch 1. Closes any other open ledger.
	void        Open(const std::filesystem::path& a_dir, const std::filesystem::path& a_legacy, const std::string& a_legacyName);
	bool        IsOpen();
	std::string Folder();  // UTF-8, for logs

	// the balance now; a_jump: the game clock jumped (or this is the first look of the session). a_what labels a
	// change (a shop purchase). Returns true if an entry was written.
	bool Observe(double a_hours, long long a_credits, bool a_jump, const std::string& a_date, const std::string& a_place,
		const std::string& a_what = {});

	std::vector<Entry>  Recent(std::size_t a_skip, std::size_t a_count);  // current timeline, newest first
	Totals              Sum();                                             // current timeline
	std::uint32_t       CurrentBranch();
	std::vector<Branch> Branches();
	Entry               Tip(std::uint32_t a_branch);  // last entry of a branch (seq 0 if none)
	std::size_t         Segments();                   // segment files, the open one included
}
