#include "os/svc/signal.h"

#include <algorithm>

namespace
{
	int         g_bars = -1;
	std::string g_source;
}

namespace Svc::Signal
{
	int                Bars() { return g_bars; }
	const std::string& Source() { return g_source; }

	bool Set(int a_bars, std::string a_source)
	{
		a_bars = std::clamp(a_bars, 0, 4);
		if (a_bars == g_bars && a_source == g_source) return false;
		g_bars = a_bars;
		g_source = std::move(a_source);
		return true;
	}

	void Reset() { g_bars = -1; }
}
