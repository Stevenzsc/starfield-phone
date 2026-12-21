// Crewline (src/feed.cpp, src/chatter.cpp): the small talk table is complete, lines do not repeat early, and the
// player's replies are stored, found and left out of the feed.

#include "chatter.h"
#include "feed.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>

namespace
{
	int g_fail = 0;

	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAIL: %s\n", a_what);
			++g_fail;
		}
	}
}

int main(int argc, char** argv)
{
	namespace fs = std::filesystem;
	const auto& lines = Chatter::Lines();
	std::set<std::string> texts;
	std::size_t replyable = 0;
	bool        complete = true;
	for (const auto& l : lines) {
		texts.insert(l.zh);
		complete = complete && *l.zh && *l.en;
		if (std::string(l.zh).find("{where}") != std::string::npos) complete = complete && l.who == Chatter::Who::kAcquaintance;
		if (!Chatter::CanReply(l)) continue;
		++replyable;
		for (const auto& r : l.replies) complete = complete && r.zh && r.en && r.answerZh && r.answerEn;
	}
	Check(lines.size() >= 200 && texts.size() == lines.size(), "200 different lines");
	Check(replyable >= 50 && complete, "replies come in pairs with answers");

	// nothing repeats before everything the author can say was said; then the oldest comes back
	for (int kind = 0; kind < 3; ++kind) {
		const bool crew = kind > 0;
		const int  level = kind == 2 ? 3 : 0;
		std::size_t can = 0;
		for (const auto& l : lines) {
			can += l.who == Chatter::Who::kAnyone || (crew ? l.who == Chatter::Who::kCrew || (level >= 2 && l.who == Chatter::Who::kClose) :
			                                                  l.who == Chatter::Who::kAcquaintance);
		}
		std::vector<std::uint32_t> used;
		std::set<int>              seen;
		for (std::size_t i = 0; i < can; ++i) {
			const int n = Chatter::Pick(crew, level, true, std::uint32_t(i * 2654435761u), used);
			seen.insert(n);
			used.insert(used.begin(), std::uint32_t(n));
		}
		Check(seen.size() == can && !seen.contains(-1), "no early repeats");
		Check(Chatter::Pick(crew, level, true, 7, used) == int(used.back()), "the oldest line comes back first");
	}
	{  // two posts without replies: the next one has them, while the author has such lines left
		std::vector<std::uint32_t> plain;
		for (std::size_t i = 0; i < lines.size() && plain.size() < 2; ++i) {
			if (!Chatter::CanReply(lines[i])) plain.push_back(std::uint32_t(i));
		}
		for (std::uint32_t seed = 0; seed < 300; ++seed) {
			for (const bool crew : { false, true }) {
				const int n = Chatter::Pick(crew, 0, true, seed, plain);
				if (n < 0 || !Chatter::CanReply(lines[std::size_t(n)])) Check(false, "every third post can be answered");
			}
		}
	}
	for (std::uint32_t seed = 0; seed < 300; ++seed) {
		const int n = Chatter::Pick(false, 0, false, seed, {});
		if (n < 0 || std::string(lines[std::size_t(n)].zh).find("{where}") != std::string::npos) Check(false, "no {where} without a place");
	}

	const fs::path dir = argc > 1 ? argv[1] : "feed-scratch";
	fs::remove_all(dir);
	Feed::Open(dir);
	auto add = [](const char* a_kind, double a_hours, std::uint32_t a_tmpl, std::string a_a) {
		Feed::Post p;
		p.kind = a_kind;
		p.hours = a_hours;
		p.author = 0x14;
		p.authorName = "Sarah";
		p.tmpl = a_tmpl;
		p.a = std::move(a_a);
		Feed::Add(p);
	};
	{  // an answer takes 20 minutes to 2 hours, not the same for every post
		double lo = 99, hi = 0;
		for (std::uint64_t n = 1; n <= 2000; ++n) {
			const double d = Chatter::AnswerDelay(n);
			lo = std::min(lo, d), hi = std::max(hi, d);
			if (d != Chatter::AnswerDelay(n)) Check(false, "the delay of a post is fixed");
		}
		Check(lo >= 0.33 && lo < 0.5 && hi > 1.8 && hi <= 2.0, "answer delay range");
	}
	{  // the robot flag: added to a known person, kept, read back; a line without it (before 1.5.3) is no robot
		{
			std::ofstream old(dir / "people.tsv", std::ios::binary | std::ios::trunc);
			old << "20\tSarah\tShip\t\t1\n21\tVasco\tShip\t\t1\n";
		}
		Feed::Open(dir);
		Check(Feed::FindPerson(21) && !Feed::FindPerson(21)->robot, "people.tsv without the robot column");
		Feed::Person vasco = *Feed::FindPerson(21);
		vasco.robot = true;
		Check(!Feed::Meet(vasco), "a known person is not new");
		vasco.robot = false;
		Feed::Meet(vasco);
		Feed::Open(dir);
		Check(Feed::FindPerson(21) && Feed::FindPerson(21)->robot && Feed::FindPerson(21)->crew, "the robot flag is kept");
		Check(Feed::FindPerson(20) && !Feed::FindPerson(20)->robot, "nobody else is a robot");
	}
	add("chat", 10, 3, "");
	add("daily0", 11, 1, "");
	add("chat", 20, 5, "");
	add("reply", 21, 1, "1");
	for (int pass = 0; pass < 2; ++pass) {  // as written, then read back from the file
		if (pass) Feed::Open(dir);
		Check(Feed::Recent(10, 0, 100).size() == 3, "a reply is not a post");
		Check(Feed::LastHours("chat") == 20 && Feed::LastHours("chat", 15) == 10 && Feed::LastHours("chat", 5) == -1, "last chat up to a time");
		Check(Feed::Used("chat") == std::vector<std::uint32_t>{ 5, 3 }, "used lines, newest first");
		Check(Feed::FindPost(1) && Feed::FindPost(1)->tmpl == 3 && !Feed::FindPost(4) && !Feed::FindPost(99), "find a post");
		const auto* r = Feed::ReplyTo(1, 100);
		Check(r && r->tmpl == 1 && !Feed::ReplyTo(1, 20) && !Feed::ReplyTo(3, 100), "the reply to a post, not from a later save");
	}
	Feed::Close();
	fs::remove_all(dir);

	std::printf(g_fail ? "%d checks failed\n" : "all checks passed\n", g_fail);
	return g_fail ? 1 : 0;
}
