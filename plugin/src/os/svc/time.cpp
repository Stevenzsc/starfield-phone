#include "os/svc/time.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	Svc::Time::Now g_now;

	bool Leap(int a_y) { return (a_y % 4 == 0 && a_y % 100 != 0) || a_y % 400 == 0; }
}

namespace Svc::Time
{
	const Now& Get() { return g_now; }

	void Set(std::uint32_t a_year, std::uint32_t a_month0, std::uint32_t a_day, float a_hour)
	{
		// the GameYear global holds 330 for the year the game shows as 2330 (seen in game)
		g_now = { a_year < 1000 ? a_year + 2000 : a_year, a_month0, a_day, a_hour };
	}

	int Minute() { return int(g_now.hour * 60.0f); }

	void Clock(char (&a_out)[16])
	{
		const int hh = int(g_now.hour) % 24;
		const int mm = int((g_now.hour - std::floor(g_now.hour)) * 60.0f) % 60;
		std::snprintf(a_out, sizeof(a_out), "%02d:%02d", hh, mm);
	}

	int DaysIn(int a_y, int a_m0)
	{
		constexpr int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
		return a_m0 == 1 && Leap(a_y) ? 29 : d[std::clamp(a_m0, 0, 11)];
	}

	// Sakamoto
	int Weekday(int a_y, int a_m0, int a_d)
	{
		constexpr int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
		const int     m = std::clamp(a_m0, 0, 11);
		const int     y = m < 2 ? a_y - 1 : a_y;
		return (y + y / 4 - y / 100 + y / 400 + t[m] + a_d) % 7;
	}
}
