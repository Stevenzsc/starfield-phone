// StarSpot review data (src/reviews.cpp): the built-in files in defaults/reviews parse cleanly, and the format's rules
// hold (conditions, IDs, later files, dropped lines). Run from the repo root by CI.

#include "reviews.h"

#include <cstdio>
#include <cstdlib>
#include <string>

namespace
{
	int g_fail = 0;
	int g_problems = 0;

	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) {
			std::printf("FAIL: %s\n", a_what);
			++g_fail;
		}
	}

	void Log(const char* a_msg)
	{
		std::printf("%s\n", a_msg);
		if (std::string(a_msg).find(" line ") != std::string::npos) ++g_problems;
	}
}

int main(int argc, char** argv)
{
	const std::string dir = argc > 1 ? argv[1] : "defaults/reviews";

	// the built-in data: no problem lines, every shop has reviews and a place, hot shops 30 or more
	Reviews::Load(dir, Log);
	Check(g_problems == 0, "built-in files have no problem lines");
	Check(Reviews::Shops().size() >= 90, "at least 90 built-in shops");
	for (const auto& s : Reviews::Shops()) {
		if (s.reviews.size() < 10 || s.refs.empty() || (s.hot && s.reviews.size() < 30)) {
			std::printf("shop %s: %zu reviews, %zu merchants\n", s.key.c_str(), s.reviews.size(), s.refs.size());
			Check(false, "shop has enough reviews and merchants");
		}
	}
	for (const auto& a : Reviews::Atoms()) {
		std::string plugin;
		unsigned    id = 0;
		Check(Reviews::SplitId(a.substr(0, a.rfind(':')), plugin, id) && id, "condition atoms name a form");
	}

	// the format
	g_problems = 0;
	Reviews::LoadText({ { "a.tsv",
		"# comment\n"
		"S\tK1\thot\tbar\t甲\tA\tt\tt\tb\tb\n"
		"M\tK1\t0000AAAA,MyMod.esm:000801\t-\t0000BBBB\t-\n"
		"R\tK1\t5\t2330-01-02\t人\tPerson\t好\tGood\n"
		"R\tK1\t1\t2330-01-03\t人\tPerson\t坏\tBad\t000D249B:100|000D249B:300,!000D249B:200\n"
		"R\tK1\t6\t2330-01-03\t人\tPerson\tx\tx\n"            // bad stars
		"R\tK1\t3\t2330-13-03\t人\tPerson\tx\tx\n"            // bad date
		"R\tNOPE\t3\t2330-01-03\t人\tPerson\tx\tx\n"         // no S line: dropped
		"R\tK1\t3\t2330-01-04\t人\tPerson\tx\tx\tquest\n" },  // bad condition
		{ "b.tsv",
			"S\tK1\tnormal\tfood\t乙\tB\tt\tt\tb\tb\r\n"  // a later file renames the shop (CRLF too)
			"A\tPerson\t人\t头衔\tTitle\t简介\tBio\n" } },
		Log);
	Check(Reviews::Shops().size() == 1, "one shop");
	const auto& s = Reviews::Shops()[0];
	Check(s.name.en == "B" && !s.hot && s.type == "food", "later S line replaces");
	Check(s.refs.size() == 2 && s.chest == "0000BBBB" && s.cells.empty() && s.location.empty(), "M line");
	Check(s.reviews.size() == 2, "two valid reviews");
	Check(Reviews::All()[std::size_t(s.reviews[0])].date == "2330-01-03", "newest first");
	Check(Reviews::All()[std::size_t(s.reviews[0])].conds.size() == 2 && Reviews::All()[std::size_t(s.reviews[0])].conds[1].negate, "conditions");
	Check(Reviews::All()[std::size_t(s.reviews[0])].conds[0].any.size() == 2, "either stage");
	Check(Reviews::Atoms().size() == 3, "distinct atoms");
	Check(g_problems == 3, "three problem lines reported");
	Check(Reviews::Authors().size() >= 1 && Reviews::Authors()[0].profile && Reviews::Authors()[0].Regular(), "profile");
	std::string plugin;
	unsigned    id = 0;
	Check(Reviews::SplitId("MyMod.esm:000801", plugin, id) && plugin == "MyMod.esm" && id == 0x801, "plugin id");
	Check(!Reviews::SplitId("XYZ", plugin, id) && !Reviews::SplitId(":12", plugin, id), "bad ids");

	std::printf(g_fail ? "%d checks failed\n" : "all checks passed\n", g_fail);
	return g_fail ? 1 : 0;
}
