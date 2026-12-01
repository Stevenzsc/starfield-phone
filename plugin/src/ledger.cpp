// Bank ledger: segment files, summary index, timeline branches. See ledger.h.
//
//   seg-NNNNN.tsv   seq \t branch \t hours \t delta \t balance \t load \t date \t place \t what
//   index.tsv       segment \t branch \t firstSeq \t lastSeq \t count \t in \t out \t lastBalance \t lastHours
//   branches.tsv    id \t parent \t forkSeq \t hours \t balance \t date \t note

#include "ledger.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <map>
#include <optional>

namespace
{
	namespace fs = std::filesystem;
	using Ledger::Branch;
	using Ledger::Entry;

	void (*g_log)(const char*) = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	// one sealed segment's part of one branch
	struct Row
	{
		std::uint32_t segment = 0, branch = 0;
		std::uint64_t first = 0, last = 0;
		std::size_t   count = 0;
		long long     in = 0, out = 0, lastBalance = 0;
		double        lastHours = -1;
	};

	fs::path                                    g_dir;
	bool                                        g_open = false;
	std::vector<Branch>                         g_branches;  // id = index + 1
	std::vector<Row>                            g_index;
	std::uint32_t                               g_segment = 1;  // the open segment
	std::vector<Entry>                          g_seg;          // its entries
	std::map<std::uint32_t, std::vector<Entry>> g_cache;        // sealed segments read back
	std::map<std::uint32_t, Entry>              g_tips;         // last entry of every branch
	std::uint64_t                               g_nextSeq = 1;
	std::uint32_t                               g_cur = 0;      // current branch, 0 until the first Observe
	long long                                   g_last = 0;     // balance of the last observation

	std::vector<std::string> Split(const std::string& a_line)
	{
		std::vector<std::string> out(1);
		for (char ch : a_line) {
			if (ch == '\t') out.emplace_back();
			else if (ch != '\r') out.back() += ch;
		}
		return out;
	}

	std::string Clean(std::string a_s)
	{
		for (auto& ch : a_s) {
			if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
		}
		return a_s;
	}

	long long   Ll(const std::string& a_s) { return std::atoll(a_s.c_str()); }
	std::uint64_t U64(const std::string& a_s) { return std::strtoull(a_s.c_str(), nullptr, 10); }
	double      Dbl(const std::string& a_s) { return std::atof(a_s.c_str()); }

	fs::path SegPath(std::uint32_t a_no)
	{
		char name[32];
		std::snprintf(name, sizeof(name), "seg-%05u.tsv", a_no);
		return g_dir / name;
	}

	std::vector<Entry> ReadSegment(std::uint32_t a_no)
	{
		std::vector<Entry> out;
		std::ifstream      in(SegPath(a_no), std::ios::binary);
		for (std::string line; std::getline(in, line);) {
			const auto f = Split(line);
			if (f.size() < 9) continue;
			Entry e;
			e.seq = U64(f[0]);
			e.branch = std::uint32_t(U64(f[1]));
			e.hours = Dbl(f[2]);
			e.delta = Ll(f[3]);
			e.balance = Ll(f[4]);
			e.load = f[5] == "1";
			e.date = f[6];
			e.place = f[7];
			e.what = f[8];
			if (e.seq && e.branch) out.push_back(std::move(e));
		}
		return out;
	}

	const std::vector<Entry>& Segment(std::uint32_t a_no)
	{
		if (a_no == g_segment) return g_seg;
		auto it = g_cache.find(a_no);
		if (it == g_cache.end()) {
			if (g_cache.size() >= 4) g_cache.erase(g_cache.begin());
			it = g_cache.emplace(a_no, ReadSegment(a_no)).first;
		}
		return it->second;
	}

	void WriteEntry(const Entry& a_e)
	{
		std::ofstream out(SegPath(g_segment), std::ios::binary | std::ios::app);
		char          hours[32];
		std::snprintf(hours, sizeof(hours), "%.4f", a_e.hours);
		out << a_e.seq << '\t' << a_e.branch << '\t' << hours << '\t' << a_e.delta << '\t' << a_e.balance << '\t'
			<< (a_e.load ? 1 : 0) << '\t' << Clean(a_e.date) << '\t' << Clean(a_e.place) << '\t' << Clean(a_e.what) << '\n';
	}

	void WriteRow(const Row& a_r)
	{
		std::ofstream out(g_dir / "index.tsv", std::ios::binary | std::ios::app);
		char          hours[32];
		std::snprintf(hours, sizeof(hours), "%.4f", a_r.lastHours);
		out << a_r.segment << '\t' << a_r.branch << '\t' << a_r.first << '\t' << a_r.last << '\t' << a_r.count << '\t'
			<< a_r.in << '\t' << a_r.out << '\t' << a_r.lastBalance << '\t' << hours << '\n';
	}

	void WriteBranch(const Branch& a_b)
	{
		std::ofstream out(g_dir / "branches.tsv", std::ios::binary | std::ios::app);
		char          hours[32];
		std::snprintf(hours, sizeof(hours), "%.4f", a_b.hours);
		out << a_b.id << '\t' << a_b.parent << '\t' << a_b.forkSeq << '\t' << hours << '\t' << a_b.balance << '\t'
			<< Clean(a_b.date) << '\t' << Clean(a_b.note) << '\n';
	}

	// close the open segment: its per-branch summaries go to the index, the next segment starts empty
	void Seal()
	{
		std::map<std::uint32_t, Row> rows;
		for (const auto& e : g_seg) {
			auto& r = rows[e.branch];
			if (!r.count) r.segment = g_segment, r.branch = e.branch, r.first = e.seq;
			r.last = e.seq;
			++r.count;
			if (!e.load) (e.delta > 0 ? r.in : r.out) += e.delta;
			r.lastBalance = e.balance;
			r.lastHours = e.hours;
		}
		for (const auto& [b, r] : rows) {
			WriteRow(r);
			g_index.push_back(r);
		}
		if (g_cache.size() >= 4) g_cache.erase(g_cache.begin());
		g_cache[g_segment] = std::move(g_seg);
		g_seg.clear();
		++g_segment;
		Log("ledger: segment %u sealed (%zu branches); now writing segment %u", g_segment - 1, rows.size(), g_segment);
	}

	void Append(Entry a_e)
	{
		a_e.seq = g_nextSeq++;
		WriteEntry(a_e);
		g_tips[a_e.branch] = a_e;
		g_seg.push_back(std::move(a_e));
		if (g_seg.size() >= Ledger::kSegmentLines) Seal();
	}

	std::uint32_t NewBranch(std::uint32_t a_parent, std::uint64_t a_forkSeq, double a_hours, long long a_balance,
		const std::string& a_date, const std::string& a_note)
	{
		Branch b;
		b.id = std::uint32_t(g_branches.size() + 1);
		b.parent = a_parent;
		b.forkSeq = a_forkSeq;
		b.hours = a_hours;
		b.balance = a_balance;
		b.date = a_date;
		b.note = a_note;
		WriteBranch(b);
		g_branches.push_back(b);
		Log("ledger: branch %u (parent %u at #%llu, %s)", b.id, a_parent, (unsigned long long)a_forkSeq, a_note.c_str());
		return b.id;
	}

	// (branch, last seq that belongs to the current timeline), current branch first
	std::vector<std::pair<std::uint32_t, std::uint64_t>> Lineage()
	{
		std::vector<std::pair<std::uint32_t, std::uint64_t>> out;
		std::uint32_t b = g_cur;
		std::uint64_t cut = std::numeric_limits<std::uint64_t>::max();
		for (int guard = 0; b && b <= g_branches.size() && guard < 4096; ++guard) {
			out.emplace_back(b, cut);
			const auto& br = g_branches[b - 1];
			cut = br.forkSeq;
			b = br.parent;
		}
		return out;
	}

	bool OnLine(const std::vector<std::pair<std::uint32_t, std::uint64_t>>& a_line, std::uint32_t a_branch, std::uint64_t a_seq)
	{
		for (const auto& [b, cut] : a_line) {
			if (b == a_branch) return a_seq <= cut;
		}
		return false;
	}

	// entries a jump at game time a_hours can attach to: every branch tip, the last entry of every index row, the open
	// segment, and for each branch the first sealed segment whose part of it reaches past a_hours (game time grows
	// along a branch, so the newest entry at or before a_hours is there or at the end of the row before it)
	template <class F>
	void ForCandidates(double a_hours, F&& a_f)
	{
		for (const auto& [b, e] : g_tips) a_f(e);
		for (const auto& e : g_seg) a_f(e);
		std::map<std::uint32_t, std::uint32_t> spanning;  // branch -> segment
		for (const auto& r : g_index) {
			Entry e;
			e.seq = r.last;
			e.branch = r.branch;
			e.hours = r.lastHours;
			e.balance = r.lastBalance;
			a_f(e);
			if (r.lastHours >= a_hours) spanning.try_emplace(r.branch, r.segment);
		}
		std::vector<std::uint32_t> segs;
		for (const auto& [b, seg] : spanning) {
			if (std::find(segs.begin(), segs.end(), seg) == segs.end()) segs.push_back(seg);
		}
		for (const auto seg : segs) {
			for (const auto& e : Segment(seg)) a_f(e);
		}
	}

	void Import(const fs::path& a_legacy, const std::string& a_name)
	{
		std::ifstream in(a_legacy, std::ios::binary);
		if (!in) return;
		std::uint32_t branch = 0;
		std::size_t   n = 0;
		for (std::string line; std::getline(in, line);) {
			const auto f = Split(line);  // name, date, delta, balance, place, what, load
			if (f.size() < 7 || f[0] != a_name) continue;
			if (!branch) branch = NewBranch(0, 0, -1, Ll(f[3]), f[1], "导入的旧记录");
			Entry e;
			e.branch = branch;
			e.date = f[1];
			e.delta = Ll(f[2]);
			e.balance = Ll(f[3]);
			e.place = f[4];
			e.what = f[5];
			e.load = f[6] == "1";
			Append(std::move(e));
			++n;
		}
		if (n) Log("ledger: imported %zu entries of '%s' from the old ledger", n, a_name.c_str());
	}
}

namespace Ledger
{
	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	void Open(const fs::path& a_dir, const fs::path& a_legacy, const std::string& a_legacyName)
	{
		g_dir = a_dir;
		g_open = false;
		g_branches.clear();
		g_index.clear();
		g_seg.clear();
		g_cache.clear();
		g_tips.clear();
		g_segment = 1;
		g_nextSeq = 1;
		g_cur = 0;
		g_last = 0;
		std::error_code ec;
		fs::create_directories(g_dir, ec);
		if (!fs::is_directory(g_dir, ec)) {
			Log("ledger: cannot create the folder");
			return;
		}
		g_open = true;
		{
			std::ifstream in(g_dir / "branches.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				const auto f = Split(line);
				if (f.size() < 7) continue;
				Branch b;
				b.id = std::uint32_t(U64(f[0]));
				b.parent = std::uint32_t(U64(f[1]));
				b.forkSeq = U64(f[2]);
				b.hours = Dbl(f[3]);
				b.balance = Ll(f[4]);
				b.date = f[5];
				b.note = f[6];
				if (b.id == g_branches.size() + 1) g_branches.push_back(std::move(b));  // ids are written in order
			}
		}
		{
			std::ifstream in(g_dir / "index.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				const auto f = Split(line);
				if (f.size() < 9) continue;
				Row r;
				r.segment = std::uint32_t(U64(f[0]));
				r.branch = std::uint32_t(U64(f[1]));
				r.first = U64(f[2]);
				r.last = U64(f[3]);
				r.count = std::size_t(U64(f[4]));
				r.in = Ll(f[5]);
				r.out = Ll(f[6]);
				r.lastBalance = Ll(f[7]);
				r.lastHours = Dbl(f[8]);
				g_index.push_back(r);
				g_segment = std::max(g_segment, r.segment + 1);
				g_nextSeq = std::max(g_nextSeq, r.last + 1);
				auto& tip = g_tips[r.branch];
				if (r.last > tip.seq) {  // a tip from the index: balance and time only
					tip = {};
					tip.seq = r.last;
					tip.branch = r.branch;
					tip.balance = r.lastBalance;
					tip.hours = r.lastHours;
				}
			}
		}
		// a segment written past the index (sealed but not indexed: the game quit during Seal) is still the open one
		g_seg = ReadSegment(g_segment);
		for (const auto& e : g_seg) {
			g_nextSeq = std::max(g_nextSeq, e.seq + 1);
			g_tips[e.branch] = e;
		}
		if (g_branches.empty() && g_seg.empty() && g_index.empty()) Import(a_legacy, a_legacyName);
		Log("ledger: %s: %zu branches, %u segments, next #%llu", reinterpret_cast<const char*>(fs::path(g_dir).filename().u8string().c_str()), g_branches.size(),
			g_segment, (unsigned long long)g_nextSeq);
	}

	bool IsOpen() { return g_open; }

	std::string Folder()
	{
		const auto u8 = g_dir.u8string();
		return std::string(u8.begin(), u8.end());
	}

	bool Observe(double a_hours, long long a_credits, bool a_jump, const std::string& a_date, const std::string& a_place,
		const std::string& a_what)
	{
		if (!g_open) return false;
		if (g_cur && !a_jump) {
			if (a_credits == g_last) return false;
			Entry e;
			e.branch = g_cur;
			e.hours = a_hours;
			e.delta = a_credits - g_last;
			e.balance = a_credits;
			e.date = a_date;
			e.place = a_place;
			e.what = a_what;
			g_last = a_credits;
			Append(std::move(e));
			return true;
		}
		// a jump: find where this game state continues
		// copies: the candidates are partly temporaries, and appending moves the open segment
		std::optional<Entry> exactE, earlierE, legacyE;
		auto                 newer = [](const std::optional<Entry>& a_have, const Entry& a_e) {
            return !a_have || a_e.hours > a_have->hours || (a_e.hours == a_have->hours && a_e.seq > a_have->seq);
		};
		ForCandidates(a_hours, [&](const Entry& a_e) {
			if (a_e.hours < 0) {
				if (!legacyE || a_e.seq > legacyE->seq) legacyE = a_e;
				return;
			}
			if (a_e.hours > a_hours + 1e-3) return;
			if (newer(earlierE, a_e)) earlierE = a_e;
			if (a_e.balance == a_credits && newer(exactE, a_e)) exactE = a_e;
		});
		const Entry* exact = exactE ? &*exactE : nullptr;        // newest entry at or before now with this balance
		const Entry* earlier = earlierE ? &*earlierE : nullptr;  // newest entry at or before now
		const Entry* legacy = legacyE ? &*legacyE : nullptr;     // newest imported entry (no game time)
		g_last = a_credits;
		const std::uint32_t was = g_cur;
		if (exact && g_tips[exact->branch].seq == exact->seq) {
			g_cur = exact->branch;  // the timeline goes on (quick load of the newest save, sleep, next session)
			if (g_cur != was) Log("ledger: back on branch %u", g_cur);
			return false;
		}
		if (exact) {
			g_cur = NewBranch(exact->branch, exact->seq, a_hours, a_credits, a_date, "");
			return false;
		}
		if (!earlier && legacy) earlier = legacy;  // only imported history: go on from its end
		if (earlier) {  // the time fits, the balance does not: fork there and note the difference
			const Entry fork = *earlier;
			g_cur = NewBranch(fork.branch, fork.seq, a_hours, a_credits, a_date, "余额对不上");
			Entry e;
			e.branch = g_cur;
			e.hours = a_hours;
			e.delta = a_credits - fork.balance;
			e.balance = a_credits;
			e.load = true;
			e.date = a_date;
			e.place = a_place;
			Append(std::move(e));
			return true;
		}
		const bool first = g_branches.empty() && g_tips.empty();
		g_cur = NewBranch(0, 0, a_hours, a_credits, a_date, first ? "开户" : "来源未知");
		Entry e;
		e.branch = g_cur;
		e.hours = a_hours;
		e.balance = a_credits;
		e.load = !first;
		e.date = a_date;
		e.place = a_place;
		e.what = first ? "开户" : "";
		Append(std::move(e));
		return true;
	}

	std::vector<Entry> Recent(std::size_t a_skip, std::size_t a_count)
	{
		std::vector<Entry> out;
		if (!g_open || !g_cur) return out;
		const auto  line = Lineage();
		std::size_t seen = 0;
		auto        take = [&](const std::vector<Entry>& a_seg) {
            for (auto it = a_seg.rbegin(); it != a_seg.rend() && out.size() < a_count; ++it) {
                if (!OnLine(line, it->branch, it->seq)) continue;
                if (seen++ >= a_skip) out.push_back(*it);
            }
		};
		take(g_seg);
		for (std::uint32_t s = g_segment - 1; s >= 1 && out.size() < a_count; --s) {
			// skip segments without any entry of the timeline (from the index)
			const bool any = std::any_of(g_index.begin(), g_index.end(), [&](const Row& r) {
				return r.segment == s && OnLine(line, r.branch, r.first);
			});
			if (any) take(Segment(s));
		}
		return out;
	}

	Totals Sum()
	{
		Totals t;
		if (!g_open || !g_cur) return t;
		const auto line = Lineage();
		auto       add = [&](const Entry& a_e) {
            ++t.count;
            if (!a_e.load) (a_e.delta > 0 ? t.in : t.out) += a_e.delta;
		};
		for (const auto& e : g_seg) {
			if (OnLine(line, e.branch, e.seq)) add(e);
		}
		for (const auto& r : g_index) {
			if (!OnLine(line, r.branch, r.first)) continue;
			if (OnLine(line, r.branch, r.last)) {  // the whole row: from the index
				t.count += r.count;
				t.in += r.in;
				t.out += r.out;
			} else {  // a fork point inside this row: count its entries
				for (const auto& e : Segment(r.segment)) {
					if (e.branch == r.branch && OnLine(line, e.branch, e.seq)) add(e);
				}
			}
		}
		return t;
	}

	std::uint32_t       CurrentBranch() { return g_cur; }
	std::vector<Branch> Branches() { return g_branches; }

	Entry Tip(std::uint32_t a_branch)
	{
		const auto it = g_tips.find(a_branch);
		return it == g_tips.end() ? Entry{} : it->second;
	}

	std::size_t Segments() { return g_segment; }
}
