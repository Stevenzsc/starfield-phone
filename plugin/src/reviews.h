#pragma once

#include "web.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// StarSpot (星点评) review data: shops, where they are, reviews and reviewers, read once at startup from every *.tsv in
// Data\SFSE\Plugins\PhoneTest\reviews\ (format: defaults/reviews/README.txt). Immutable after Load, so the UI and the
// game side read it without a lock. Form IDs stay text here ("0022ED89", "MyMod.esm:000801"); the game side
// resolves them (shops.cpp).
// This file does not use CommonLibSF.
namespace Reviews
{
	// a review shows only while every check holds: one of the quest stages done (negate: none of them done)
	struct Cond
	{
		std::vector<std::string> any;  // "<quest form>:<stage>" each, as written ("a|b" in the file)
		bool                     negate = false;
	};

	struct Shop
	{
		std::string              key;
		bool                     hot = false;
		std::string              type;  // bar, food, ...
		Web::Text                name, tags, blurb;
		std::vector<std::string> refs, cells;      // merchants' placed references, the shop's cells
		std::string              chest, location;  // vendor chest reference, the cells' location ("" none)
		std::vector<int>         reviews;          // indices in Reviews(), newest first
		Web::Text                owner;            // who answers for the shop (O line); empty: "the owner"
		int                      plain = 0;        // reviews without conditions (they unlock over play time)
	};

	struct Review
	{
		int               shop = -1;
		int               author = -1;  // index in Authors()
		int               stars = 3;
		std::string       date;  // YYYY-MM-DD
		Web::Text         text;
		std::vector<Cond> conds;
		int               seq = -1;  // without conditions: its place among the shop's, oldest first (unlock order)
		std::vector<int>  replies;   // indices in Replies(), in file order
	};

	// a reply under a review (P line): the shop's owner, or another reviewer
	struct Reply
	{
		int       review = -1;
		int       who = -1;  // index in Authors(); -1 the shop's owner
		Web::Text text;
	};

	// a review the app writes when something happens in the game (T line): "buy", "sell", "theft", "assault",
	// "murder", "crime" (another crime, or one of those without templates), "broke", "closed"; "owner" / "follow"
	// answer the player's own review (stars = the rating they answer)
	struct Template
	{
		std::string              event;
		std::vector<std::string> types;  // empty: any shop
		int                      stars = 3;
		Web::Text                author, text;  // {shop} / {owner} in the text: the shop's / owner's name
		std::uint32_t            id = 0;        // stable over data updates (hash of event and text), for save files
	};

	// a sentence the player can pick for their own review (W line)
	struct Phrase
	{
		int       stars = 3;
		Web::Text text;
	};

	struct Author
	{
		std::string      en;  // the key
		Web::Text        name, title, bio;
		bool             profile = false;  // has an A line
		std::vector<int> reviews;          // newest first
		int              shops = 0;        // distinct shops reviewed
		bool             Regular() const { return profile || shops >= 3; }
	};

	// read a folder's *.tsv files in name order (clears what was loaded); a_log gets one line per problem and a summary
	void Load(const std::string& a_folder, void (*a_log)(const char*));
	// the same from text (tests, UiPreview): files in order, each { name, content }
	void LoadText(const std::vector<std::pair<std::string, std::string>>& a_files, void (*a_log)(const char*));

	const std::vector<Shop>&   Shops();
	const std::vector<Review>& All();
	const std::vector<Author>& Authors();
	const std::vector<Reply>&    Replies();
	const std::vector<Template>& Templates();
	const std::vector<Phrase>&   Phrases();
	int                        FindShop(std::string_view a_key);  // -1 none
	int                        FindTemplate(std::uint32_t a_id);  // -1 none
	// the templates of an event for a shop: those of its type first, else those for any shop; a_stars >= 1: only
	// those for that rating (owner / follow), else any
	std::vector<int> TemplatesFor(std::string_view a_event, int a_shop, int a_stars = 0);
	// a template's text for a shop, {shop} and {owner} filled in with the names in the phone's language (a_lang 0:
	// Web::Text::Get, so a language file's translations too), Chinese (1) or English (2)
	std::string Fill(const std::string& a_t, int a_shop, int a_lang);

	// the answers to the player's own review of a shop (posted a_date, at a_hours game hours; < 0 unknown: noon that
	// day): the owner 6-24 game hours on, another customer (6 times in 10) 24-60 hours on. Game hours: DayNumber * 24
	// + the hour. The same for the same review, so the app shows what the game side announced
	struct Answer
	{
		bool   owner = false;
		int    tmpl = -1;  // Templates() index
		double at = 0;     // game hours it comes
	};
	std::vector<Answer> Answers(int a_shop, int a_stars, int a_phrase, const std::string& a_date, double a_hours);

	// reviews without conditions show oldest first: at first 15% of a shop's (at least 2); with a_share of them
	constexpr double kFirstShare = 0.15;
	int              ShownAt(int a_plain, double a_share);
	// days since 1970-01-01 of a Gregorian date (a_month 1..12), of "YYYY-MM-DD" (0 when malformed), and back
	long long   DayNumber(int a_year, unsigned a_month, unsigned a_day);
	long long   DayNumber(std::string_view a_iso);
	std::string DateOf(long long a_days);

	// every distinct condition atom of all reviews ("<quest>:<stage>"), for the game side to check
	const std::vector<std::string>& Atoms();

	// "0022ED89" -> { "", 0x0022ED89 }; "MyMod.esm:000801" -> { "MyMod.esm", 0x000801 }; false when malformed
	bool SplitId(std::string_view a_text, std::string& a_plugin, unsigned& a_id);

	// type label in the current language, and icon code point
	const char* TypeName(const std::string& a_type);
	int         TypeIcon(const std::string& a_type);
}
