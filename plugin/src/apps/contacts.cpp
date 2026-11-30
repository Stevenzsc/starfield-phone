// Contacts app: the crew of the home ship (where they are, alive or not); a call can bring one to the player
// (the game side handles the "summon:<form ID>" command and answers with Ui::SetCallResult).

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
		kCall,
	};

	class Contacts final : public OS::App
	{
	public:
		Contacts() : App({ "contacts", "联系人", "人", 0xE716, 0.10f }) {}  // People icon

		void OnOpen() override
		{
			m_loaded = false;  // "loading" until the game side feeds the list
			m_sel = 0;
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			if (Screen() == kList) a_topics.emplace_back("contacts");
		}

		bool OnKey(OS::Key a_key) override
		{
			const int n = int(m_list.size());
			if (Screen() == kCall) {
				if (a_key != OS::Key::kEnter || m_callee.dead || !m_callee.formID) return false;
				char cmd[24];
				std::snprintf(cmd, sizeof(cmd), "summon:%08X", m_callee.formID);
				OS::Send(cmd);
				m_result = Tr("正在请求…");
				return true;
			}
			switch (a_key) {
			case OS::Key::kUp:
				if (n) m_sel = (m_sel + n - 1) % n;
				return true;
			case OS::Key::kDown:
				if (n) m_sel = (m_sel + 1) % n;
				return true;
			case OS::Key::kEnter:
				if (!n) return false;
				m_callee = m_list[std::size_t(std::clamp(m_sel, 0, n - 1))];
				m_result.clear();
				Push(kCall);
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kCall) DrawCall(c, a_y);
			else DrawList(c, a_y);
		}

		void Set(std::vector<Ui::Contact> a_list)
		{
			m_list = std::move(a_list);
			m_loaded = true;
			m_sel = std::clamp(m_sel, 0, std::max(0, int(m_list.size()) - 1));
		}
		void SetResult(std::string a_text) { m_result = std::move(a_text); }

	private:
		std::vector<Ui::Contact> m_list;
		bool                     m_loaded = false;
		int                      m_sel = 0;
		Ui::Contact              m_callee;  // on the call screen
		std::string              m_result;  // Tr("“收到，马上到。”") etc.

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   n = int(m_list.size());
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("呼叫") }, { Tr("退格"), Tr("返回") } }) : Prompts(c, { { Tr("退格"), Tr("返回") } });
			char        note[16] = "";
			if (n) std::snprintf(note, sizeof(note), Tr("%d 人"), n);
			int         y = Header(c, a_y, Tr("联系人"), n ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!m_loaded) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), f, kDim);
				return;
			}
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("没有船员"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("家园飞船的船员和跟随你的同伴会出现在这里"), sf, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int av = int(rowH * 0.7f);  // avatar size
			const int sel = std::clamp(m_sel, 0, n - 1);
			const int visible = std::max(1, (limit - y) / rowH);
			const int first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
			for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
				if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
				const auto& ct = m_list[i];
				const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int ax = pad + inner, ay = y + (rowH - 4 - av) / 2;
				Disc(c, ax + av / 2.0f, ay + av / 2.0f, av / 2.0f, ct.dead ? kDim : (ct.distance >= 0 ? kStripe[3] : kPanel));
				const auto ini = FirstChar(ct.name);
				TextCentered(c, ax + av / 2, ay + int(av * 0.18f), ini.c_str(), av * 0.55f, kText);
				const int tx = ax + av + inner;
				Text(c, tx, y + int(H * 0.008f), Fit(ct.name, f, c.w - pad - inner - tx).c_str(), f, fg);
				const std::string where = ct.dead ? Tr("已阵亡") : ct.where;
				Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(where, sf, c.w - pad - inner - tx).c_str(), sf,
					ct.distance >= 0 && !on ? kStripe[3] : dim);
				y += rowH;
			}
		}

		void DrawCall(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const auto& ct = m_callee;
			Prompts(c, { { "Enter", ct.dead ? "—" : Tr("叫过来") }, { Tr("退格"), Tr("挂断") } });
			const float big = std::max(18.0f, H * 0.065f), f = std::max(13.0f, H * 0.04f);
			const int   av = int(std::min(W * 0.4f, H * 0.2f));
			const int   cy = a_y + int(H * 0.1f) + av / 2;
			Ring(c, c.w / 2.0f, float(cy), av / 2.0f + av * 0.12f, 3, kStripe[1], 0.8f);
			Disc(c, c.w / 2.0f, float(cy), av / 2.0f, ct.dead ? kDim : kStripe[3]);
			const auto ini = FirstChar(ct.name);
			TextCentered(c, c.w / 2, cy - int(av * 0.3f), ini.c_str(), av * 0.55f, kText);
			int y = cy + av / 2 + int(av * 0.25f);
			TextCentered(c, c.w / 2, y, Fit(ct.name, big, c.w - 2 * Pad(c)).c_str(), big, kText);
			y += int(big * 1.5f);
			TextCentered(c, c.w / 2, y, Fit(ct.dead ? Tr("已阵亡") : ct.where, f, c.w - 2 * Pad(c)).c_str(), f, kDim);
			y += int(f * 2.2f);
			const std::string status = ct.dead ? Tr("无法接通") : (m_result.empty() ? Tr("通话中…") : m_result);
			TextCentered(c, c.w / 2, y, status.c_str(), f, ct.dead ? kWarn : kGold);
			// connected, not yet summoned: a button that says what Enter does (the prompt bar alone was missed)
			if (!ct.dead && m_result.empty()) {
				y += int(f * 2.4f);
				const std::string label = std::string(PromptKey("Enter")) + "   " + Tr("叫过来");
				const float       bf = f * 1.1f;
				const int         bw = std::max(int(W * 0.6f), TextWidth(label.c_str(), bf) + int(bf * 2.0f)), bh = int(bf * 2.2f);
				Rect(c, c.w / 2 - bw / 2, y, bw, bh, kSelBg);
				TextCentered(c, c.w / 2, y + (bh - int(bf * 1.3f)) / 2, label.c_str(), bf, kSelText);
				y += bh + int(f * 0.7f);
				TextCentered(c, c.w / 2, y, Tr("让对方传送到你身边"), f * 0.85f, kDim);
			}
		}
	};

	Contacts& Instance()
	{
		static Contacts app;
		return app;
	}
}

namespace Apps
{
	OS::App& ContactsApp() { return Instance(); }
}

// the game side's feed (ui.h)
namespace Ui
{
	void SetContacts(std::vector<Contact> a_list)
	{
		std::lock_guard lk(OS::Lock());
		Instance().Set(std::move(a_list));
		OS::Invalidate();
	}

	void SetCallResult(std::string a_text)
	{
		std::lock_guard lk(OS::Lock());
		Instance().SetResult(std::move(a_text));
		OS::Invalidate();
	}
}
