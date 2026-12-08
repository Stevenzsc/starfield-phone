// Quests app: the active quests grouped like the game's mission menu; Enter opens a quest's objectives, where Enter
// tracks or untracks it (the game side runs the "track:<form ID>:<0|1>" command).

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/os.h"
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kList = 0,
		kDetail,
	};

	class Quests final : public OS::App
	{
	public:
		Quests() : App({ "quests", "任务", "务", 0xE7C1, 0.10f }) {}  // Flag icon

		void OnOpen() override
		{
			m_loaded = false;
			m_sel = 0;
			m_first = 0;
			m_detail = 0;
		}

		void Wants(std::vector<std::string>& a_topics) const override { a_topics.emplace_back("quests"); }

		// home widget: the tracked quest (else the first one) and its first objective
		bool HasCard() const override { return true; }
		void CardWants(std::vector<std::string>& a_topics) const override { a_topics.emplace_back("quests"); }
		bool GetCard(OS::Card& a_card) const override
		{
			if (!m_loaded) return false;
			if (m_list.empty()) {
				a_card.text = Tr("没有进行中的任务");
				return true;
			}
			const auto* q = &m_list.front();
			for (const auto& x : m_list) {
				if (x.tracked) {
					q = &x;
					break;
				}
			}
			char n[48];
			std::snprintf(n, sizeof(n), Tr("%d 个进行中"), int(m_list.size()));
			a_card.title = std::string(Tr("任务")) + " · " + n;
			a_card.text = (q->tracked ? "◆ " : "") + q->name;
			if (!q->objectives.empty()) a_card.sub = q->objectives.front();
			return true;
		}

		bool OnPoint(int a_id) override
		{
			if (Screen() != kList || a_id < 0 || a_id >= int(m_list.size())) return false;
			m_sel = a_id;
			return true;
		}

		bool OnKey(OS::Key a_key) override
		{
			const int n = int(m_list.size());
			if (Screen() == kDetail) {
				const int nd = n ? int(m_list[std::size_t(std::clamp(m_sel, 0, n - 1))].details.size()) : 0;
				switch (a_key) {
				case OS::Key::kUp: m_detail = std::max(0, m_detail - 1); return true;
				case OS::Key::kDown: m_detail = std::min(std::max(0, nd - 1), m_detail + 1); return true;
				case OS::Key::kEnter: {
					if (!n) return false;
					const auto& q = m_list[std::size_t(std::clamp(m_sel, 0, n - 1))];
					char        cmd[32];
					std::snprintf(cmd, sizeof(cmd), "track:%08X:%d", q.formID, q.tracked ? 0 : 1);
					OS::Send(cmd);
					return true;
				}
				default: return false;
				}
			}
			switch (a_key) {
			case OS::Key::kUp: m_sel = std::max(0, m_sel - 1); return true;
			case OS::Key::kDown: m_sel = std::min(std::max(0, n - 1), m_sel + 1); return true;
			case OS::Key::kEnter:
				if (!n) return false;
				m_detail = 0;
				Push(kDetail);
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kDetail) DrawDetail(c, a_y);
			else DrawList(c, a_y);
		}

		// new list from the game side: the selection stays on the same quest
		void Set(std::vector<Ui::QuestEntry> a_list)
		{
			const std::uint32_t selected = m_sel < int(m_list.size()) ? m_list[std::size_t(m_sel)].formID : 0;
			m_list = std::move(a_list);
			for (int i = 0; selected && i < int(m_list.size()); ++i) {
				if (m_list[std::size_t(i)].formID == selected) {
					m_sel = i;
					break;
				}
			}
			m_loaded = true;
			m_sel = std::clamp(m_sel, 0, std::max(0, int(m_list.size()) - 1));
		}

	private:
		std::vector<Ui::QuestEntry> m_list;
		bool                        m_loaded = false;
		int                         m_sel = 0;     // selected quest
		int                         m_first = 0;   // first quest drawn (render side)
		int                         m_detail = 0;  // first objective row on the details screen

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const float nameF = std::max(13.0f, H * 0.044f);
			const float objF = std::max(11.0f, H * 0.035f);
			const bool  any = m_loaded && !m_list.empty();
			const int   selIdx = any ? std::clamp(m_sel, 0, int(m_list.size()) - 1) : 0;
			const int   bottom = any ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("详情") }, { Tr("退格"), Tr("返回") } }) :
			                           Prompts(c, { { Tr("退格"), Tr("返回") } });
			char        note[32] = "";
			if (any) {
				std::snprintf(note, sizeof(note), "%d / %d", selIdx + 1, int(m_list.size()));
			}
			int y = Header(c, a_y, Tr("任务"), any ? note : nullptr);
			if (!m_loaded) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), nameF, kDim);
				return;
			}
			if (m_list.empty()) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有进行中的任务"), nameF, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.025f);  // text inset inside the selection block
			const int n = int(m_list.size());
			// layout of every quest: section header (where the type changes), wrapped name and objectives
			struct Block
			{
				bool                                  header = false;
				std::vector<std::string>              name;
				std::vector<std::vector<std::string>> obj;
				int                                   h = 0;  // name + objectives
			};
			std::vector<Block> blocks(static_cast<std::size_t>(n));  // not std::size_t(n): that parses as a function declaration
			for (int i = 0; i < n; ++i) {
				const auto& q = m_list[i];
				auto&       b = blocks[i];
				b.name = Wrap(q.tracked ? "◆ " + q.name : q.name, nameF, c.w - 2 * pad - 2 * inner);
				b.h = int(nameF * 1.3f) * int(b.name.size());
				for (const auto& o : q.objectives) {
					b.obj.push_back(Wrap(o, objF, c.w - 2 * pad - 2 * inner - int(objF * 1.2f)));
					b.h += int(objF * 1.3f) * int(b.obj.back().size());
				}
			}
			const int headerH = int(objF * 1.6f), gapH = int(H * 0.028f);
			auto hasHeader = [&](int i, int a_first) { return !m_list[i].group.empty() && (i == a_first || m_list[i].group != m_list[i - 1].group); };
			// first quest shown: keep the previous one, scroll only as far as needed to show the selected quest whole
			int first = std::clamp(m_first, 0, selIdx);
			for (;;) {
				int h = 0;
				for (int i = first; i <= selIdx; ++i) h += (hasHeader(i, first) ? headerH : 0) + blocks[i].h + (i < selIdx ? gapH : 0);
				if (first >= selIdx || y + h <= limit) break;
				++first;
			}
			m_first = first;
			// the selection box (slides between quests)
			int selY = y;
			for (int i = first; i < selIdx; ++i) selY += (hasHeader(i, first) ? headerH : 0) + blocks[i].h + gapH;
			selY += hasHeader(selIdx, first) ? headerH : 0;
			const FRect box = SelBox(SelId(), { pad, selY - int(H * 0.008f), c.w - 2 * pad,
			                                          std::min(blocks[selIdx].h, limit - selY) + int(H * 0.016f) });
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			int shown = 0;
			ListArea(y - int(H * 0.008f), limit + int(H * 0.008f));
			for (int i = first; i < n; ++i) {
				const auto& q = m_list[i];
				RowMark(i, y);
				// section header at the top of the page and wherever the quest type changes
				if (hasHeader(i, first)) {
					if (shown > 0 && y + int(objF * 1.8f) + int(nameF * 1.3f) > limit) {
						break;
					}
					Text(c, pad, y, q.group.c_str(), objF * 0.92f, kStripe[1]);
					const int gw = TextWidth(q.group.c_str(), objF * 0.92f) + int(objF * 0.6f);
					Rect(c, pad + gw, y + int(objF * 0.62f), c.w - 2 * pad - gw, 1, kLine);
					y += headerH;
				}
				if (y < limit) Hit(i, { pad, y - int(H * 0.008f), c.w - 2 * pad, std::min(blocks[i].h, limit - y) + int(H * 0.016f) });
				const auto& nameLines = blocks[i].name;
				const auto& objLines = blocks[i].obj;
				const int   blockH = blocks[i].h;
				if (shown > 0 && y + int(nameF * 1.3f) * int(nameLines.size()) > limit) {
					break;
				}
				const bool sel = Covered(box, pad, y - int(H * 0.008f), c.w - 2 * pad, std::min(blockH, limit - y) + int(H * 0.016f));
				const Rgb nameColor = sel ? kSelText : (q.tracked ? kGold : kText);
				const Rgb objColor = sel ? Rgb{ 70, 76, 84 } : kDim;
				for (const auto& l : nameLines) {
					Text(c, pad + inner, y, l.c_str(), nameF, nameColor);
					y += int(nameF * 1.3f);
				}
				for (const auto& lines : objLines) {
					for (std::size_t k = 0; k < lines.size(); ++k) {
						if (y + int(objF * 1.3f) > limit) break;
						if (k == 0) Text(c, pad + inner, y, "·", objF, objColor);
						Text(c, pad + inner + int(objF * 1.2f), y, lines[k].c_str(), objF, objColor);
						y += int(objF * 1.3f);
					}
				}
				y += int(H * 0.028f);
				++shown;
				if (y > limit) break;
			}
		}

		// one quest: name, tracking, every displayed objective (open box = in progress, check = done, cross = failed)
		void DrawDetail(Canvas& c, int a_y)
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			const float nameF = std::max(15.0f, H * 0.05f);
			const float objF = std::max(11.0f, H * 0.037f);
			if (m_list.empty()) {
				Prompts(c, { { Tr("退格"), Tr("返回") } });
				const int y = Header(c, a_y, Tr("任务详情"));
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有进行中的任务"), nameF * 0.85f, kDim);
				return;
			}
			const auto& q = m_list[std::clamp(m_sel, 0, int(m_list.size()) - 1)];
			const int   bottom = Prompts(c, { { "↑↓", Tr("滚动") }, { "Enter", q.tracked ? Tr("取消追踪") : Tr("追踪") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("任务详情"), q.group.c_str());
			for (const auto& l : Wrap(q.name, nameF, c.w - 2 * pad)) {
				Text(c, pad, y, l.c_str(), nameF, q.tracked ? kGold : kText);
				y += int(nameF * 1.3f);
			}
			Text(c, pad, y + int(objF * 0.2f), q.tracked ? Tr("◆ 正在追踪") : Tr("未追踪"), objF, q.tracked ? kGold : kDim);
			y += int(objF * 1.9f);
			Rect(c, pad, y, c.w - 2 * pad, 1, kLine);
			y += int(H * 0.02f);
			const int limit = bottom - int(H * 0.01f);
			const int indent = int(objF * 1.6f);
			const int n = int(q.details.size());
			ListArea(y, limit);
			for (int i = std::clamp(m_detail, 0, std::max(0, n - 1)); i < n; ++i) {
				const auto& o = q.details[i];
				RowMark(i, y);
				if (y + int(objF * 1.3f) > limit) break;
				const Rgb col = o.state == 1 ? kText : (o.state == 2 ? kDim : kWarn);
				const int ms = int(objF * 0.6f), mx = pad + int(objF * 0.2f), my = y + int(objF * 0.35f);
				if (o.state == 1) {
					Frame(c, mx, my, ms, ms, 2, kText);
				} else if (o.state == 2) {
					if (HasIcon(0xE73E)) Icon(c, mx + ms / 2, my + ms / 2, 0xE73E, objF * 0.8f, kDim);
					else Rect(c, mx, my, ms, ms, kDim);
				} else {
					Text(c, mx, y, "×", objF, kWarn);
				}
				for (const auto& l : Wrap(o.text, objF, c.w - 2 * pad - indent)) {
					if (y + int(objF * 1.3f) > limit) break;
					Text(c, pad + indent, y, l.c_str(), objF, col);
					y += int(objF * 1.3f);
				}
				y += int(objF * 0.55f);
			}
		}
	};

	Quests& Instance()
	{
		static Quests app;
		return app;
	}
}

namespace Apps
{
	OS::App& QuestsApp() { return Instance(); }
}

namespace Ui
{
	void SetQuests(std::vector<QuestEntry> a_quests)
	{
		std::lock_guard lk(OS::Lock());
		Instance().Set(std::move(a_quests));
		OS::Invalidate();
	}
}
