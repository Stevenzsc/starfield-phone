// Messages app: what the notification service collected (objective updates, level-ups, battery warnings, apps),
// newest first. Enter twice clears them all.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/svc/notify.h"
#include "os/svc/settings.h"
#include "os/os.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	class Messages final : public OS::App
	{
	public:
		Messages() : App({ "messages", "消息", "信", 0xE8BD, 0.10f }) {}  // Message icon

		void OnOpen() override
		{
			m_scroll = 0;
			m_confirm = false;
			m_seq = Svc::Notify::Seq();
			Svc::Notify::MarkRead();
			Svc::Notify::SetReading(true);  // new ones arrive read while the list is open
		}

		void OnClose() override { Svc::Notify::SetReading(false); }
		int  Badge() const override { return Svc::Notify::Unread(); }
		bool Banners() const override { return false; }  // the new message shows in the list
		unsigned Seq() const override { return Svc::Notify::Seq() * 131u + unsigned(Svc::Notify::Unread()); }

		// home widget: the newest message and the unread count
		bool HasCard() const override { return true; }
		bool GetCard(OS::Card& a_card) const override
		{
			const int unread = Svc::Notify::Unread();
			if (unread > 0) {
				char t[64];
				std::snprintf(t, sizeof(t), Tr("%d 条未读"), unread);
				a_card.title = std::string(Tr("消息")) + " · " + t;
			}
			const auto& list = Svc::Notify::Messages();
			if (list.empty()) {
				a_card.text = Tr("没有消息");
				return true;
			}
			a_card.text = list.front().title;
			a_card.sub = list.front().text;
			return true;
		}

		// what becomes a message, the banner, how many are kept
		void Options(std::vector<std::pair<std::string, std::string>>& a_rows) const override
		{
			const auto& v = Svc::Settings::Get();
			auto onOff = [](bool a_on) { return std::string(a_on ? Tr("开") : Tr("关")); };
			a_rows.emplace_back(Tr("新任务目标"), onOff(v.msgObjective));
			a_rows.emplace_back(Tr("目标完成或失败"), onOff(v.msgQuestDone));
			a_rows.emplace_back(Tr("角色升级"), onOff(v.msgLevel));
			a_rows.emplace_back(Tr("电量提醒"), onOff(v.msgBattery));
			a_rows.emplace_back(Tr("应用通知"), onOff(v.msgApps));
			a_rows.emplace_back(Tr("消息横幅"), onOff(v.msgBanner));
			char keep[32];
			std::snprintf(keep, sizeof(keep), Tr("%d 条"), Svc::Settings::kMsgKeep[std::size_t(v.msgKeep)]);
			a_rows.emplace_back(Tr("最多保留"), keep);
		}

		void ChangeOption(int a_row, int a_dir) override
		{
			auto v = Svc::Settings::Get();
			switch (a_row) {
			case 0: v.msgObjective = !v.msgObjective; break;
			case 1: v.msgQuestDone = !v.msgQuestDone; break;
			case 2: v.msgLevel = !v.msgLevel; break;
			case 3: v.msgBattery = !v.msgBattery; break;
			case 4: v.msgApps = !v.msgApps; break;
			case 5: v.msgBanner = !v.msgBanner; break;
			case 6: {
				const int n = int(std::size(Svc::Settings::kMsgKeep));
				v.msgKeep = (v.msgKeep + a_dir + n) % n;
				break;
			}
			default: return;
			}
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			OS::Invalidate();
		}

		bool OnKey(OS::Key a_key) override
		{
			const bool confirm = m_confirm;
			m_confirm = false;
			const int n = int(Svc::Notify::Messages().size());
			switch (a_key) {
			case OS::Key::kUp: m_scroll = std::max(0, m_scroll - 1); return true;
			case OS::Key::kDown: m_scroll = std::min(std::max(0, n - 1), m_scroll + 1); return true;
			case OS::Key::kEnter:
				if (!n) return false;
				if (confirm) {
					Svc::Notify::Clear();
					m_scroll = 0;
				} else {
					m_confirm = true;  // the next Enter clears
				}
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Svc::Notify::Seq() != m_seq) {  // a new message (or another character's list): back to the top
				m_seq = Svc::Notify::Seq();
				m_scroll = 0;
			}
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   n = int(Svc::Notify::Messages().size());
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("滚动") }, { "Enter", m_confirm ? Tr("确认清除") : Tr("全部清除") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			char note[16] = "";
			if (n) {
				std::snprintf(note, sizeof(note), Tr("%d 条"), n);
			}
			int         y = Header(c, a_y, Tr("消息"), n ? note : nullptr);
			const float textF = std::max(12.0f, H * 0.038f);
			const float titleF = textF * 0.82f;
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("没有消息"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("任务目标更新、升级会出现在这里"), textF * 0.9f, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int gap = int(H * 0.015f);
			int       shown = 0;
			ListArea(y, limit);
			for (int i = std::clamp(m_scroll, 0, n - 1); i < n; ++i) {
				const auto& m = Svc::Notify::Messages()[i];
				RowMark(i, y);
				const auto  lines = Wrap(m.text, textF, c.w - 2 * pad - 2 * inner);
				const int   h = int(titleF * 1.7f) + int(textF * 1.3f) * int(lines.size()) + int(textF * 0.5f);
				if (shown > 0 && y + h > limit) break;
				Rect(c, pad, y, c.w - 2 * pad, std::min(h, limit - y), kPanel, 0.9f);
				Rect(c, pad, y, 3, std::min(h, limit - y), kStripe[1]);
				const int sw = TextWidth(m.stamp.c_str(), titleF);
				Text(c, pad + inner, y + int(titleF * 0.4f), Fit(m.title, titleF, c.w - 2 * pad - 3 * inner - sw).c_str(), titleF, kStripe[1]);
				Text(c, c.w - pad - inner - sw, y + int(titleF * 0.4f), m.stamp.c_str(), titleF, kDim);
				int ty = y + int(titleF * 1.7f);
				for (const auto& l : lines) {
					if (ty + int(textF * 1.3f) > limit) break;
					Text(c, pad + inner, ty, l.c_str(), textF, kText);
					ty += int(textF * 1.3f);
				}
				y += h + gap;
				++shown;
				if (y > limit) break;
			}
		}

	private:
		int      m_scroll = 0;  // first message shown
		bool     m_confirm = false;
		unsigned m_seq = 0;
	};
}

namespace Apps
{
	OS::App& MessagesApp()
	{
		static Messages app;
		return app;
	}
}
