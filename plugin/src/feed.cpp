// Crewline people and posts. See feed.h.
//   people.tsv   id \t name \t where \t date \t crew \t robot (missing in files from before 1.5.3)
//   posts.tsv    n \t hours \t date \t place \t kind \t author \t authorName \t tmpl \t a \t b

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

	constexpr std::size_t kKeep = 1500;  // posts kept in memory (and in the file after a trim)

	fs::path                  g_dir;
	bool                      g_open = false;
	std::vector<Feed::Person> g_people;
	std::vector<Feed::Post>   g_posts;
	std::uint64_t             g_next = 1;
	std::size_t               g_fileLines = 0;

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

	void WritePost(std::ofstream& a_out, const Feed::Post& a_p)
	{
		char hours[32];
		std::snprintf(hours, sizeof(hours), "%.4f", a_p.hours);
		a_out << a_p.n << '\t' << hours << '\t' << Clean(a_p.date) << '\t' << Clean(a_p.place) << '\t' << Clean(a_p.kind) << '\t'
			  << a_p.author << '\t' << Clean(a_p.authorName) << '\t' << a_p.tmpl << '\t' << Clean(a_p.a) << '\t' << Clean(a_p.b) << '\n';
	}

	void SavePeople()
	{
		std::ofstream out(g_dir / "people.tsv", std::ios::binary | std::ios::trunc);
		for (const auto& p : g_people) {
			out << p.id << '\t' << Clean(p.name) << '\t' << Clean(p.where) << '\t' << Clean(p.date) << '\t' << (p.crew ? 1 : 0) << '\t' << (p.robot ? 1 : 0) << '\n';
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
		g_posts.clear();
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
				p.robot = f.size() > 5 && f[5] == "1";
				if (p.id) g_people.push_back(std::move(p));
			}
		}
		{
			std::ifstream in(g_dir / "posts.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				const auto f = Split(line);
				if (f.size() < 10) continue;
				Post p;
				p.n = std::strtoull(f[0].c_str(), nullptr, 10);
				p.hours = std::atof(f[1].c_str());
				p.date = f[2];
				p.place = f[3];
				p.kind = f[4];
				p.author = std::uint32_t(std::strtoul(f[5].c_str(), nullptr, 10));
				p.authorName = f[6];
				p.tmpl = std::uint32_t(std::strtoul(f[7].c_str(), nullptr, 10));
				p.a = f[8];
				p.b = f[9];
				g_next = std::max(g_next, p.n + 1);
				g_posts.push_back(std::move(p));
				++g_fileLines;
			}
		}
		if (g_posts.size() > kKeep) g_posts.erase(g_posts.begin(), g_posts.end() - kKeep);
		if (g_fileLines > 2 * kKeep) {  // trim the file to what is kept
			std::ofstream out(g_dir / "posts.tsv", std::ios::binary | std::ios::trunc);
			for (const auto& p : g_posts) WritePost(out, p);
			g_fileLines = g_posts.size();
		}
		Log("feed: %zu people, %zu posts", g_people.size(), g_posts.size());
	}

	bool IsOpen() { return g_open; }
	void Close() { g_open = false; }

	bool Meet(const Person& a_person)
	{
		if (!g_open || !a_person.id) return false;
		for (auto& p : g_people) {
			if (p.id != a_person.id) continue;
			const bool changed = (a_person.crew && !p.crew) || (a_person.robot && !p.robot) || (!a_person.name.empty() && a_person.name != p.name);
			if (changed) {
				p.crew = p.crew || a_person.crew;
				p.robot = p.robot || a_person.robot;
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

	void Add(Post a_post)
	{
		if (!g_open) return;
		a_post.n = g_next++;
		std::ofstream out(g_dir / "posts.tsv", std::ios::binary | std::ios::app);
		WritePost(out, a_post);
		++g_fileLines;
		g_posts.push_back(std::move(a_post));
		if (g_posts.size() > kKeep) g_posts.erase(g_posts.begin());
	}

	std::vector<Post> Recent(std::size_t a_count, std::uint32_t a_author, double a_maxHours)
	{
		std::vector<const Post*> pick;
		for (const auto& p : g_posts) {
			if (p.kind == "reply") continue;  // shown under its post
			if ((!a_author || p.author == a_author) && (p.hours < 0 || p.hours <= a_maxHours)) pick.push_back(&p);
		}
		std::stable_sort(pick.begin(), pick.end(), [](const Post* a, const Post* b) { return a->hours > b->hours; });
		std::vector<Post> out;
		for (const auto* p : pick) {
			if (out.size() >= a_count) break;
			out.push_back(*p);
		}
		return out;
	}

	double LastHours(const std::string& a_kindPrefix, double a_maxHours)
	{
		double h = -1;
		for (const auto& p : g_posts) {
			if (p.kind.rfind(a_kindPrefix, 0) == 0 && p.hours <= a_maxHours) h = std::max(h, p.hours);
		}
		return h;
	}

	const Post* FindPost(std::uint64_t a_n)
	{
		for (const auto& p : g_posts) {
			if (p.n == a_n && p.kind != "reply") return &p;
		}
		return nullptr;
	}

	const Post* ReplyTo(std::uint64_t a_n, double a_maxHours)
	{
		const auto n = std::to_string(a_n);
		for (const auto& p : g_posts) {
			if (p.kind == "reply" && p.a == n && p.hours <= a_maxHours) return &p;
		}
		return nullptr;
	}

	std::vector<std::uint32_t> Used(const std::string& a_kind)
	{
		std::vector<std::uint32_t> out;
		for (auto it = g_posts.rbegin(); it != g_posts.rend(); ++it) {
			if (it->kind == a_kind) out.push_back(it->tmpl);
		}
		return out;
	}
}
