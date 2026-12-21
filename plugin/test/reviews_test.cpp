// StarSpot review data (src/reviews.cpp): the built-in files in defaults/reviews parse cleanly, and the format's rules
// hold (conditions, IDs, later files, dropped lines). Run from the repo root by CI.

#include "lang.h"
#include "reviews.h"
#include "ssnn.h"
#include "web.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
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

	// owners, replies, templates, phrases; unlock order
	g_problems = 0;
	Reviews::LoadText({ { "c.tsv",
		"S\tK2\tnormal\tbar\t丙\tC\tt\tt\tb\tb\n"
		"O\tK2\t老板\tBoss\n"
		"R\tK2\t2\t2330-01-01\t甲\tAnn\t旧\tOld\n"
		"R\tK2\t4\t2330-02-01\t乙\tBob\t新\tNew\n"
		"R\tK2\t3\t2330-03-01\t甲\tAnn\t条件\tCond\t000D249B:100\n"
		"P\tK2\tAnn\towner\t-\t谢谢\tThanks\n"
		"P\tK2\tBob\tAnn\t甲\t同意\tAgreed\n"
		"P\tK2\tNobody\towner\t-\tx\tx\n"  // no such review
		"T\tbuy\tbar,cafe\t4\t客\tGuest\t在{shop}买了\tBought at {shop}\n"
		"T\tbuy\t*\t3\t客2\tGuest2\t{owner}笑了\t{owner} smiled\n"
		"T\tsell\tfood\t3\t客3\tGuest3\tx\tx\n"
		"T\tdance\t*\t3\t客\tGuest\tx\tx\n"  // unknown event
		"T\towner\t*\t2\t-\t-\t抱歉\tSorry\n"
		"W\t5\t很好\tGreat\n"
		"W\t0\tx\tx\n" } },  // bad stars
		Log);
	const auto& k2 = Reviews::Shops()[0];
	Check(k2.owner.en == "Boss" && k2.plain == 2, "owner, plain reviews");
	const auto& olde = Reviews::All()[std::size_t(k2.reviews[2])];
	const auto& newe = Reviews::All()[std::size_t(k2.reviews[1])];
	Check(olde.seq == 0 && newe.seq == 1 && Reviews::All()[std::size_t(k2.reviews[0])].seq == -1, "unlock order oldest first");
	Check(Reviews::Replies().size() == 2 && newe.replies.size() == 1 && Reviews::Replies()[std::size_t(newe.replies[0])].who >= 0, "reviewer reply");
	// Ann has two reviews: the reply goes under the newest (the conditional one)
	Check(Reviews::All()[std::size_t(k2.reviews[0])].replies.size() == 1 && Reviews::Replies()[0].who == -1, "owner reply under the newest");
	Check(Reviews::Templates().size() == 4 && Reviews::Phrases().size() == 1, "templates, phrases");
	Check(Reviews::TemplatesFor("buy", 0).size() == 2 && Reviews::TemplatesFor("sell", 0).empty(), "templates by shop type");
	Check(Reviews::TemplatesFor("owner", 0, 2).size() == 1 && Reviews::TemplatesFor("owner", 0, 5).empty(), "templates by stars");
	Check(Reviews::FindTemplate(Reviews::Templates()[1].id) == 1 && Reviews::Templates()[0].id != Reviews::Templates()[1].id, "template ids");
	Check(Reviews::Fill("{owner} @ {shop}", 0, 2) == "Boss @ C" && Reviews::Fill("{shop}", 0, 1) == "丙", "fill names");
	Check(g_problems == 3, "bad reply, event, phrase reported");

	// the first reviews that show, and calendar days
	Check(Reviews::ShownAt(40, Reviews::kFirstShare) == 6 && Reviews::ShownAt(5, Reviews::kFirstShare) == 2 && Reviews::ShownAt(1, 0.15) == 1, "first share");
	Check(Reviews::ShownAt(40, 1.0) == 40 && Reviews::ShownAt(40, 0.5) == 20, "share");
	Check(Reviews::DayNumber(1970, 1, 1) == 0 && Reviews::DayNumber("2000-03-01") - Reviews::DayNumber("2000-02-28") == 2, "day numbers");
	Check(Reviews::DayNumber("2330-03-01") - Reviews::DayNumber("2330-02-28") == 1 && Reviews::DayNumber("bad") == 0, "no 31-day months");
	Check(Reviews::DateOf(Reviews::DayNumber("2330-12-31") + 1) == "2331-01-01" && Reviews::DateOf(Reviews::DayNumber("2332-02-29")) == "2332-02-29", "dates back");

	// kinds of crime: their own events, IDs as when they were all "crime"; answers to the player's review come later
	Reviews::LoadText({ { "d.tsv",
		"S\tK3\tnormal\tbar\t丁\tD\tt\tt\tb\tb\n"
		"T\ttheft\t*\t2\t甲\tA\t偷\tStole\n"
		"T\towner\t*\t4\t-\t-\t谢\tThanks\n"
		"T\tfollow\t*\t4\t乙\tB\t同感\tSame\n" } },
		Log);
	Check(Reviews::Templates().size() == 3 && Reviews::Templates()[0].event == "theft", "theft event");
	const auto theftId = Reviews::Templates()[0].id;
	Reviews::LoadText({ { "e.tsv", "S\tK3\tnormal\tbar\t丁\tD\tt\tt\tb\tb\nT\tcrime\t*\t2\t甲\tA\t偷\tStole\n" } }, Log);
	Check(Reviews::Templates()[0].id == theftId, "a kind of crime keeps the crime ID");
	Reviews::LoadText({ { "d.tsv",
		"S\tK3\tnormal\tbar\t丁\tD\tt\tt\tb\tb\n"
		"T\towner\t*\t4\t-\t-\t谢\tThanks\n"
		"T\tfollow\t*\t4\t乙\tB\t同感\tSame\n" } },
		Log);
	bool ownerOk = true, followOk = true;
	int  follows = 0;
	for (int ph = 0; ph < 40; ++ph) {
		const auto ans = Reviews::Answers(0, 4, ph, "2330-05-01", 1000.0);
		const auto again = Reviews::Answers(0, 4, ph, "2330-05-01", 1000.0);
		ownerOk = ownerOk && !ans.empty() && ans[0].owner && ans[0].at >= 1006.0 && ans[0].at <= 1024.0 && again[0].at == ans[0].at;
		for (const auto& a : ans) {
			if (!a.owner) ++follows, followOk = followOk && a.at >= 1024.0 && a.at <= 1060.0;
		}
	}
	Check(ownerOk && followOk && follows > 5 && follows < 40, "answers come hours later, the same each time");
	Check(Reviews::Answers(0, 3, 0, "2330-05-01", 1000.0).empty() && Reviews::Answers(5, 4, 0, "2330-05-01", 1000.0).empty(), "no answer");
	Check(Reviews::Answers(0, 4, 0, "2330-05-01", -1)[0].at >= double(Reviews::DayNumber("2330-05-01")) * 24 + 18, "no time: noon");

	// another language: lang\<code>.tsv and the files in the folder lang\<code> (tools/review_strings.py), by the
	// Chinese text, else the English one; the first file that translates a text wins, the folder's in name order
	{
		namespace fs = std::filesystem;
		const auto langDir = fs::temp_directory_path() / "reviews_test_lang";
		fs::remove_all(langDir);
		fs::create_directories(langDir / "xx");
		fs::create_directories(langDir / "yy");
		const auto put = [](const fs::path& a_path, const char* a_text) { std::ofstream(a_path, std::ios::binary) << a_text; };
		put(langDir / "xx.tsv", "@name\tXx\n丁\tdee-main\n");
		put(langDir / "xx" / "b.tsv", "丁\tdee-b\n谢\tthanks-b\nOnly English\toe-b\n");
		put(langDir / "xx" / "a.tsv", "# comment\n谢\tthanks-a\n店主\tboss-a\n");
		put(langDir / "yy" / "s.tsv", "丁\tdee-yy\n");
		// SSNN news by string ID (tools/ssnn_strings.py); a 60-letter Cyrillic sentence fits, a 100-letter one is cut
		std::string words60, words100;
		for (int i = 0; i < 60; ++i) words60 += "Ж";
		for (int i = 0; i < 100; ++i) words100 += "Ж";
		put(langDir / "xx" / "ssnn.tsv", ("@ssnn:000258B2\t" + words60 + ". Two.\tOne. Two.\n@ssnn:000258B3\t" + words100 +
			"\tLong\n@ssnn:000258B4\t\tUntranslated\n").c_str());
		Lang::Init(langDir.string().c_str());
		Lang::SetMode(Lang::ModeOf("xx"));
		Check(Lang::Code() == "xx" && Lang::ModeName(Lang::Mode()) == std::string("Xx"), "language from file and folder");
		Check(Web::Text{ "丁", "D", {} }.Get() == "dee-main" && Web::Text{ "谢", "Thanks", {} }.Get() == "thanks-a", "file first, then folder files by name");
		Check(Web::Text{ "", "Only English", {} }.Get() == "oe-b" && Web::Text{ "无", "None", {} }.Get() == "None", "English key, fallback");
		Check(Reviews::Fill("{owner} @ {shop}", 0, 0) == "boss-a @ dee-main" && Reviews::Fill("{shop}", 0, 2) == "D", "fill in the language");
		Ssnn::Story story;
		story.lines = { 0x258B4, 0x258B2 };
		Check(Ssnn::Line(0x258B2) == words60 + ". Two." && Ssnn::Line(0x258B4).empty(), "news line by string ID, an empty one is not translated");
		Check(Ssnn::Headline(story) == words60 + ".", "Cyrillic headline is not cut");
		story.lines = { 0x258B3 };
		Check(Ssnn::Headline(story) == words100.substr(0, 87 * 2) + "…", "long Cyrillic headline is cut between characters");
		Lang::SetMode(Lang::ModeOf("yy"));
		Check(Ssnn::Line(0x258B2).empty(), "news translation belongs to its language");
		Check(Lang::Code() == "yy" && Web::Text{ "丁", "D", {} }.Get() == "dee-yy", "a language with only a folder");
		Lang::SetMode(2);
		fs::remove_all(langDir);
	}

	std::printf(g_fail ? "%d checks failed\n" : "all checks passed\n", g_fail);
	return g_fail ? 1 : 0;
}
