#pragma once

#include "ui.h"
#include "web.h"

#include <vector>

// Active quests and their in-progress objectives, read from the game's quest forms (see quests.cpp for the layout).
// Call from the game's task thread.
namespace Quests
{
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
	};
	std::vector<Change> PollChanges(bool a_silent);

	// SolNet "@news": headlines made from the player's main, faction and side quests (ongoing first, then concluded),
	// each linking to "@story:<form ID hex>"
	std::vector<Web::Block> News();
	// "@story:<id>": one quest told as a news story from its displayed objectives
	std::vector<Web::Block> Story(std::uint32_t a_formID);
	// SolNet "@missions": mission-board quests, accepted (shown objectives) and open (running, nothing shown yet)
	std::vector<Web::Block> Missions();
	std::vector<Web::Block> Mission(std::uint32_t a_formID);  // "@mission:<id>"
	// accept a mission-board mission like the board's menu does (TESMissionAcceptedEvent; the quest's script asks for
	// confirmation and sets its accept stage)
	bool AcceptMission(std::uint32_t a_formID);
	// the main / faction quest in progress with the highest priority ("" if none): companions talk about it
	std::string Topic();
}
