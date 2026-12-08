#include "battery.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <utility>
#include <vector>

namespace
{
	std::filesystem::path g_dir;
	double                g_level = 100.0;
	double                g_saved = 100.0;
	Battery::Usage        g_usage;
	double                g_savedSeconds = 0;

	double Factor(int a_mode)
	{
		switch (a_mode) {
		case Battery::kLight: return 0.5;
		case Battery::kReal: return 1.0;
		default: return 0.0;
		}
	}

	// takes a_percent split over the users in a_parts (name, weight); an empty battery takes nothing more
	void Take(double a_percent, const std::vector<std::pair<std::string, double>>& a_parts)
	{
		const double before = g_level;
		g_level = std::clamp(g_level - a_percent, 0.0, 100.0);
		const double taken = before - g_level;
		double       total = 0;
		for (const auto& p : a_parts) total += p.second;
		if (taken <= 0 || total <= 0) return;
		for (const auto& [name, weight] : a_parts) {
			if (weight > 0) g_usage.used[name] += taken * weight / total;
		}
	}
}

namespace Battery
{
	void Open(const std::filesystem::path& a_dir)
	{
		Save();
		g_dir = a_dir;
		g_level = g_saved = 100.0;
		g_usage = {};
		std::ifstream in(g_dir / L"battery.txt", std::ios::binary);
		std::string   line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.rfind("level=", 0) == 0) {
				g_level = g_saved = std::clamp(std::atof(line.c_str() + 6), 0.0, 100.0);
			} else if (line.rfind("use\t", 0) == 0) {  // use<TAB>name<TAB>percent
				const auto tab = line.find('\t', 4);
				if (tab != std::string::npos && tab > 4) {
					g_usage.used[line.substr(4, tab - 4)] = std::max(0.0, std::atof(line.c_str() + tab + 1));
				}
			} else if (line.rfind("screen_seconds=", 0) == 0) {
				g_usage.screenSeconds = std::max(0.0, std::atof(line.c_str() + 15));
			}
		}
		g_savedSeconds = g_usage.screenSeconds;
	}

	const std::filesystem::path& Dir() { return g_dir; }

	const Usage& UsageSinceFull() { return g_usage; }

	void Drain(double a_seconds, const Load& a_load, int a_mode)
	{
		const double f = Factor(a_mode);
		if (f <= 0.0 || a_seconds <= 0.0) return;
		std::vector<std::pair<std::string, double>> parts;
		if (a_load.screenOn) {
			// the screen, at its brightness, and the app's own drain both count for the shown app
			const double screen = 0.6 + 0.4 * std::clamp(a_load.brightness, 0, 100) / 100.0;
			parts.emplace_back(a_load.app.empty() ? std::string("主屏幕") : a_load.app, screen + std::max(0.0, a_load.appDrain));
			if (g_level > 0.0) g_usage.screenSeconds += a_seconds;
		}
		if (a_load.music) parts.emplace_back(kMusicUse, kMusicDrain);
		double load = 0.0;
		for (const auto& p : parts) load += p.second;
		Take(kScreenPerSecond * load * a_seconds * f, parts);
	}

	void Standby(double a_gameHours, int a_mode)
	{
		if (a_gameHours <= 0.0) return;
		Take(kStandbyPerHour * a_gameHours * Factor(a_mode), { { kStandbyUse, 1.0 } });
	}

	void Fill()
	{
		g_level = 100.0;
		g_usage = {};
	}

	double Level() { return g_level; }
	int    Percent() { return int(std::ceil(g_level - 1e-9)); }
	bool   Empty() { return g_level <= 0.0; }

	void Save()
	{
		if (g_dir.empty() || (std::abs(g_level - g_saved) < 0.01 && std::abs(g_usage.screenSeconds - g_savedSeconds) < 30.0)) return;
		std::ofstream out(g_dir / L"battery.txt", std::ios::binary | std::ios::trunc);
		if (!out) return;
		char buf[96];
		std::snprintf(buf, sizeof(buf), "level=%.3f\nscreen_seconds=%.0f\n", g_level, g_usage.screenSeconds);
		out << buf;
		for (const auto& [name, used] : g_usage.used) {
			std::snprintf(buf, sizeof(buf), "%.3f", used);
			out << "use\t" << name << '\t' << buf << '\n';
		}
		g_saved = g_level;
		g_savedSeconds = g_usage.screenSeconds;
	}

	void Forget()
	{
		g_dir.clear();  // Save() and Dir() see no character; the next Open reads the folder again
	}
}
