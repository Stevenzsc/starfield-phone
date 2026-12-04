#include "os/svc/power.h"
#include "os/svc/notify.h"
#include "os/svc/settings.h"

#include "lang.h"

#include <algorithm>
#include <cmath>

namespace
{
	int              g_percent = 100;
	bool             g_canCharge = false;
	Svc::Power::Usage g_usage;
}

namespace Svc::Power
{
	int          Percent() { return g_percent; }
	bool         CanCharge() { return g_canCharge; }
	const Usage& Uses() { return g_usage; }

	int Set(int a_percent, bool a_canCharge)
	{
		a_percent = std::clamp(a_percent, 0, 100);
		if (a_percent == g_percent && a_canCharge == g_canCharge) return kSame;
		if (a_percent < g_percent && Settings::Get().msgBattery) {
			if (g_percent > 20 && a_percent <= 20) Notify::Push(Tr("电量低"), Tr("剩余 20%。到哨站、家园飞船或房产用“充电”充满。"));
			if (g_percent > 5 && a_percent <= 5) Notify::Push(Tr("电量低"), Tr("剩余 5%，手机即将关机。"));
		}
		const bool ranOut = a_percent == 0 && g_percent > 0;
		g_percent = a_percent;
		g_canCharge = a_canCharge;
		return kChanged | (ranOut ? kRanOut : 0);
	}

	bool SetUses(Usage a_usage)
	{
		const auto& o = g_usage;
		bool        same = a_usage.uses.size() == o.uses.size() && a_usage.drainOff == o.drainOff &&
		            int(a_usage.screenSeconds / 60) == int(o.screenSeconds / 60);
		for (std::size_t i = 0; same && i < a_usage.uses.size(); ++i) {
			same = a_usage.uses[i].first == o.uses[i].first && std::lround(a_usage.uses[i].second * 10) == std::lround(o.uses[i].second * 10);
		}
		g_usage = std::move(a_usage);
		return !same;
	}
}
