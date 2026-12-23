#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

// Phone calls to companions and crew: the game's own conversations, played by the phone. The table
// (Data\SFSE\Plugins\PhoneTest\web\calls.tsv, made by tools/make_call_table.py) holds each person's conversation as
// string IDs, voice IDs and conditions; the text comes from the player's strings files and the voices from the player's
// Voices archives, so the mod ships neither. A call only reads: it sets no quest stage, moves nobody and opens no game
// menu (the vanilla menu needs the person loaded beside the player). The trade option is not in the table.
//
// One worker thread per call: it rings while text and voices load, then walks the conversation and waits at each menu.
// Every function here returns at once and may be called from any thread. This file does not use CommonLibSF.
namespace Call
{
	void SetLog(void (*a_log)(const char*));

	// read the table once (false if missing or empty)
	bool                     LoadTable(const std::filesystem::path& a_tsv);
	bool                     Has(std::uint32_t a_npc);    // base NPC form ID
	std::string              Voice(std::uint32_t a_npc);  // their voice type ("npcfandreja"), "" if unknown
	// every condition of a person's conversation, each once: "s<quest>:<stage>=0|1" (stage done), "q<quest>=0|1" (quest
	// completed), "a<actor value><op><number or D>" (op = ! < { > } for = != < <= > >=, D = game days passed)
	std::vector<std::string> Terms(std::uint32_t a_npc);

	struct Setup
	{
		std::uint32_t            id = 0;   // the contact (reference form ID), given back by Get
		std::uint32_t            npc = 0;  // base NPC form ID
		std::string              player;   // the player's name (one line says it)
		std::set<std::string>    holds;    // the Terms that are true now; they stay so for the whole call
		std::filesystem::path    data;     // the game's Data folder
		std::vector<std::string> langs;    // text languages to try, in order ("zhhans", "en")
		bool                     wants = false;     // they wait to talk in person and say so (one of the table's W lines)
		bool                     declines = false;  // they are next to the player: it rings, then they hang up
		bool                     tooFar = false;    // on another world: the call does not get through
		std::string              farNote;           // tooFar: what happens instead (the courier, courier.h), "" = nothing
		bool                     incoming = false;  // they call: rings until Answer (or 30 s), then only that line
	};
	bool Start(Setup a_setup);  // ends the running call; false: nothing to say for this person
	// a call to somebody of the phone's own (dial.h): the lines are given here, with recordings of ours (Ogg Vorbis)
	struct Script
	{
		struct Line
		{
			std::string           text;
			std::filesystem::path clip;
			std::string           need;  // only said when this flag is set, "!flag" when it is not ("" = always)
		};
		struct Option
		{
			std::string       text;
			std::string       flag;  // set when chosen
			std::vector<Line> replies;
			int               go = -1;  // the step after the replies (the number of steps = the end), -1 = the next one
		};
		struct Step  // a line, a menu when it has options, or a jump when it has neither options nor text
		{
			Line                line;
			std::vector<Option> options;
			int                 go = -1;  // the step after the line, as above
		};
		std::uint32_t         id = 0;  // given back by Get
		std::string           name;    // for the log
		std::vector<Step>     steps;
		std::set<std::string> flags;  // set already
		bool                  tooFar = false;
		std::string           farNote;  // see Setup
		bool                  incoming = false;  // they call: rings until Answer (or 30 s)
	};
	bool StartScript(Script a_script);
	// a script came to its last line (hanging up in that line is fine); each is given once
	struct Result
	{
		std::uint32_t         id = 0;
		std::set<std::string> flags;  // all that are set
	};
	bool TakeResult(Result& a_out);

	void Stop();                // hang up; Get then gives kNone
	void Answer();              // an incoming call
	void Skip();                // the line being said
	void Choose(int a_option);  // at a menu
	void SetVolume(int a_percent);

	enum class Phase
	{
		kNone,
		kIncoming,  // ringing here
		kRinging,   // ringing there
		kTalking,
		kMenu,
		kEnded,
	};
	struct View
	{
		Phase                    phase = Phase::kNone;
		std::uint32_t            id = 0;
		bool                     incoming = false;
		bool                     missed = false;   // kEnded: nobody answered
		bool                     declined = false; // kEnded: they did not take the call
		bool                     tooFar = false;   // kEnded: out of reach (Setup::tooFar); line = Setup::farNote
		std::string              line;             // the last thing said (kept while a menu is open)
		bool                     player = false;   // the player says it
		std::vector<std::string> options;          // kMenu
		int                      menu = 0;         // counts the menus of a call: a new number is a new menu
		float                    level = 0;        // loudness of the voice now, 0..1
	};
	View     Get();
	bool     Active();  // ringing (either way), talking or at a menu
	unsigned Seq();     // changes whenever Get does

	// the table alone, for CI: every goto exists, every row has text, every conversation can end; a_problem gets each fault
	std::size_t Check(void (*a_problem)(const char*));
}
