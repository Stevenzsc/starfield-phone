#include "courier.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <optional>

namespace
{
	struct Person
	{
		double                       due = -1;  // the courier is back then, -1: none on its way
		std::optional<std::uint32_t> place;
	};

	bool                          g_open = false;
	std::filesystem::path         g_file;
	std::map<std::string, Person> g_people;

	void Save()
	{
		if (!g_open) return;
		auto temp = g_file;
		temp += L".tmp";
		{
			std::ofstream out(temp, std::ios::binary | std::ios::trunc);
			char          row[64];
			for (const auto& [who, p] : g_people) {
				std::snprintf(row, sizeof(row), "\t%.3f\t", p.due);
				out << who << row;
				if (p.place) {
					std::snprintf(row, sizeof(row), "%08X", *p.place);
					out << row;
				}
				out << '\n';
			}
			out.flush();
			if (!out) return;
		}
		std::error_code ec;
		std::filesystem::rename(temp, g_file, ec);
	}
}

namespace Courier
{
	void Open(const std::filesystem::path& a_characterDir)
	{
		Close();
		g_file = a_characterDir / "courier.tsv";
		g_open = true;
		std::ifstream in(g_file, std::ios::binary);
		for (std::string line; std::getline(in, line);) {
			const auto a = line.find('\t'), b = a == std::string::npos ? a : line.find('\t', a + 1);
			if (!a || b == std::string::npos) continue;
			auto& p = g_people[line.substr(0, a)];
			p.due = std::atof(line.c_str() + a + 1);
			if (b + 8 < line.size()) p.place = std::uint32_t(std::strtoul(line.c_str() + b + 1, nullptr, 16));
		}
	}

	void Close()
	{
		g_open = false;
		g_people.clear();
	}

	bool IsOpen() { return g_open; }

	bool Send(const std::string& a_who, double a_hours)
	{
		if (!g_open || a_hours < 0 || OnWay(a_who)) return false;
		auto& p = g_people[a_who];
		p.due = a_hours + kHours;
		p.place.reset();
		Save();
		return true;
	}

	bool OnWay(const std::string& a_who)
	{
		const auto it = g_people.find(a_who);
		return it != g_people.end() && it->second.due >= 0;
	}

	bool Knows(const std::string& a_who, std::uint32_t a_place)
	{
		const auto it = g_people.find(a_who);
		return it != g_people.end() && it->second.due < 0 && it->second.place == a_place;
	}

	std::vector<std::string> Back(double a_hours)
	{
		std::vector<std::string> out;
		if (!g_open || a_hours < 0) return out;
		for (auto& [who, p] : g_people) {
			if (p.due < 0) continue;
			// more than a whole trip to go: the time ran backwards (an older save without phone state of its own)
			if (a_hours < p.due && p.due - a_hours <= kHours) continue;
			p.due = -1;
			out.push_back(who);
		}
		if (!out.empty()) Save();
		return out;
	}

	void Learned(const std::string& a_who, std::uint32_t a_place)
	{
		if (!g_open) return;
		g_people[a_who].place = a_place;
		Save();
	}
}
