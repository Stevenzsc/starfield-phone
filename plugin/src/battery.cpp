#include "battery.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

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

	// takes a_percent split over the uses in a_parts (their weights); an empty battery takes nothing more
	void Take(double a_percent, const double (&a_parts)[Battery::kUseCount])
	{
		const double before = g_level;
		g_level = std::clamp(g_level - a_percent, 0.0, 100.0);
		const double taken = before - g_level;
		double       total = 0;
		for (const double p : a_parts) total += p;
		if (taken <= 0 || total <= 0) return;
		for (int i = 0; i < Battery::kUseCount; ++i) g_usage.used[i] += taken * a_parts[i] / total;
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
		std::ifstream in(g_dir / L"battery.txt");
		std::string   line;
		while (std::getline(in, line)) {
			if (line.rfind("level=", 0) == 0) {
				g_level = g_saved = std::clamp(std::atof(line.c_str() + 6), 0.0, 100.0);
			} else if (line.rfind("use=", 0) == 0) {
				const char* p = line.c_str() + 4;
				for (int i = 0; i < kUseCount && *p; ++i) {
					char* end = nullptr;
					g_usage.used[i] = std::max(0.0, std::strtod(p, &end));
					if (!end || end == p) break;
					p = *end == ',' ? end + 1 : end;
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
		double parts[kUseCount] = {};
		if (a_load.screenOn) {
			parts[kUseScreen] = 0.6 + 0.4 * std::clamp(a_load.brightness, 0, 100) / 100.0;
			if (a_load.camera) parts[kUseCamera] = 1.0;
			if (a_load.radar) parts[kUseScanner] = 0.5;
			if (a_load.online) parts[kUseWeb] = 0.2;
			if (g_level > 0.0) g_usage.screenSeconds += a_seconds;
		}
		if (a_load.music) parts[kUseMusic] = 0.3;
		double load = 0.0;
		for (const double p : parts) load += p;
		Take(kScreenPerSecond * load * a_seconds * f, parts);
	}

	void Standby(double a_gameHours, int a_mode)
	{
		if (a_gameHours <= 0.0) return;
		double parts[kUseCount] = {};
		parts[kUseStandby] = 1.0;
		Take(kStandbyPerHour * a_gameHours * Factor(a_mode), parts);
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
		std::ofstream out(g_dir / L"battery.txt", std::ios::trunc);
		if (!out) return;
		char buf[256];
		std::snprintf(buf, sizeof(buf), "level=%.3f\nuse=%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\nscreen_seconds=%.0f\n", g_level, g_usage.used[kUseScreen],
			g_usage.used[kUseCamera], g_usage.used[kUseScanner], g_usage.used[kUseWeb], g_usage.used[kUseMusic], g_usage.used[kUseStandby],
			g_usage.screenSeconds);
		out << buf;
		g_saved = g_level;
		g_savedSeconds = g_usage.screenSeconds;
	}
}
