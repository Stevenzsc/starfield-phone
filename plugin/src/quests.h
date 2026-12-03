#pragma once

#include "ui.h"
#include "web.h"

#include <vector>

// Active quests and their in-progress objectives, read from the game's quest forms (see quests.cpp for the layout).
// Call from the game's task thread.
namespace Quests
{
	// Drop the quest forms found so far (and the objective states PollChanges keeps). Call when the player leaves the
	// world (main menu, a save load, a mod list reload): the game frees those forms, and reading them crashed the game
	// in the main menu. The next call that needs them scans again; only call those while a game is loaded.
	void Forget();

	std::vector<Ui::QuestEntry> CollectActive(std::size_t a_maxQuests);

	// Track / untrack a quest exactly like Papyrus Quest.SetActive (shows it in the HUD and on the compass).
	bool SetTracked(std::uint32_t a_formID, bool a_tracked);

	// Objective changes since the last call (new, completed, failed objectives), for the Messages app.
	// The first call, a_silent calls (the caller saw a save load) and any call that sees many changes at once only
	// record the state.
	struct Change
	{
		std::string title;  // quest name, or the quest type for activities
		std::string text;   // "新目标：..." etc.
		int         kind = 0;  // 1 new objective, 2 completed, 3 failed
		std::string quest;     // quest name
		std::string goal;      // the objective
	};
	std::vector<Change> PollChanges(bool a_silent);

	// SolNet job board: "@boards" (one link per board), "@missions:<board>" (accepted and open missions of a board:
	// uc, fc, ri, cf, con, all), "@mission:<id>" (one mission, with its target location)
	std::vector<Web::Block> Boards();     // boards with missions; a link to the terminals
	std::vector<Web::Block> Terminals();  // "@terminals": every board's terminal (refresh its missions)
	std::vector<Web::Block> Missions(const std::string& a_board);
	std::vector<Web::Block> Mission(std::uint32_t a_formID);
	std::string             Name(std::uint32_t a_formID);           // a quest's display name ("" if not a quest)
	// a board's terminal from the phone: the mission types' story events for its location; returns the events sent
	struct Refresh
	{
		int         sent = 0;  // story events sent
		std::string error;     // why nothing was sent (shown on the page)
	};
	Refresh RefreshBoard(const std::string& a_board, std::uint32_t a_playerLocation);
	void LogBoards(const char* a_when);  // running missions per board, to the log
	bool                    HasShownObjective(std::uint32_t a_formID);  // accepted / in progress
	// OBSOLETE (2026-11-30): remote mission accept is no longer developed. It is not offered to other apps
	// (StarPhoneAPI has no such action); do not build new features on it unless this work is restarted.
	// accept a mission-board mission like the board's menu does (TESMissionAcceptedEvent; the quest's script asks for
	// confirmation and sets its accept stage)
	bool AcceptMission(std::uint32_t a_formID);
}
