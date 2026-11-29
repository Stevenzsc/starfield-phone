#pragma once

#include <cstdint>

// Time service: the in-game calendar and clock, set by the game thread once a second. Read and written with the OS
// lock held.
// This file does not use CommonLibSF.
namespace Svc::Time
{
	struct Now
	{
		std::uint32_t year = 2330, month = 0, day = 1;  // month is 0-based
		float         hour = 12.0f;                     // 0..24
	};

	const Now& Get();
	void       Set(std::uint32_t a_year, std::uint32_t a_month0, std::uint32_t a_day, float a_hour);

	int  Minute();                    // minutes since midnight
	void Clock(char (&a_out)[16]);    // "14:30"

	// calendar maths (Gregorian)
	int DaysIn(int a_year, int a_month0);
	int Weekday(int a_year, int a_month0, int a_day);  // 0 = Sunday
}
