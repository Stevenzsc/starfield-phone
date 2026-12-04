// Charge app: the battery, whether a charger is here, what used the battery since the last full charge. Enter at a
// charger fades the game out ("charge:start"); any key then fills the battery ("charge:finish"). With an empty
// battery the system shows only this app, full screen, and Back puts the phone away ("phone:away").

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/os.h"
#include "os/svc/power.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	class Charge final : public OS::App
	{
	public:
		Charge() : App({ "charge", "充电", "电", 0xE945, 0.05f }) {}  // LightningBolt icon

		void OnOpen() override
		{
			m_charging = false;
			m_scroll = 0;
		}

		bool FullScreen() const override { return m_charging || Svc::Power::Percent() <= 0; }

		bool OnKey(OS::Key a_key) override
		{
			if (m_charging) {  // the game is faded out: any key fills the battery, then the phone goes away
				m_charging = false;
				OS::Send("charge:finish");
				OS::GoHome();
				return true;
			}
			switch (a_key) {
			case OS::Key::kUp:
			case OS::Key::kDown: {  // the usage list, when it is longer than the page
				const int s = std::clamp(m_scroll + (a_key == OS::Key::kDown ? 1 : -1), 0, m_maxScroll);
				if (s == m_scroll) return false;
				m_scroll = s;
				return true;
			}
			case OS::Key::kEnter:
				if (!Svc::Power::CanCharge()) return false;
				m_charging = true;
				OS::Send("charge:start");
				return true;
			case OS::Key::kBack:
				if (Svc::Power::Percent() > 0) return false;  // the system closes the app
				OS::Send("phone:away");                         // empty: nothing else to go to
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			const float H = float(c.h);
			const float f = std::max(13.0f, H * 0.044f);
			const bool  dark = Svc::Power::Percent() <= 0 || m_charging;
			if (dark) {
				Rect(c, 0, 0, c.w, c.h, { 0, 0, 0 });
				if (m_charging) {
					TextCentered(c, c.w / 2, c.h / 2 - int(f), Tr("充电中…按任意键"), f, kDim);
					return;
				}
			}
			const char* back = dark ? Tr("收起") : Tr("返回");
			const bool more = !dark && m_maxScroll > 0;  // last frame's list did not fit: Up / Down scroll it
			int        bottom;
			if (Svc::Power::CanCharge()) {
				bottom = more ? Prompts(c, { { "↑↓", Tr("滚动") }, { "Enter", Tr("连接充电器") }, { Tr("退格"), back } }) :
				                Prompts(c, { { "Enter", Tr("连接充电器") }, { Tr("退格"), back } });
			} else {
				bottom = more ? Prompts(c, { { "↑↓", Tr("滚动") }, { Tr("退格"), back } }) : Prompts(c, { { Tr("退格"), back } });
			}
			int y = dark ? int(H * 0.2f) : Header(c, a_y, Tr("充电"));
			// battery outline with the level (smaller when the usage list is shown)
			const float scale = dark ? 1.0f : 0.72f;
			const int   bw = int(c.w * 0.36f * scale), bh = int(bw * 0.5f), bx = c.w / 2 - bw / 2, by = y + int(H * (dark ? 0.06f : 0.03f));
			const Rgb   col = Svc::Power::Percent() <= 20 ? kWarn : kText;
			Frame(c, bx, by, bw, bh, 3, dark ? kDim : kText);
			Rect(c, bx + bw, by + bh / 3, std::max(4, bw / 20), bh / 3, dark ? kDim : kText);
			Rect(c, bx + 7, by + 7, int((bw - 14) * std::clamp(Svc::Power::Percent(), 0, 100) / 100.0f), bh - 14, col);
			char pct[16];
			std::snprintf(pct, sizeof(pct), "%d%%", std::clamp(Svc::Power::Percent(), 0, 100));
			y = by + bh + int(H * (dark ? 0.04f : 0.02f));
			TextCentered(c, c.w / 2, y, dark ? Tr("电量耗尽") : pct, f * (dark ? 1.6f : 1.3f), dark ? kWarn : kText);
			y += int(f * (dark ? 2.6f : 1.75f));
			if (Svc::Power::CanCharge()) {
				TextCentered(c, c.w / 2, y, Tr("已找到充电器"), f, kText);
				y += int(f * 1.1f);
			} else {
				TextCentered(c, c.w / 2, y, Tr("附近没有充电器"), f, kDim);
				TextCentered(c, c.w / 2, y + int(f * 1.6f), Tr("仅限哨站、家园飞船和房产"), f * 0.85f, kDim);
				y += int(f * 2.8f);
			}
			if (dark) return;
			// usage since the last full charge, biggest first: name, bar, percent on one row
			const int   pad = Pad(c);
			const float sf = f * 0.82f;
			y += int(f * 0.6f);
			const int limit = bottom - int(H * 0.01f);
			// heading, a line, and the screen-on time on the right
			char buf[48];
			const int mins = int(Svc::Power::Uses().screenSeconds / 60.0);
			if (mins >= 60) std::snprintf(buf, sizeof(buf), "%d h %d min", mins / 60, mins % 60);
			else std::snprintf(buf, sizeof(buf), "%d min", mins);
			const std::string screenOn = std::string(Tr("亮屏")) + " " + buf;
			const float       hf = sf * 0.92f;
			Text(c, pad, y, Tr("自上次充满"), hf, kStripe[1]);
			const int gw = TextWidth(Tr("自上次充满"), hf) + int(sf * 0.6f);
			const int sw = Svc::Power::Uses().drainOff ? 0 : TextWidth(screenOn.c_str(), hf);
			const bool below = sw && gw + sw + int(sf * 0.6f) > c.w - 2 * pad;  // no room beside the heading
			if (sw && !below) Text(c, c.w - pad - sw, y, screenOn.c_str(), hf, kDim);
			Rect(c, pad + gw, y + int(sf * 0.6f), std::max(0, c.w - 2 * pad - gw - (sw && !below ? sw + int(sf * 0.6f) : 0)), 1, kLine);
			y += int(sf * 1.6f);
			if (below) {
				Text(c, pad, y, screenOn.c_str(), hf, kDim);
				y += int(sf * 1.4f);
			}
			if (Svc::Power::Uses().drainOff) {
				Text(c, pad, y, Tr("电池消耗已关闭（设置）"), sf, kDim);
				return;
			}
			auto   uses = Svc::Power::Uses().uses;
			double total = 0;
			for (const auto& u : uses) total += u.second;
			std::erase_if(uses, [](const auto& u) { return u.second < 0.05; });
			std::sort(uses.begin(), uses.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
			if (uses.empty()) {
				Text(c, pad, y, Tr("还没有用过电"), sf, kDim);
				return;
			}
			const int rowH = int(sf * 1.38f);
			// every user on its own row; more than fit: Up / Down scroll (a scroll bar on the right)
			const int rows = std::max(1, (limit - y - int(sf * 1.2f)) / rowH + 1);
			const int maxScroll = std::max(0, int(uses.size()) - rows);
			if (maxScroll != m_maxScroll) OS::Invalidate();  // the prompts follow
			m_maxScroll = maxScroll;
			m_scroll = std::clamp(m_scroll, 0, m_maxScroll);
			if (m_maxScroll > 0) ScrollBar(c, y, rows * rowH, int(uses.size()) * rowH, m_scroll * rowH);
			uses.erase(uses.begin(), uses.begin() + m_scroll);
			int nameW = 0;
			for (const auto& u : uses) nameW = std::max(nameW, TextWidth(Tr(u.first.c_str()), sf));
			const int pctW = TextWidth("100.0%", sf);
			const int x0 = pad + nameW + int(sf * 0.7f), x1 = c.w - pad - pctW - int(sf * 0.7f);
			const int barH = std::max(4, int(sf * 0.32f));
			for (const auto& [name, used] : uses) {
				if (y + int(sf * 1.2f) > limit) break;
				std::snprintf(buf, sizeof(buf), "%.1f%%", used);
				Text(c, pad, y, Tr(name.c_str()), sf, kText);
				Text(c, c.w - pad - TextWidth(buf, sf), y, buf, sf, kDim);
				const int bary = y + int(sf * 0.62f) - barH / 2;
				Rect(c, x0, bary, std::max(0, x1 - x0), barH, kPanel);
				Rect(c, x0, bary, std::max(2, int((x1 - x0) * used / std::max(total, 0.001))), barH, kText);
				y += rowH;
			}
		}

	private:
		bool m_charging = false;  // Enter pressed at a charger: the game is faded out
		int  m_scroll = 0;        // first usage row shown
		int  m_maxScroll = 0;     // from the last frame
	};
}

namespace Apps
{
	OS::App& ChargeApp()
	{
		static Charge app;
		return app;
	}
}
