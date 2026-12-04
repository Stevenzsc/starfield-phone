#pragma once

#include "web.h"

#include <cstddef>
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
	};

	struct Review
	{
		int               shop = -1;
		int               author = -1;  // index in Authors()
		int               stars = 3;
		std::string       date;  // YYYY-MM-DD
		Web::Text         text;
		std::vector<Cond> conds;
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
	int                        FindShop(std::string_view a_key);  // -1 none

	// every distinct condition atom of all reviews ("<quest>:<stage>"), for the game side to check
	const std::vector<std::string>& Atoms();

	// "0022ED89" -> { "", 0x0022ED89 }; "MyMod.esm:000801" -> { "MyMod.esm", 0x000801 }; false when malformed
	bool SplitId(std::string_view a_text, std::string& a_plugin, unsigned& a_id);

	// type label in the current language, and icon code point
	const char* TypeName(const std::string& a_type);
	int         TypeIcon(const std::string& a_type);
}
