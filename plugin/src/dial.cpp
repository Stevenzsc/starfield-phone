// Numbers of the dial pad: the story file, the progress of a character and what is still on its way. See dial.h.

#include "dial.h"

#include "lang.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <string_view>

namespace
{
	std::atomic<void (*)(const char*)> g_log{ nullptr };

	void Log(const std::string& a_text)
	{
		if (const auto log = g_log.load()) log(a_text.c_str());
	}

	std::filesystem::path    g_folder;
	std::vector<Dial::Entry> g_entries;  // not changed after Load
	std::vector<std::string> g_faults;   // lines Load could not use

	struct Progress
	{
		int                   chapter = 0;  // the next one
		double                heard = -1;   // when the last one was heard, game hours
		std::set<std::string> flags;
	};
	struct Parcel
	{
		std::string key;
		int         chapter = 0;
		double      due = 0;
	};
	bool                            g_open = false;
	std::filesystem::path           g_file;
	std::map<std::string, Progress> g_progress;  // numbers that were reached
	std::vector<Parcel>             g_parcels;

	std::vector<std::string> Split(const std::string& a_s, char a_by)
	{
		std::vector<std::string> out(1);
		for (const char ch : a_s) {
			if (ch == a_by) out.emplace_back();
			else if (ch != '\r') out.back() += ch;
		}
		return out;
	}

	std::uint64_t Fnv(std::string_view a_s)
	{
		std::uint64_t h = 0xcbf29ce484222325ull;
		for (const char ch : a_s) h = (h ^ std::uint8_t(ch)) * 0x100000001b3ull;
		return h;
	}

	// four fields from a_at on
	bool TextAt(const std::vector<std::string>& a_f, std::size_t a_at, Dial::Text& a_out)
	{
		if (a_f.size() != a_at + Dial::kLangs) return false;
		for (int i = 0; i < Dial::kLangs; ++i) a_out.t[i] = a_f[a_at + std::size_t(i)];
		return !a_out.t[Dial::kEn].empty();
	}

	std::string ClipName(const Dial::Entry& a_e, const Dial::Text& a_text)
	{
		char hash[24];
		std::snprintf(hash, sizeof(hash), "_%016llx.ogg", static_cast<unsigned long long>(Fnv(a_e.voice + "|" + a_e.speed + "|" + a_text.t[Dial::kEn])));
		return a_e.key + hash;
	}

	// reads one line into the last entry; false: not understood
	struct Reader
	{
		enum class In
		{
			kHead,
			kChapter,
			kMenu,
			kIdle,
			kOver,
		};
		In in = In::kHead;

		bool Line(const std::string& a_line)
		{
			const auto f = Split(a_line, '|');
			const auto mark = f[0].find('?');
			const auto kind = f[0].substr(0, mark);
			const auto need = mark == std::string::npos ? std::string{} : f[0].substr(mark + 1);
			if (kind == "N") {
				Dial::Entry e;
				if (f.size() < 6 || !TextAt(f, 6, e.name) || f[1].empty() || f[2].size() != 4 || f[3].empty()) return false;
				e.key = f[1], e.digits = f[2], e.suffix = f[3], e.voice = f[4], e.speed = f[5];
				g_entries.push_back(std::move(e));
				in = In::kHead;
				return true;
			}
			if (g_entries.empty()) return false;
			auto& e = g_entries.back();
			if (kind == "L") return TextAt(f, 1, e.label);
			if (kind == "P") {
				e.places.assign(f.begin() + 1, f.end());
				return !e.places.empty();
			}
			if (kind == "I" || kind == "E") {
				in = kind == "I" ? In::kIdle : In::kOver;
				return true;
			}
			if (kind == "C") {
				e.chapters.emplace_back();
				e.chapters.back().wait = f.size() > 1 ? std::atof(f[1].c_str()) : 0;
				in = In::kChapter;
				return true;
			}
			Dial::Say say;
			say.need = need;
			if (kind == "r") {
				if ((in != In::kIdle && in != In::kOver) || !TextAt(f, 1, say.text)) return false;
				say.clip = ClipName(e, say.text);
				(in == In::kIdle ? e.idle : e.over).push_back(std::move(say));
				return true;
			}
			if (e.chapters.empty() || (in != In::kChapter && in != In::kMenu)) return false;
			auto& c = e.chapters.back();
			if (kind == "n") {
				if (in == In::kMenu || !TextAt(f, 1, say.text)) return false;
				say.clip = ClipName(e, say.text);
				c.steps.push_back({ std::move(say), {} });
				return true;
			}
			if (kind == "o") {
				Dial::Option o;
				const bool   flag = f.size() == 2 + Dial::kLangs && !f[1].empty() && f[1][0] == '+';
				if (flag) o.flag = f[1].substr(1);
				if (!TextAt(f, flag ? 2 : 1, o.text)) return false;
				if (in != In::kMenu) c.steps.emplace_back();
				in = In::kMenu;
				c.steps.back().options.push_back(std::move(o));
				return true;
			}
			if (kind == "a") {
				if (in != In::kMenu || !TextAt(f, 1, say.text)) return false;
				say.clip = ClipName(e, say.text);
				c.steps.back().options.back().replies.push_back(std::move(say));
				return true;
			}
			if (kind == "-") {
				const bool was = in == In::kMenu;
				in = In::kChapter;
				return was;
			}
			if (kind == "g") {
				if (in != In::kChapter || !TextAt(f, 3, c.reward.what)) return false;
				c.reward.hours = std::atof(f[1].c_str());
				for (const auto& part : Split(f[2], ',')) {
					const auto id = std::uint32_t(std::strtoul(part.c_str(), nullptr, 16));
					const auto colon = part.find(':');
					const int  count = colon == std::string::npos ? 0 : std::atoi(part.c_str() + colon + 1);
					if (!id || count < 1 || count > 100) return false;
					c.reward.items.emplace_back(id, count);
				}
				return true;
			}
			return false;
		}
	};

	// the chapter to hear now, -1: not yet, or none left
	int Ready(const Dial::Entry& a_e, double a_hours)
	{
		const auto it = g_progress.find(a_e.key);
		const int  n = it == g_progress.end() ? 0 : it->second.chapter;
		if (n >= int(a_e.chapters.size())) return -1;
		if (n == 0 || a_hours < 0) return n == 0 ? 0 : -1;
		const double past = a_hours - it->second.heard;  // negative: an older save without phone state of its own
		return past < 0 || past >= a_e.chapters[std::size_t(n)].wait ? n : -1;
	}

	void Save()
	{
		if (!g_open) return;
		// written beside it, then moved over it: a crash leaves the old file or the new one
		auto temp = g_file;
		temp += L".tmp";
		{
			std::ofstream out(temp, std::ios::binary | std::ios::trunc);
			char          num[40];
			for (const auto& [key, p] : g_progress) {
				std::snprintf(num, sizeof(num), "\t%d\t%.3f\t", p.chapter, p.heard);
				out << "N\t" << key << num;
				const char* comma = "";
				for (const auto& f : p.flags) out << comma << f, comma = ",";
				out << '\n';
			}
			for (const auto& p : g_parcels) {
				std::snprintf(num, sizeof(num), "\t%d\t%.3f\n", p.chapter, p.due);
				out << "G\t" << p.key << num;
			}
			out.flush();
			if (!out) return Log("dial: could not write the progress");
		}
		std::error_code ec;
		std::filesystem::rename(temp, g_file, ec);
		if (ec) Log("dial: could not write the progress: " + ec.message());
	}

	Call::Script::Line LineOf(const Dial::Say& a_say)
	{
		return { a_say.text.Get(), g_folder / "voice" / a_say.clip, a_say.need };
	}
}

namespace Dial
{
	const std::string& Text::Get() const
	{
		const auto& code = Lang::Code();
		const int   i = Lang::Chinese() ? kZh : code == "ja" ? kJa : code == "ru" ? kRu : kEn;
		return t[i].empty() ? t[kEn] : t[i];
	}

	std::string Entry::Number() const { return suffix[0] == '=' ? suffix.substr(1) : digits + ":" + suffix; }

	std::uint32_t Entry::Id() const { return 0xDA000000u | (std::uint32_t(Fnv(key)) & 0xFFFFFFu); }

	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	bool Load(const std::filesystem::path& a_folder)
	{
		g_folder = a_folder;
		g_entries.clear();
		g_faults.clear();
		std::ifstream in(a_folder / "dial.txt", std::ios::binary);
		Reader        reader;
		int           n = 0;
		for (std::string line; std::getline(in, line);) {
			++n;
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty() || line[0] == '#') continue;
			if (!reader.Line(line)) g_faults.push_back("line " + std::to_string(n) + ": " + line.substr(0, 60));
		}
		for (const auto& f : g_faults) Log("dial: " + f);
		Log("dial: " + std::to_string(g_entries.size()) + " numbers");
		return !g_entries.empty();
	}

	const std::vector<Entry>& Entries() { return g_entries; }

	const Entry* Find(const std::string& a_key)
	{
		const auto it = std::find_if(g_entries.begin(), g_entries.end(), [&](const Entry& e) { return e.key == a_key; });
		return it == g_entries.end() ? nullptr : &*it;
	}

	std::vector<const Entry*> Match(const std::string& a_digits)
	{
		std::vector<const Entry*> out;
		for (const auto& e : g_entries) {
			if (e.digits == a_digits) out.push_back(&e);
		}
		return out;
	}

	void Open(const std::filesystem::path& a_characterDir)
	{
		Close();
		g_file = a_characterDir / "dial.tsv";
		g_open = true;
		std::ifstream in(g_file, std::ios::binary);
		for (std::string line; std::getline(in, line);) {
			const auto f = Split(line, '\t');
			if (f.size() < 4) continue;
			const int chapter = std::max(0, std::atoi(f[2].c_str()));
			if (f[0] == "N") {
				auto& p = g_progress[f[1]];
				p.chapter = chapter;
				p.heard = std::atof(f[3].c_str());
				if (f.size() > 4 && !f[4].empty()) {
					for (auto& flag : Split(f[4], ',')) p.flags.insert(std::move(flag));
				}
			} else if (f[0] == "G") {
				g_parcels.push_back({ f[1], chapter, std::atof(f[3].c_str()) });
			}
		}
	}

	void Close()
	{
		g_open = false;
		g_progress.clear();
		g_parcels.clear();
	}

	bool IsOpen() { return g_open; }

	State StateOf(const Entry& a_e, double a_hours)
	{
		State      s;
		const auto it = g_progress.find(a_e.key);
		s.called = it != g_progress.end();
		s.over = s.called && it->second.chapter >= int(a_e.chapters.size());
		s.news = s.called && Ready(a_e, a_hours) >= 0;
		return s;
	}

	Call::Script Make(const Entry& a_e, double a_hours, int& a_chapter)
	{
		Call::Script s;
		s.id = a_e.Id();
		s.name = a_e.key;
		a_chapter = Ready(a_e, a_hours);
		if (const auto it = g_progress.find(a_e.key); it != g_progress.end()) s.flags = it->second.flags;
		if (a_chapter < 0) {
			const auto& lines = StateOf(a_e, a_hours).over || a_e.chapters.empty() ? a_e.over : a_e.idle;
			if (lines.empty()) return s;
			static std::mt19937                       rng(std::random_device{}());
			static std::map<std::string, std::size_t> last;  // not the same one twice in a row
			std::size_t                               pick = rng() % lines.size();
			auto                                      was = last.find(a_e.key);
			if (was != last.end() && was->second == pick) pick = (pick + 1) % lines.size();
			last[a_e.key] = pick;
			s.steps.push_back({ LineOf(lines[pick]), {} });
			return s;
		}
		for (const auto& step : a_e.chapters[std::size_t(a_chapter)].steps) {
			Call::Script::Step out;
			if (step.options.empty()) out.line = LineOf(step.say);
			for (const auto& o : step.options) {
				Call::Script::Option opt{ o.text.Get(), o.flag, {} };
				for (const auto& r : o.replies) opt.replies.push_back(LineOf(r));
				out.options.push_back(std::move(opt));
			}
			s.steps.push_back(std::move(out));
		}
		return s;
	}

	void Called(const Entry& a_e)
	{
		if (g_open && g_progress.try_emplace(a_e.key).second) Save();
	}

	void Heard(const Entry& a_e, int a_chapter, const std::set<std::string>& a_flags, double a_hours)
	{
		if (!g_open || a_chapter < 0 || a_chapter >= int(a_e.chapters.size())) return;
		auto& p = g_progress[a_e.key];
		if (p.chapter != a_chapter) return;  // heard already
		p.chapter = a_chapter + 1;
		p.heard = a_hours;
		p.flags.insert(a_flags.begin(), a_flags.end());
		const auto& reward = a_e.chapters[std::size_t(a_chapter)].reward;
		if (!reward.items.empty()) g_parcels.push_back({ a_e.key, a_chapter, a_hours + reward.hours });
		Save();
	}

	std::vector<Delivery> Due(double a_hours)
	{
		std::vector<Delivery> out;
		if (!g_open || a_hours < 0) return out;
		const auto gone = std::erase_if(g_parcels, [&](const Parcel& p) {
			const auto* e = Find(p.key);
			if (!e || p.chapter >= int(e->chapters.size())) return true;  // a number this version does not have
			if (a_hours < p.due) return false;
			out.push_back({ e, &e->chapters[std::size_t(p.chapter)].reward });
			return true;
		});
		if (gone) Save();  // before they are handed over: a crash in between loses one, it never comes twice
		return out;
	}

	std::size_t Check(void (*a_problem)(const char*))
	{
		std::size_t clips = 0;
		auto        bad = [&](const Entry& e, const std::string& a_what) { a_problem((e.key + ": " + a_what).c_str()); };
		for (const auto& f : g_faults) a_problem(f.c_str());
		std::set<std::string>   keys, numbers;
		std::set<std::uint32_t> ids;
		for (const auto& e : g_entries) {
			std::set<std::string> flags, needs;
			auto                  text = [&](const Text& a_t) {
				for (const auto& t : a_t.t) {
					if (t.empty()) bad(e, "a language is missing: " + a_t.t[kEn]);
				}
			};
			auto say = [&](const Say& a_s) {
				text(a_s.text);
				if (!a_s.need.empty()) needs.insert(a_s.need);
				++clips;
				if (std::error_code ec; !std::filesystem::exists(g_folder / "voice" / a_s.clip, ec)) bad(e, "no recording " + a_s.clip + " of: " + a_s.text.t[kEn]);
			};
			if (!keys.insert(e.key).second || !numbers.insert(e.Number()).second || !ids.insert(e.Id()).second) bad(e, "there twice");
			if (e.digits.find_first_not_of("0123456789") != std::string::npos) bad(e, "digits");
			if (e.digits == "4393") bad(e, "this number is kept for a quest of its own");
			text(e.name);
			text(e.label);
			if (e.places.empty()) bad(e, "no place");
			if (e.over.empty() || (e.chapters.size() > 1 && e.idle.empty())) bad(e, "nothing to say between chapters or at the end");
			for (const auto& s : e.idle) say(s);
			for (const auto& s : e.over) say(s);
			for (const auto& c : e.chapters) {
				if (c.steps.empty()) bad(e, "an empty chapter");
				for (const auto& s : c.steps) {
					if (s.options.empty()) say(s.say);
					if (s.options.size() == 1) bad(e, "a choice of one");
					for (const auto& o : s.options) {
						text(o.text);
						if (o.replies.empty()) bad(e, "no answer to: " + o.text.t[kEn]);
						if (!o.flag.empty()) flags.insert(o.flag);
						for (const auto& r : o.replies) say(r);
					}
				}
				if (!c.reward.items.empty()) text(c.reward.what);
			}
			for (const auto& n : needs) {
				if (!flags.contains(n)) bad(e, "nothing sets " + n);
			}
		}
		return clips;
	}
}
