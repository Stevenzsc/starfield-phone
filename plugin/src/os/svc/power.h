#pragma once

#include <string>
#include <utility>
#include <vector>

// Power service: the phone battery as the game side measures it (Battery:: in battery.cpp drains it), the charger,
// and what used the battery since the last full charge. OS lock held for every call.
// Warns through the notification service when the level falls to 20 % and to 5 %.
// This file does not use CommonLibSF.
namespace Svc::Power
{
	struct Usage
	{
		std::vector<std::pair<std::string, double>> uses;  // (Chinese app / use name, percent points)
		double                                      screenSeconds = 0;
		bool                                        drainOff = false;  // the battery setting is off
	};

	int          Percent();    // 0..100, 0 = empty
	bool         CanCharge();  // at an outpost, aboard the home ship or in a player house
	const Usage& Uses();

	enum Change
	{
		kSame = 0,
		kChanged = 1,  // level or charger changed
		kRanOut = 2,   // just reached 0 (with kChanged)
	};
	int  Set(int a_percent, bool a_canCharge);  // Change bits
	bool SetUses(Usage a_usage);                // true when the change shows (a tenth of a percent, a minute)
}
