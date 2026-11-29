#pragma once

#include <string>

// Signal service: SolNet reception (status bar bars, the browser's online state), measured by the game side while the
// phone is out. OS lock held for every call.
// This file does not use CommonLibSF.
namespace Svc::Signal
{
	int                Bars();    // 0..4, -1 not measured yet (phone just taken out)
	const std::string& Source();  // Chinese source text ("飞船中继"); Tr() when shown
	bool               Set(int a_bars, std::string a_source);  // true when it changed
	void               Reset();  // phone taken out: unknown until measured again
}
