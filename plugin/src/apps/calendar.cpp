// Calendar app: the in-game date and time, and the month around today.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/svc/time.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	class Calendar final : public OS::App
	{
	public:
		Calendar() : App({ "calendar", "日历", "历", 0xE787, 0.05f }) {}  // Calendar icon

		void Draw(Canvas& c, int a_y) override
		{
			const auto& t = Svc::Time::Get();
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			Prompts(c, { { Tr("退格"), Tr("返回") } });
			char note[16];
			std::snprintf(note, sizeof(note), "%s", Lang::Year(t.year).c_str());
			int y = Header(c, a_y, Tr("日历"), note);
			const int year = int(t.year), m0 = int(t.month), day = int(t.day);
			// time and the full date
			char clock[16];
			Svc::Time::Clock(clock);
			const float clockF = std::min(H * 0.1f, W * 0.16f);
			Text(c, pad, y, clock, clockF, kText);
			y += int(clockF * 1.05f);
			char date[64];
			std::snprintf(date, sizeof(date), "%s  %s", Lang::Date(unsigned(year), unsigned(m0), unsigned(day)).c_str(), Lang::WeekdayLong(Svc::Time::Weekday(year, m0, day)));
			const float dateF = std::max(13.0f, H * 0.038f);
			Text(c, pad, y, date, dateF, kDim);
			y += int(dateF * 1.8f);
			// month grid
			char month[16];
			std::snprintf(month, sizeof(month), "%s", Lang::Month(unsigned(m0)).c_str());
			const float mf = std::max(13.0f, H * 0.042f);
			Text(c, pad, y, month, mf, kStripe[1]);
			const int mw = TextWidth(month, mf) + int(mf * 0.6f);
			Rect(c, pad + mw, y + int(mf * 0.62f), c.w - 2 * pad - mw, 1, kLine);
			y += int(mf * 1.6f);
			const int   cellW = (c.w - 2 * pad) / 7;
			const float cf = std::max(11.0f, std::min(H * 0.036f, cellW * 0.42f));
			const int   cellH = int(cf * 2.0f);
			for (int i = 0; i < 7; ++i) {
				TextCentered(c, pad + i * cellW + cellW / 2, y, Lang::WeekdayShort(i), cf * 0.9f, i == 0 || i == 6 ? kStripe[1] : kDim);
			}
			y += int(cf * 1.7f);
			const int first = Svc::Time::Weekday(year, m0, 1);
			const int days = Svc::Time::DaysIn(year, m0);
			for (int d = 1; d <= days; ++d) {
				const int slot = first + d - 1;
				const int x = pad + (slot % 7) * cellW, cy = y + (slot / 7) * cellH;
				char      num[4];
				std::snprintf(num, sizeof(num), "%d", d);
				if (d == day) {
					Rect(c, x + int(cellW * 0.08f), cy - int(cf * 0.3f), cellW - int(cellW * 0.16f), int(cf * 1.6f), kSelBg);
				}
				TextCentered(c, x + cellW / 2, cy, num, cf, d == day ? kSelText : kText);
			}
		}
	};
}

namespace Apps
{
	OS::App& CalendarApp()
	{
		static Calendar app;
		return app;
	}
}
