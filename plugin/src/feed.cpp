// Crewline people and events. See feed.h.
//   people.tsv   id \t name \t where \t date \t crew
//   events.tsv   n \t hours \t date \t place \t kind \t a \t b

#include "feed.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <fstream>

namespace
{
	namespace fs = std::filesystem;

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

	constexpr std::size_t kKeep = 500;  // events kept in memory (and in the file after a trim)

	fs::path                 g_dir;
	bool                     g_open = false;
	std::vector<Feed::Person> g_people;
	std::vector<Feed::Event>  g_events;
	std::uint64_t            g_next = 1;
	std::size_t              g_fileLines = 0;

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

	void WriteEvent(std::ofstream& a_out, const Feed::Event& a_e)
	{
		char hours[32];
		std::snprintf(hours, sizeof(hours), "%.4f", a_e.hours);
		a_out << a_e.n << '\t' << hours << '\t' << Clean(a_e.date) << '\t' << Clean(a_e.place) << '\t' << Clean(a_e.kind) << '\t'
			  << Clean(a_e.a) << '\t' << Clean(a_e.b) << '\n';
	}

	void SavePeople()
	{
		std::ofstream out(g_dir / "people.tsv", std::ios::binary | std::ios::trunc);
		for (const auto& p : g_people) {
			out << p.id << '\t' << Clean(p.name) << '\t' << Clean(p.where) << '\t' << Clean(p.date) << '\t' << (p.crew ? 1 : 0) << '\n';
		}
	}
}

namespace Feed
{
	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	void Open(const fs::path& a_dir)
	{
		g_dir = a_dir;
		g_people.clear();
		g_events.clear();
		g_next = 1;
		g_fileLines = 0;
		std::error_code ec;
		fs::create_directories(g_dir, ec);
		g_open = fs::is_directory(g_dir, ec);
		if (!g_open) return;
		{
			std::ifstream in(g_dir / "people.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				const auto f = Split(line);
				if (f.size() < 5) continue;
				Person p;
				p.id = std::uint32_t(std::strtoul(f[0].c_str(), nullptr, 10));
				p.name = f[1];
				p.where = f[2];
				p.date = f[3];
				p.crew = f[4] == "1";
				if (p.id) g_people.push_back(std::move(p));
			}
		}
		{
			std::ifstream in(g_dir / "events.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				const auto f = Split(line);
				if (f.size() < 7) continue;
				Event e;
				e.n = std::strtoull(f[0].c_str(), nullptr, 10);
				e.hours = std::atof(f[1].c_str());
				e.date = f[2];
				e.place = f[3];
				e.kind = f[4];
				e.a = f[5];
				e.b = f[6];
				g_next = std::max(g_next, e.n + 1);
				g_events.push_back(std::move(e));
				++g_fileLines;
			}
		}
		if (g_events.size() > kKeep) g_events.erase(g_events.begin(), g_events.end() - kKeep);
		if (g_fileLines > 4 * kKeep) {  // trim the file to what is kept
			std::ofstream out(g_dir / "events.tsv", std::ios::binary | std::ios::trunc);
			for (const auto& e : g_events) WriteEvent(out, e);
			g_fileLines = g_events.size();
		}
		Log("feed: %zu people, %zu events", g_people.size(), g_events.size());
	}

	bool IsOpen() { return g_open; }

	bool Meet(const Person& a_person)
	{
		if (!g_open || !a_person.id) return false;
		for (auto& p : g_people) {
			if (p.id != a_person.id) continue;
			const bool changed = (a_person.crew && !p.crew) || (!a_person.name.empty() && a_person.name != p.name);
			if (changed) {
				p.crew = p.crew || a_person.crew;
				if (!a_person.name.empty()) p.name = a_person.name;
				SavePeople();
			}
			return false;
		}
		g_people.push_back(a_person);
		SavePeople();
		Log("feed: met %08X '%s'%s", a_person.id, a_person.name.c_str(), a_person.crew ? " (crew)" : "");
		return true;
	}

	std::vector<Person> People() { return g_people; }

	const Person* FindPerson(std::uint32_t a_id)
	{
		for (const auto& p : g_people) {
			if (p.id == a_id) return &p;
		}
		return nullptr;
	}

	void Add(const std::string& a_kind, const std::string& a_a, const std::string& a_b, double a_hours, const std::string& a_date,
		const std::string& a_place)
	{
		if (!g_open) return;
		Event e;
		e.n = g_next++;
		e.hours = a_hours;
		e.date = a_date;
		e.place = a_place;
		e.kind = a_kind;
		e.a = a_a;
		e.b = a_b;
		std::ofstream out(g_dir / "events.tsv", std::ios::binary | std::ios::app);
		WriteEvent(out, e);
		++g_fileLines;
		g_events.push_back(std::move(e));
		if (g_events.size() > kKeep) g_events.erase(g_events.begin());
	}

	std::vector<Event> Recent(std::size_t a_count)
	{
		std::vector<Event> out;
		for (auto it = g_events.rbegin(); it != g_events.rend() && out.size() < a_count; ++it) out.push_back(*it);
		return out;
	}
}
