// LedgerTest: the bank ledger's branch and segment logic (src/ledger.cpp) on scripted save loads. Run by CI.
//   LedgerTest.exe <scratch dir>     exit code 0 = all checks passed

#include "ledger.h"

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
	int g_failed = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("%s  %s\n", a_ok ? "ok  " : "FAIL", a_what);
		if (!a_ok) ++g_failed;
	}

	std::vector<long long> Balances(std::size_t a_n = 100)
	{
		std::vector<long long> out;
		for (const auto& e : Ledger::Recent(0, a_n)) out.push_back(e.balance);
		return out;
	}

	bool Same(const std::vector<long long>& a, const std::vector<long long>& b) { return a == b; }

	void Obs(double h, long long c, bool jump = false) { Ledger::Observe(h, c, jump, "d", "p"); }
}

int main(int argc, char** argv)
{
	namespace fs = std::filesystem;
	const fs::path dir = fs::path(argc > 1 ? argv[1] : "ledger-test") / "CHAR";
	std::error_code ec;
	fs::remove_all(dir.parent_path(), ec);
	Ledger::SetLog([](const char* a_msg) { std::printf("  log: %s\n", a_msg); });

	// a new game: opening entry, then two changes
	Ledger::Open(dir, dir.parent_path() / "none.tsv", "x");
	Obs(10, 1000, true);
	Obs(11, 1200);
	Obs(12, 900);
	Check(Ledger::CurrentBranch() == 1 && Ledger::Branches().size() == 1, "new game: branch 1");
	Check(Same(Balances(), { 900, 1200, 1000 }), "new game: 3 entries");

	// load an older save (game time 11, 1200): fork after the 1200 entry
	Obs(11, 1200, true);
	Check(Ledger::CurrentBranch() == 2 && Ledger::Branches()[1].parent == 1 && Ledger::Branches()[1].forkSeq == 2,
		"older save: branch 2 forks at #2");
	Obs(11.5, 1500);
	Check(Same(Balances(), { 1500, 1200, 1000 }), "branch 2 timeline leaves out the abandoned 900");
	auto t = Ledger::Sum();
	Check(t.in == 500 && t.out == 0 && t.count == 3, "branch 2 totals: in 500, 3 entries");

	// quick load of the newest save: the branch goes on
	Obs(11.6, 1500, true);
	Check(Ledger::CurrentBranch() == 2 && Ledger::Branches().size() == 2, "quick load of the newest save: still branch 2");

	// sleep (clock jumps forward, same balance): still the same branch
	Obs(20, 1500, true);
	Check(Ledger::CurrentBranch() == 2 && Ledger::Branches().size() == 2, "sleep: still branch 2");

	// back to the abandoned future (game time 12, 900 = branch 1's tip): branch 1 again
	Obs(12.5, 900, true);
	Check(Ledger::CurrentBranch() == 1 && Ledger::Branches().size() == 2, "the first save's tip: back on branch 1");
	Check(Same(Balances(), { 900, 1200, 1000 }), "branch 1 timeline");

	// a save whose balance matches nothing: fork at the newest earlier entry with a correction
	Obs(11.55, 1700, true);
	Check(Ledger::CurrentBranch() == 3 && Ledger::Branches()[2].parent == 2, "unmatched balance: branch 3 off branch 2");
	auto r = Ledger::Recent(0, 1);
	Check(!r.empty() && r[0].load && r[0].delta == 200 && r[0].balance == 1700, "correction entry +200 (not a transaction)");
	t = Ledger::Sum();
	Check(t.in == 500 && t.out == 0, "correction not counted as income");

	// a save older than any record: a new root branch
	Obs(5, 300, true);
	Check(Ledger::CurrentBranch() == 4 && Ledger::Branches()[3].parent == 0, "older than any record: root branch 4");

	// reopen (next game session): state comes back from the files
	Obs(5.5, 350);
	Ledger::Open(dir, dir.parent_path() / "none.tsv", "x");
	Check(Ledger::Branches().size() == 4, "reopen: 4 branches");
	Obs(6, 350, true);
	Check(Ledger::CurrentBranch() == 4 && Ledger::Branches().size() == 4, "reopen: continues branch 4");

	// many entries: segments roll; totals and paging across segments match a brute-force count
	long long bal = 350, in = 50, out = 0;  // branch 4 so far: +50
	for (int i = 0; i < 4500; ++i) {
		const long long d = (i % 3 == 0) ? -7 : 11;
		bal += d;
		(d > 0 ? in : out) += d;
		Obs(6 + 0.01 * (i + 1), bal);
	}
	Check(Ledger::Segments() >= 3, "4500 entries: at least 3 segments");
	t = Ledger::Sum();
	Check(t.in == in && t.out == out && t.count == 4502, "totals across sealed segments");
	auto page = Ledger::Recent(4400, 200);
	Check(page.size() == 102 && page.back().balance == 300, "paging reaches the branch's first entry");

	// reopen after rolling: the index gives the same totals
	Ledger::Open(dir, dir.parent_path() / "none.tsv", "x");
	Obs(6 + 0.01 * 4500, bal, true);
	t = Ledger::Sum();
	Check(Ledger::CurrentBranch() == 4 && t.in == in && t.out == out && t.count == 4502, "reopen after rolling: same totals");

	// fork inside a sealed segment: totals cut at the fork point
	const auto old = Ledger::Recent(3000, 1);  // an entry in an old segment
	Obs(old[0].hours, old[0].balance, true);
	Check(Ledger::CurrentBranch() == 5 && Ledger::Branches()[4].forkSeq == old[0].seq, "fork inside a sealed segment");
	t = Ledger::Sum();
	Check(t.count == 4502 - 3000, "totals cut at the fork point");

	// import of the old single-file ledger
	const fs::path legacy = dir.parent_path() / "PhoneBank.tsv";
	{
		std::FILE* f = std::fopen(legacy.string().c_str(), "wb");
		std::fputs("Alex\td1\t0\t100\tp\t\t0\nBo\td1\t0\t5\tp\t\t0\nAlex\td2\t50\t150\tp\t\t0\n", f);
		std::fclose(f);
	}
	Ledger::Open(dir.parent_path() / "ALEX", legacy, "Alex");
	Check(Ledger::Branches().size() == 1, "import: branch 1");
	Obs(100, 150, true);
	Check(Ledger::CurrentBranch() == 2 && Same(Balances(), { 150, 150, 100 }), "import: next session continues after it");

	std::printf("%s (%d failed)\n", g_failed ? "FAILED" : "PASSED", g_failed);
	return g_failed ? 1 : 0;
}
