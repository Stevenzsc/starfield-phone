// External apps (StarPhoneAPI.h, wrapped by api.cpp): every app another plugin registers is an OS::App like the
// built-in ones, with a tile after them. Its page is a block page (os/blocks.h) the plugin sets as JSON; links, Back
// and raw keys go back to the plugin as events. Events are queued under the OS lock and sent by Ui::ExtPump on the
// game thread outside it (a handler may call back into the API).

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/blocks.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/svc/notify.h"
#include "os/svc/power.h"
#include "os/svc/signal.h"
#include "ui.h"
#include "web.h"

#include <algorithm>
#include <memory>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	constexpr int kMaxApps = 8;  // 21 tiles at most: five rows in portrait

	std::vector<Ui::ExtEvent> g_queue;            // events for the game thread (OS lock), sent by Ui::ExtPump
	int                       g_shown = -1;       // slot on screen
	bool                      g_phoneOut = false;  // phone out at the last ExtPump
	int                       g_language = 0;      // language at the last ExtPump, 0 = not sent yet

	class ExtApp final : public OS::App
	{
	public:
		explicit ExtApp(int a_slot) : App({ "", "", "", 0, 0.1f }), m_slot(a_slot) {}

		Ui::ExtAppDesc desc;
		Web::Page      page;
		Web::PageExtra extra;
		bool           hasPage = false;
		int            badge = 0;

		void Describe(Ui::ExtAppDesc a_desc)
		{
			desc = std::move(a_desc);
			m_glyph = Gfx::FirstChar(desc.nameZh);
			info = { desc.id.c_str(), desc.nameZh.c_str(), m_glyph.c_str(), desc.icon, desc.drain };
		}

		// the page key (layout, slider values)
		std::string Key() const { return "ext:" + desc.id + "/" + extra.id; }

		void SetPage(Web::Page a_page, Web::PageExtra a_extra)
		{
			// a slider whose "start" the app changed (or on a new page) shows the app's number, not the player's last
			// pick; slider values are kept by link index (links and sliders, in page order), see DrawBlocks
			auto starts = [](const Web::Page& a_p) {
				std::vector<float> v;
				for (const auto& b : a_p.blocks) {
					if (b.kind == Web::Kind::kLink) v.push_back(-1e30f);
					else if (b.kind == Web::Kind::kSlider) v.push_back(b.series.size() >= 4 ? b.series[2] : 0.0f);
				}
				return v;
			};
			const auto before = hasPage && a_extra.id == extra.id ? starts(page) : std::vector<float>{};
			const auto now = starts(a_page);
			const auto key = "ext:" + desc.id + "/" + a_extra.id;
			for (std::size_t i = 0; i < now.size(); ++i) {
				if (now[i] > -1e29f && (i >= before.size() || before[i] != now[i])) ForgetSlider(key, int(i));
			}
			if (!hasPage || a_extra.id != extra.id) {  // another page: from the top
				m_sel = -1;
				m_scroll = 0;
			}
			// "anim": slide like the built-in pages, only while this app is on screen
			if (a_extra.anim != 0 && g_shown == m_slot) {
				SelReset();  // the selection box appears in place on the new page
				OS::Transition(a_extra.anim);
			}
			page = std::move(a_page);
			extra = std::move(a_extra);
			hasPage = true;
			OS::Invalidate();
		}

		// the target of the selected link ("" none), for the raw key event
		std::string Selected() const
		{
			const BlockLink* l = m_layout.Link(Key(), m_sel);
			return l ? l->target : std::string{};
		}

		const char* Label() const override { return (Lang::English() ? desc.nameEn : desc.nameZh).c_str(); }
		int         Badge() const override { return badge; }

		void OnOpen() override
		{
			g_shown = m_slot;
			g_queue.push_back({ Ui::kExtOpen, m_slot });
		}

		void OnClose() override
		{
			g_shown = -1;
			g_queue.push_back({ Ui::kExtClose, m_slot });
		}

		bool OnKey(OS::Key a_key) override
		{
			const auto key = Key();
			switch (a_key) {
			case OS::Key::kDown:
			case OS::Key::kUp: return BlockNav(m_layout, key, a_key, m_sel, m_scroll);
			case OS::Key::kLeft:
			case OS::Key::kRight: return SliderStep(m_layout, key, m_sel, a_key == OS::Key::kRight);
			case OS::Key::kEnter: {
				const BlockLink* l = m_layout.Link(key, m_sel);
				if (!l) return false;
				g_queue.push_back({ Ui::kExtLink, m_slot, l->target });
				return true;
			}
			case OS::Key::kBack:  // the page's "back" link, else the system closes the app
				if (extra.back.empty()) return false;
				g_queue.push_back({ Ui::kExtLink, m_slot, extra.back });
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			const auto  key = Key();
			const auto  backLabel = Tr("返回");
			const BlockLink* l = m_layout.Link(key, m_sel);
			const int   bottom = l && l->slider ? Prompts(c, { { "←→", Tr("调整数量") }, { "Enter", Tr("确认") }, { Tr("退格"), backLabel } }) :
			                                      Prompts(c, { { "Enter", Tr("打开") }, { Tr("退格"), backLabel } });
			const float tf = std::max(18.0f, H * 0.062f);
			const auto  title = page.title.Empty() ? std::string(Label()) : page.title.Get();
			const int   top = Header(c, a_y, Fit(title, tf, c.w - 2 * pad).c_str());
			if (!hasPage) {
				m_layout = {};
				TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("加载中…"), std::max(13.0f, H * 0.04f), kDim);
				return;
			}
			DrawBlocks(c, top, bottom - int(H * 0.01f), page.blocks, { &desc.dir, nullptr }, key, m_sel, m_scroll, SelId(), m_layout);
		}

	private:
		const int        m_slot;
		std::string      m_glyph;  // first character of the Chinese name (no icon font, or icon 0)
		int              m_sel = -1, m_scroll = 0;  // selected link and scroll position on its page
		Kit::BlockLayout m_layout;
	};

	std::vector<std::unique_ptr<ExtApp>> g_apps;  // by slot; slots never move (an id registered again updates its slot)

	ExtApp* At(int a_app) { return a_app >= 0 && a_app < int(g_apps.size()) ? g_apps[std::size_t(a_app)].get() : nullptr; }
}

namespace Ui
{
	int ExtRegister(const ExtAppDesc& a_desc)
	{
		if (a_desc.id.empty() || a_desc.nameZh.empty()) {
			OS::Log("app api: an app needs an id and a Chinese name");
			return -1;
		}
		ExtAppDesc d = a_desc;
		d.drain = d.drain > 0.0f ? std::clamp(d.drain, 0.05f, 1.0f) : 0.1f;
		if (d.nameEn.empty()) d.nameEn = d.nameZh;
		Lang::AddRuntime(d.nameZh, d.nameEn);
		std::lock_guard lk(OS::Lock());
		int slot = -1;
		for (std::size_t i = 0; i < g_apps.size(); ++i) {
			if (g_apps[i]->desc.id == d.id) slot = int(i);
		}
		if (slot < 0) {
			if (int(g_apps.size()) >= kMaxApps) {
				OS::Log("app api: '%s' not added, the phone has room for %d apps", d.id.c_str(), kMaxApps);
				return -1;
			}
			slot = int(g_apps.size());
			g_apps.push_back(std::make_unique<ExtApp>(slot));
			g_apps.back()->Describe(std::move(d));
			OS::Register(*g_apps.back());
		} else {
			g_apps[std::size_t(slot)]->Describe(std::move(d));
		}
		OS::Log("app api: app %d '%s' (%s) registered", slot, g_apps[std::size_t(slot)]->desc.id.c_str(), g_apps[std::size_t(slot)]->desc.nameEn.c_str());
		OS::Invalidate();
		return slot;
	}

	bool ExtSetPage(int a_app, const std::string& a_json)
	{
		Web::Page      page;
		Web::PageExtra extra;
		std::string    error;
		const bool     ok = Web::ParsePage(a_json, page, extra, error);  // outside the lock: pages can be long
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return false;
		if (!ok) {
			OS::Log("app api: '%s' page not shown: %s", app->desc.id.c_str(), error.c_str());
			return false;
		}
		app->SetPage(std::move(page), std::move(extra));
		return true;
	}

	void ExtSetBadge(int a_app, int a_count)
	{
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app || app->badge == std::max(0, a_count)) return;
		app->badge = std::max(0, a_count);
		OS::Invalidate();
	}

	ExtState ExtGetState()
	{
		std::lock_guard lk(OS::Lock());
		ExtState s;
		s.battery = std::clamp(Svc::Power::Percent(), 0, 100);
		s.canCharge = Svc::Power::CanCharge();
		s.signal = Svc::Signal::Bars();
		s.language = Lang::English() ? 2 : 1;
		s.phoneOut = g_phoneOut;
		s.shownApp = g_shown;
		return s;
	}

	bool ExtKeyFirst(Key a_key)
	{
		static constexpr int kCodes[] = { 1, 2, 3, 4, 5, 6 };  // Key::kUp .. kBack -> STARPHONE_KEY_*
		if (a_key == Key::kBackHold) return false;  // always back to the app's first page
		std::function<int(const ExtEvent&)> fn;
		ExtEvent                            ev;
		{
			std::lock_guard lk(OS::Lock());
			const ExtApp* app = At(g_shown);
			if (!app || Svc::Power::Percent() <= 0) return false;
			fn = app->desc.onEvent;
			ev.type = kExtKey;
			ev.app = g_shown;
			ev.key = kCodes[int(a_key)];
			ev.target = app->Selected();
		}
		// outside the lock: the handler may call ExtSetPage
		return fn && fn(ev) != 0;
	}

	void ExtLog(const char* a_text) { OS::Log("%s", a_text); }

	bool ExtShown(int a_app)
	{
		std::lock_guard lk(OS::Lock());
		return a_app >= 0 && a_app == g_shown;
	}

	void ExtNotify(int a_app, std::string a_title, std::string a_text)
	{
		{
			std::lock_guard lk(OS::Lock());
			const ExtApp* app = At(a_app);
			if (!app) return;
			if (a_title.empty()) a_title = app->Label();
		}
		PushMessage(std::move(a_title), std::move(a_text));
	}

	void ExtPump(bool a_phoneOut)
	{
		std::vector<ExtEvent>                            events;
		std::vector<std::function<int(const ExtEvent&)>> handlers;
		{
			std::lock_guard lk(OS::Lock());
			// to every app: phone taken out / put away, language changed (the first pump only notes the language).
			// The window manager closed the app on screen before (OS::Pump): its close comes before "put away"
			auto everyone = [&](int a_type, int a_value) {
				for (int i = 0; i < int(g_apps.size()); ++i) g_queue.push_back({ a_type, i, {}, 0, a_value });
			};
			const int lang = Lang::English() ? 2 : 1;
			if (g_language != 0 && lang != g_language) everyone(kExtLanguage, lang);
			g_language = lang;
			if (a_phoneOut != g_phoneOut) everyone(kExtPhone, a_phoneOut ? 1 : 0);
			g_phoneOut = a_phoneOut;
			if (g_queue.empty()) return;
			events.swap(g_queue);
			for (const auto& ev : events) {
				const ExtApp* app = At(ev.app);
				handlers.push_back(app ? app->desc.onEvent : nullptr);
			}
		}
		// outside the lock: a handler may call ExtSetPage
		for (std::size_t i = 0; i < events.size(); ++i) {
			if (handlers[i]) handlers[i](events[i]);
		}
	}
}
