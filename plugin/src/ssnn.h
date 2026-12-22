#pragma once

#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// SSNN (Settled Systems News Network) for the SolNet news site. The stories are the game's own: the table
// (Data\SFSE\Plugins\PhoneTest\web\ssnn.tsv, made by tools/make_ssnn_table.py) lists each story's text as localized
// string IDs and the quest stages that unlock it; the text itself is the player's strings/starfield_<lang>.ilstrings,
// loose in Data\Strings or else out of Starfield - Localization.ba2, so the mod ships no game text.
// The phone's language files may translate single lines by string ID ("@ssnn:000258B2", tools/ssnn_strings.py).
// This file does not use CommonLibSF; game state comes in through the StageDone callback.
namespace Ssnn
{
	// one file out of a GNRL .ba2 archive (zlib), a_name with forward slashes ("strings/starfield_en.dlstrings")
	bool ReadArchive(const std::filesystem::path& a_ba2, const std::string& a_name, std::vector<char>& a_out, std::string& a_err);

	// texts by string ID (.ilstrings): the first of a_langs that has any of a_ids, Data\Strings next to a_ba2 before a_ba2;
	// "" or why there is none. Reads the whole file: a worker thread. a_from = where the text came from.
	std::string ReadLines(const std::filesystem::path& a_ba2, const std::vector<std::string>& a_langs, const std::set<std::uint32_t>& a_ids,
		std::unordered_map<std::uint32_t, std::string>& a_text, std::string& a_from);

	struct Story
	{
		std::uint32_t              scene = 0;
		std::string                kind;  // "story" (unlocked by quest stages), "default", "sponsor"
		std::string                edid;
		std::vector<std::uint32_t> lines;  // string IDs, in order
	};

	void SetLog(void (*a_log)(const char*));

	// read the table once (false if missing or empty)
	bool                      LoadTable(const std::filesystem::path& a_tsv);
	const std::vector<Story>& Stories();
	const Story*              Find(std::uint32_t a_scene);
	std::size_t               IntroCount();

	// stories whose unlock rules hold now (any rule; all of its conditions)
	using StageDoneFn = bool (*)(std::uint32_t a_quest, std::uint32_t a_stage);
	std::vector<std::uint32_t> Unlocked(StageDoneFn a_stageDone);

	// text: loaded on a worker thread on first use for a list of languages ("zhhans", "en"): the first whose strings
	// file can be read (Data\Strings next to a_ba2, then a_ba2) and has news text; until then Ready() is false. A new
	// list loads again.
	void        RequestText(const std::filesystem::path& a_ba2, const std::vector<std::string>& a_langs);
	bool        Ready(const std::vector<std::string>& a_langs);
	std::string Failed();  // why loading failed ("" if it did not)
	std::string Line(std::uint32_t a_id);  // the language file's translation, else the game's text; "" if unknown or not loaded
	std::string Intro(std::size_t a_index);
	std::string Headline(const Story& a_story);  // the story's first sentence, shortened
}
