#pragma once

#include "call.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// The dial pad: numbers written on walls, papers and in adverts, and the people who answer. Their stories go on over
// several calls, some game hours apart, and may end with something sent to the player's ship. Texts, choices and voices
// are the mod's own (Data\SFSE\Plugins\PhoneTest\dial); the voices are recordings (tools/make_dial_voices.py).
//
// dial.txt: UTF-8 lines, fields split by '|', '#' = comment; a text is four fields (Chinese|English|Japanese|Russian):
//   N|key|digits|suffix|voice|speed|<name>     a number, "digits:suffix"; a suffix "=WORD" shows as the word alone. The
//                                              key names its progress and recordings: never change or reuse one
//   L|<label>                                  who that is
//   P|place|place...                           worlds they can be called on (jemison, mars, akila), or * = everywhere
//   C|hours                                    a chapter: ready that many game hours after the last one was heard
//   n|<text>   n?flag|<text>                   they say it (only if the player's choice set the flag)
//   o|<text>   o|+flag|<text>                  a choice of the player; the a lines after it answer it; "-" ends the menu
//   g|hours|form:count,...|<what>              after this chapter: sent to the ship, there after that many game hours
//   I   r|<text>...                            said when the next chapter is not ready yet (one of them)
//   E   r|<text>...                            said when the story is over, or at any time if there is none
//   :|label   >|label                          a place to jump to, and a jump there ("end" = the end of the chapter)
//   n?!flag                                    only if the flag is not set
//   o|+flag>label|<text>                       a choice may set a flag, jump after its answer, or both ("o|>label|")
//
// Numbers of quests: other mods can put files of their own beside dial.txt (quest_<name>.txt, recordings in voice\ too).
// Their N entry has a line "Q", and each chapter a name instead of the hours: C|@call1. The phone keeps no progress for
// them: a number is in service only while a script says so (SetQuest, the starphone commands in
// plugin/examples/papyrus/StarPhoneCallExample.psc), and the quest says which chapter is heard at the next call. An empty
// Japanese or Russian field shows the English one. At most four flags may be set in one call.
//
// Progress is one file in the character folder (dial.tsv), so it follows the save (savestate.h). Load runs once at the
// start; after it the entries do not change and any thread may read them. The rest is for the game thread. This file
// does not use CommonLibSF.
namespace Dial
{
	enum Lang4
	{
		kZh,
		kEn,
		kJa,
		kRu,
		kLangs,
	};
	struct Text
	{
		std::string        t[kLangs];
		const std::string& Get() const;  // in the phone's language, else English
	};
	struct Say
	{
		Text        text;
		std::string need;  // flag, "!flag" = only without it, "" = always
		std::string clip;  // file name in voice\.
	};
	struct Option
	{
		Text             text;
		std::string      flag;  // set when chosen
		std::vector<Say> replies;
		std::string      go;    // label, "" = the next step
	};
	struct Step  // a line, a menu, or a jump (only go)
	{
		Say                 say;
		std::vector<Option> options;
		std::string         go;
	};
	struct Reward
	{
		double                                     hours = 0;
		std::vector<std::pair<std::uint32_t, int>> items;
		Text                                       what;
	};
	struct Chapter
	{
		double                     wait = 0;
		std::vector<Step>          steps;
		Reward                     reward;  // no items: none
		std::string                name;    // of a quest's number
		std::map<std::string, int> labels;  // the step each one stands before
	};
	struct Entry
	{
		std::string              key, digits, suffix, voice, speed;
		Text                     name, label;
		std::vector<std::string> places;
		std::vector<Chapter>     chapters;
		std::vector<Say>         idle, over;
		bool                     quest = false;

		std::string   Number() const;  // "1957:PDIN", "CAFFIEND"
		std::uint32_t Id() const;      // what Call::View::id says during a call; made from the key, no form has it
	};

	void SetLog(void (*a_log)(const char*));
	bool Load(const std::filesystem::path& a_folder);
	const std::vector<Entry>& Entries();
	const Entry*              Find(const std::string& a_key);
	std::vector<const Entry*> Match(const std::string& a_digits);  // the numbers in service these four digits belong to

	// ---- numbers of quests: kept only in memory, any thread ----
	struct Quest
	{
		std::string           script;         // its global function OnStarPhoneCall gets the results
		bool                  known = false;  // in the list of recent calls
		std::string           call;           // the chapter heard at the next call, "" = none (they say an idle line)
		std::set<std::string> flags;
	};
	bool SetQuest(const std::string& a_key, Quest a_quest);  // false: no such number, or no quest's number
	bool QuestOf(const std::string& a_key, Quest& a_out);
	bool InService(const Entry& a_e);
	void DropQuest(const std::string& a_key);
	void DropQuests();  // a save is loading: the scripts of that save say it again
	// a file of another mod, for CI: every fault gets reported as by Check
	bool LoadFile(const std::filesystem::path& a_file);

	// ---- one character's progress ----
	void Open(const std::filesystem::path& a_characterDir);
	void Close();
	bool IsOpen();

	struct State
	{
		bool called = false;
		bool news = false;  // called before, and the next chapter is ready
		bool over = false;
	};
	State StateOf(const Entry& a_e, double a_hours);

	// the call to make now: the chapter that is ready, else something short. a_chapter: which one, -1 = none
	Call::Script Make(const Entry& a_e, double a_hours, int& a_chapter);
	void         Called(const Entry& a_e);  // they were reached
	// a chapter was heard to its end, with the flags chosen in it
	void Heard(const Entry& a_e, int a_chapter, const std::set<std::string>& a_flags, double a_hours);

	struct Delivery
	{
		const Entry*  from = nullptr;
		const Reward* what = nullptr;
	};
	std::vector<Delivery> Due(double a_hours);  // what arrives now; each one is given back once

	// for CI: every text in every language, every flag set somewhere, every recording there; a_problem gets each fault
	std::size_t Check(void (*a_problem)(const char*));
}
