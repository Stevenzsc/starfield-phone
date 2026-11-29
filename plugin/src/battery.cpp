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

	double Factor(int a_mode)
	{
		switch (a_mode) {
		case Battery::kLight: return 0.5;
		case Battery::kReal: return 1.0;
		default: return 0.0;
		}
	}

	void Take(double a_percent) { g_level = std::clamp(g_level - a_percent, 0.0, 100.0); }
}

namespace Battery
{
	void Open(const std::filesystem::path& a_dir)
	{
		Save();
		g_dir = a_dir;
		g_level = g_saved = 100.0;
		std::ifstream in(g_dir / L"battery.txt");
		std::string   line;
		while (std::getline(in, line)) {
			if (line.rfind("level=", 0) == 0) {
				g_level = g_saved = std::clamp(std::atof(line.c_str() + 6), 0.0, 100.0);
			}
		}
	}

	const std::filesystem::path& Dir() { return g_dir; }

	void Drain(double a_seconds, const Load& a_load, int a_mode)
	{
		const double f = Factor(a_mode);
		if (f <= 0.0 || a_seconds <= 0.0) return;
		double load = 0.0;
		if (a_load.screenOn) {
			load += 0.6 + 0.4 * std::clamp(a_load.brightness, 0, 100) / 100.0;
			if (a_load.camera) load += 1.0;
			if (a_load.radar) load += 0.5;
			if (a_load.online) load += 0.2;
		}
		if (a_load.music) load += 0.3;
		Take(kScreenPerSecond * load * a_seconds * f);
	}

	void Standby(double a_gameHours, int a_mode)
	{
		if (a_gameHours > 0.0) Take(kStandbyPerHour * a_gameHours * Factor(a_mode));
	}

	void Fill() { g_level = 100.0; }

	double Level() { return g_level; }
	int    Percent() { return int(std::ceil(g_level - 1e-9)); }
	bool   Empty() { return g_level <= 0.0; }

	void Save()
	{
		if (g_dir.empty() || std::abs(g_level - g_saved) < 0.01) return;
		std::ofstream out(g_dir / L"battery.txt", std::ios::trunc);
		if (!out) return;
		char buf[32];
		std::snprintf(buf, sizeof(buf), "level=%.3f\n", g_level);
		out << buf;
		g_saved = g_level;
	}
}
