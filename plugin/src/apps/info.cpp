// Info apps: label / value pages filled by the game side ("info:<page>" topics). Profile has three tabs (character,
// ship, outposts, Left / Right), Star map one page.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/os.h"
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using Ui::Info;

	struct Tab
	{
		Info        page;
		const char* topic;  // data feed
		const char* label;  // Chinese tab label (Tr)
		const char* empty;  // Chinese text when there is nothing to show
	};
	constexpr Tab kProfileTabs[] = {
		{ Info::kCharacter, "info:character", "角色", "暂无数据" },
		{ Info::kShip, "info:ship", "飞船", "没有家园飞船" },
		{ Info::kOutposts, "info:outposts", "哨站", "没有找到哨站" },
	};
	constexpr Tab kMapTabs[] = { { Info::kMap, "info:map", "星图", "暂无数据" } };

	// the last rows of each page (OS lock); a page shows "loading" until its rows arrive after it was opened
	std::vector<Ui::InfoRow> g_rows[7];
	bool                     g_fresh[7]{};

	class InfoApp final : public OS::App
	{
	public:
		InfoApp(const OS::AppInfo& a_info, std::span<const Tab> a_tabs) : App(a_info), m_tabs(a_tabs) {}

		void OnOpen() override
		{
			m_scroll = 0;
			Reload();
		}

		void Wants(std::vector<std::string>& a_topics) const override { a_topics.emplace_back(Shown().topic); }

		bool OnKey(OS::Key a_key) override
		{
			const int n = int(g_rows[int(Shown().page)].size());
			const int tabs = int(m_tabs.size());
			switch (a_key) {
			case OS::Key::kUp: m_scroll = std::max(0, m_scroll - 1); return true;
			case OS::Key::kDown: m_scroll = std::min(std::max(0, n - 1), m_scroll + 1); return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (tabs < 2) return false;
				m_tab = (m_tab + (a_key == OS::Key::kRight ? 1 : tabs - 1)) % tabs;
				m_scroll = 0;
				Reload();
				return true;
			default: return false;
			}
		}

		// the mouse: a click on a tab opens it (the cursor passing over does nothing)
		bool OnPoint(int a_id) override
		{
			if (a_id < 0 || a_id >= int(m_tabs.size()) || m_tabs.size() < 2 || !PointerClicking()) return false;
			PointerHandled();
			if (a_id == m_tab) return false;
			m_tab = a_id;
			m_scroll = 0;
			Reload();
			return true;
		}

		void Draw(Canvas& c, int a_y) override
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const bool  tabs = m_tabs.size() > 1;
			const int   bottom = tabs ? Prompts(c, { { "←→", Tr("切换") }, { "↑↓", Tr("滚动") }, { Tr("退格"), Tr("返回") } }) :
			                            Prompts(c, { { "↑↓", Tr("滚动") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr(info.nameZh));
			const float f = std::max(13.0f, H * 0.042f);
			if (tabs) {  // tab strip, the open one filled
				const float tf = f * 0.85f;
				const int   th = int(tf * 1.9f);
				const int   tw = (c.w - 2 * pad) / int(m_tabs.size());
				for (int i = 0; i < int(m_tabs.size()); ++i) {
					const int  tx = pad + i * tw;
					const bool on = i == m_tab;
					Rect(c, tx + 2, y, tw - 4, th, on ? kSelBg : kPanel, on ? 1.0f : 0.75f);
					Hit(i, { tx + 2, y, tw - 4, th });
					TextCentered(c, tx + tw / 2, y + int((th - tf * 1.2f) / 2), Tr(m_tabs[std::size_t(i)].label), tf, on ? kSelText : kDim);
				}
				y += th + int(H * 0.02f);
			}
			const Tab& tab = Shown();
			const auto& rows = g_rows[int(tab.page)];
			if (!g_fresh[int(tab.page)]) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), f, kDim);
				return;
			}
			if (rows.empty()) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr(tab.empty), f, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.02f);
			const int barH = std::max(3, int(H * 0.008f));
			const int n = int(rows.size());
			ListArea(y, limit);
			for (int i = std::clamp(m_scroll, 0, n - 1); i < n; ++i) {
				const auto& r = rows[i];
				RowMark(i, y);
				if (r.header) {
					if (y + int(f * 1.7f) > limit) break;
					y += int(f * 0.3f);
					const float hf = f * 0.8f;
					Text(c, pad, y, r.label.c_str(), hf, kStripe[1]);
					const int gw = TextWidth(r.label.c_str(), hf) + int(hf * 0.6f);
					Rect(c, pad + gw, y + int(hf * 0.62f), c.w - 2 * pad - gw, 1, kLine);
					y += int(f * 1.4f);
					continue;
				}
				const int lw = TextWidth(r.label.c_str(), f);
				const int avail = c.w - 2 * pad - 2 * inner;
				const int vw = TextWidth(r.value.c_str(), f);
				const bool twoLines = lw + int(f) + vw > avail;
				const auto valueLines = twoLines ? Wrap(r.value, f, avail) : std::vector<std::string>{ r.value };
				int h = int(f * 1.5f) + (twoLines ? int(f * 1.3f) * int(valueLines.size()) : 0) + (r.fraction >= 0 ? barH + int(f * 0.4f) : 0);
				if (y + h > limit) break;
				Text(c, pad + inner, y, r.label.c_str(), f, kDim);
				int yy = y;
				if (twoLines) {
					for (const auto& l : valueLines) {
						yy += int(f * 1.3f);
						Text(c, pad + inner, yy, l.c_str(), f, kText);
					}
				} else {
					Text(c, c.w - pad - inner - vw, y, r.value.c_str(), f, kText);
				}
				if (r.fraction >= 0) {
					const int by = yy + int(f * 1.4f);
					const int bw = c.w - 2 * pad - 2 * inner;
					Rect(c, pad + inner, by, bw, barH, kPanel);
					Rect(c, pad + inner, by, int(bw * r.fraction), barH, r.fraction < 0.25f ? kWarn : kText);
				}
				y += h + int(f * 0.35f);
				Rect(c, pad, y - int(f * 0.2f), c.w - 2 * pad, 1, kLine, 0.5f);
			}
		}

	private:
		std::span<const Tab> m_tabs;
		int                  m_tab = 0;     // kept between openings
		int                  m_scroll = 0;  // first row shown

		const Tab& Shown() const { return m_tabs[std::size_t(m_tab)]; }

	public:
		// home widget (Profile only): where the player is, the planet's temperature and gravity, credits
		bool HasCard() const override { return m_tabs.size() > 1; }
		void CardWants(std::vector<std::string>& a_topics) const override { a_topics.emplace_back("info:card"); }
		bool GetCard(OS::Card& a_card) const override
		{
			const auto& rows = g_rows[int(Info::kCard)];
			if (!g_fresh[int(Info::kCard)] || rows.empty()) return false;
			auto get = [&](const char* a_key) {
				for (const auto& r : rows) {
					if (r.label == a_key) return r.value;
				}
				return std::string{};
			};
			const auto place = get("place"), where = get("where"), weather = get("weather"), credits = get("credits");
			a_card.title = where.empty() ? std::string{} : std::string(Tr("档案")) + " · " + where;
			a_card.text = place.empty() ? std::string(Tr("位置未知")) : place;
			a_card.sub = weather;
			if (!credits.empty()) a_card.sub += (a_card.sub.empty() ? "" : " · ") + credits + " cr";
			return true;
		}

	private:
		void       Reload() { g_fresh[int(Shown().page)] = false; }  // "loading" until the game side answers
	};

	InfoApp g_profile({ "profile", "档案", "档", 0xE77B, 0.15f }, kProfileTabs);  // Contact icon
	InfoApp g_map({ "map", "星图", "星", 0xE774, 0.25f }, kMapTabs);              // Globe icon
}

namespace Apps
{
	OS::App& ProfileApp() { return g_profile; }
	OS::App& MapApp() { return g_map; }
}

namespace Ui
{
	const std::vector<InfoRow>& InfoRows(Info a_page, bool* a_fresh)
	{
		static const std::vector<InfoRow> kNone;
		const int i = int(a_page);
		if (i <= 0 || i >= int(std::size(g_rows))) return kNone;
		if (a_fresh) *a_fresh = g_fresh[i];
		return g_rows[i];
	}

	void SetInfo(Info a_page, std::vector<InfoRow> a_rows)
	{
		std::lock_guard lk(OS::Lock());
		const int i = int(a_page);
		if (i <= 0 || i >= int(std::size(g_rows))) return;
		g_rows[i] = std::move(a_rows);
		g_fresh[i] = true;
		OS::Invalidate();
	}
}
