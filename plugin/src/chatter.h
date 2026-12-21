#pragma once

#include <cstdint>
#include <vector>

// Crewline small talk: jokes and thoughts the people the player knows post on their own, some of which the player can
// answer. A post stores the line's index (Feed::Post::tmpl), so lines are only ever added at the end of the table and
// never reordered or removed: old posts would change. Texts are Chinese + English pairs; the other languages are in
// defaults/lang (tools/lang_strings.py). This file does not use CommonLibSF.
namespace Chatter
{
	enum class Who : std::uint8_t
	{
		kCrew,          // crew and companions
		kAnyone,        // everybody
		kClose,         // companions with affection or more
		kAcquaintance,  // people met elsewhere; may use {where}, the place they were met
	};

	struct Reply
	{
		const char *zh, *en;              // what the player answers
		const char *answerZh, *answerEn;  // what the author says to that
	};

	struct Line
	{
		Who         who;
		const char *zh, *en;
		Reply       replies[2];  // zh = nullptr: the post cannot be answered
	};

	const std::vector<Line>& Lines();
	bool                     CanReply(const Line& a_line);

	// a line for an author (a_level = affinity level 0..3, a_hasWhere = {where} is known). a_used = lines of the posts
	// so far, newest first: a line comes back only after all the author could say were used, the oldest first. One the player can
	// answer is taken when neither of the last two posts was one and such a line is left. -1 if none
	int Pick(bool a_crew, int a_level, bool a_hasWhere, std::uint32_t a_seed, const std::vector<std::uint32_t>& a_used);

	// game hours until the author of post a_n answers the player's reply: 1/3 to 2, always the same for one post
	double AnswerDelay(std::uint64_t a_n);
}
