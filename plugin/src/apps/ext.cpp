// External apps (StarPhoneAPI.h, wrapped by api.cpp): every app another plugin registers is an OS::App like the
// built-in ones, with a tile after them. Its page is a block page (os/blocks.h) the plugin sets as JSON; links, Back
// and raw keys go back to the plugin as events. Events are queued under the OS lock and sent by Ui::ExtPump on the
// game thread outside it (a handler may call back into the API).
// Also here: the system UI the apps open (keyboard, dialogs), their timers, pictures, saved values and game data.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/blocks.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/events.h"
#include "os/svc/notify.h"
#include "os/svc/power.h"
#include "os/svc/signal.h"
#include "os/sysui.h"
#include "ui.h"
#include "web.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using clock = std::chrono::steady_clock;

	constexpr int kMaxApps = 8;  // 21 tiles at most: five rows in portrait

	std::vector<Ui::ExtEvent> g_queue;            // events for the game thread (OS lock), sent by Ui::ExtPump
	int                       g_shown = -1;       // slot on screen
	bool                      g_phoneOut = false;  // phone out at the last ExtPump
	std::string               g_language;          // language code at the last ExtPump, empty = not sent yet
	int                       g_openTarget = -1;   // slot that opens on its settings page next (ExtOpenSettings)

	class ExtApp final : public OS::App
	{
	public:
		explicit ExtApp(int a_slot) : App({ "", "", "", 0, 0.1f }), m_slot(a_slot), m_mem("ext" + std::to_string(a_slot) + "/") {}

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
		// picture keys of this app (Kit::PutImage)
		const std::string& MemPrefix() const { return m_mem; }

		void SetPage(Web::Page a_page, Web::PageExtra a_extra)
		{
			// a slider whose "start" the app changed (or on a new page) shows the app's number, not the player's last
			// pick; slider values are kept by link index (every selectable block, in page order), see DrawBlocks
			auto starts = [](const Web::Page& a_p) {
				std::vector<float> v;
				for (const auto& b : a_p.blocks) {
					if (b.kind == Web::Kind::kSlider) v.push_back(b.series.size() >= 4 ? b.series[2] : 0.0f);
					else if (b.kind == Web::Kind::kLink || b.kind == Web::Kind::kToggle || b.kind == Web::Kind::kInput || b.kind == Web::Kind::kChoice)
						v.push_back(-1e30f);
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

		const char* Label() const override { return Lang::Pick(desc.nameZh, desc.nameEn).c_str(); }
		int         Badge() const override { return badge; }

		void OnOpen() override
		{
			g_shown = m_slot;
			Ui::ExtEvent ev{ Ui::kExtOpen, m_slot };
			if (g_openTarget == m_slot) ev.target = "settings";
			g_openTarget = -1;
			g_queue.push_back(std::move(ev));
		}

		void OnClose() override
		{
			g_shown = -1;
			g_queue.push_back({ Ui::kExtClose, m_slot });
		}

		bool OnKey(OS::Key a_key) override
		{
			const auto       key = Key();
			const BlockLink* l = m_layout.Link(key, m_sel);
			Web::Block*      b = l && l->block >= 0 && l->block < int(page.blocks.size()) ? &page.blocks[std::size_t(l->block)] : nullptr;
			switch (a_key) {
			case OS::Key::kDown:
			case OS::Key::kUp: return BlockNav(m_layout, key, a_key, m_sel, m_scroll);
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (b && l->kind == Web::Kind::kChoice) {
					// one of: the next option (no wrap); tabs send the link at once
					const int n = int(b->options.size());
					const int v = std::clamp(int(b->series.empty() ? 0 : b->series[0]) + (a_key == OS::Key::kRight ? 1 : -1), 0, std::max(0, n - 1));
					if (b->series.empty() || v == int(b->series[0])) return false;
					b->series[0] = float(v);
					if (b->series.size() >= 2 && b->series[1] > 0.5f) Link(Web::Expand(b->target, { { "i", std::to_string(v) } }));
					OS::Invalidate();
					return true;
				}
				return SliderStep(m_layout, key, m_sel, a_key == OS::Key::kRight);
			case OS::Key::kEnter: {
				if (!l) return false;
				if (b && l->kind == Web::Kind::kToggle) {
					b->fraction = b->fraction > 0.5f ? 0.0f : 1.0f;  // flips at once; the app may set another page
					Link(Web::Expand(b->target, { { "on", b->fraction > 0.5f ? "1" : "0" } }));
					OS::Invalidate();
					return true;
				}
				if (b && l->kind == Web::Kind::kInput) {
					OS::KeyboardSetup s;
					s.hint = b->hint.Get().empty() ? b->text.Get() : b->hint.Get();
					s.text = b->value.zh;
					s.enter = "确定";
					s.maxLen = std::size_t(b->series.empty() ? 64 : b->series[0]);
					s.allowEmpty = true;
					const int         slot = m_slot;
					const int         index = l->block;
					const std::string target = b->target;
					const std::string pageId = extra.id;
					s.done = [this, slot, index, target, pageId](const std::string& a_text) {
						if (extra.id == pageId && index < int(page.blocks.size()) && page.blocks[std::size_t(index)].kind == Web::Kind::kInput) {
							page.blocks[std::size_t(index)].value = { a_text, {} };
						}
						Ui::ExtEvent ev{ Ui::kExtText, slot, target, 0, 1 };
						ev.text = a_text;
						g_queue.push_back(std::move(ev));
					};
					OS::OpenKeyboard(std::move(s));
					return true;
				}
				Link(l->target);
				return true;
			}
			case OS::Key::kBack:  // the page's "back" link, else the system closes the app
				if (extra.back.empty()) return false;
				Link(extra.back);
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			const float      H = float(c.h);
			const int        pad = Pad(c);
			const auto       key = Key();
			const auto       backLabel = Tr("返回");
			const BlockLink* l = m_layout.Link(key, m_sel);
			int              bottom = 0;
			if (l && (l->slider || l->kind == Web::Kind::kChoice)) {
				bottom = Prompts(c, { { "←→", Tr(l->slider ? "调整数量" : "选择") }, { "Enter", Tr("确认") }, { Tr("退格"), backLabel } });
			} else if (l && l->kind == Web::Kind::kToggle) {
				bottom = Prompts(c, { { "Enter", Tr("切换") }, { Tr("退格"), backLabel } });
			} else if (l && l->kind == Web::Kind::kInput) {
				bottom = Prompts(c, { { "Enter", Tr("输入") }, { Tr("退格"), backLabel } });
			} else {
				bottom = Prompts(c, { { "Enter", Tr("打开") }, { Tr("退格"), backLabel } });
			}
			const float tf = std::max(18.0f, H * 0.062f);
			const auto  title = page.title.Empty() ? std::string(Label()) : page.title.Get();
			const int   top = Header(c, a_y, Fit(title, tf, c.w - 2 * pad).c_str());
			if (!hasPage) {
				m_layout = {};
				TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("加载中…"), std::max(13.0f, H * 0.04f), kDim);
				return;
			}
			DrawBlocks(c, top, bottom - int(H * 0.01f), page.blocks, { &desc.dir, nullptr, &m_mem }, key, m_sel, m_scroll, SelId(), m_layout);
		}

	private:
		const int        m_slot;
		const std::string m_mem;  // "ext<slot>/": picture key prefix
		std::string      m_glyph;  // first character of the Chinese name (no icon font, or icon 0)
		int              m_sel = -1, m_scroll = 0;  // selected link and scroll position on its page
		Kit::BlockLayout m_layout;

		void Link(std::string a_target) { g_queue.push_back({ Ui::kExtLink, m_slot, std::move(a_target) }); }
	};

	std::vector<std::unique_ptr<ExtApp>> g_apps;  // by slot; slots never move (an id registered again updates its slot)

	ExtApp* At(int a_app) { return a_app >= 0 && a_app < int(g_apps.size()) ? g_apps[std::size_t(a_app)].get() : nullptr; }

	// ---- timers (OS lock) ----
	struct Timer
	{
		int               app = -1;
		std::string       tag;
		clock::duration   every{};
		clock::time_point next{};
		bool              repeat = false;
	};
	std::vector<Timer> g_timers;
	constexpr std::size_t kMaxTimers = 16;  // per app

	// ---- saved values (OS lock): one JSON object per app and scope ----
	std::wstring g_globalDir, g_charDir;
	struct Store
	{
		bool                               loaded = false;
		std::map<std::string, std::string> values;
	};
	std::map<std::string, Store> g_stores;  // "<scope>|<app id>"

	std::filesystem::path StorePath(const ExtApp& a_app, int a_scope)
	{
		const auto& dir = a_scope == 1 ? g_charDir : g_globalDir;
		if (dir.empty()) return {};
		// the id is the file name: keep it to safe characters
		std::string name;
		for (char ch : a_app.desc.id) name += (std::isalnum(static_cast<unsigned char>(ch)) || ch == '.' || ch == '-' || ch == '_') ? ch : '_';
		return std::filesystem::path(dir) / (name + ".json");
	}

	Store* StoreOf(const ExtApp& a_app, int a_scope)
	{
		if (a_scope != 0 && a_scope != 1) return nullptr;
		const auto path = StorePath(a_app, a_scope);
		if (path.empty()) return nullptr;
		auto& s = g_stores[std::to_string(a_scope) + "|" + a_app.desc.id];
		if (!s.loaded) {
			s.loaded = true;
			std::ifstream in(path, std::ios::binary);
			if (in) {
				const auto j = nlohmann::json::parse(in, nullptr, false);
				if (j.is_object()) {
					for (const auto& [k, v] : j.items()) {
						if (v.is_string()) s.values[k] = v.get<std::string>();
					}
				}
			}
		}
		return &s;
	}

	bool SaveStore(const ExtApp& a_app, int a_scope, const Store& a_store)
	{
		const auto      path = StorePath(a_app, a_scope);
		std::error_code ec;
		std::filesystem::create_directories(path.parent_path(), ec);
		nlohmann::json j = nlohmann::json::object();
		for (const auto& [k, v] : a_store.values) j[k] = v;
		const auto    tmp = path.wstring() + L".tmp";
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) return false;
		out << j.dump(1, '\t', false, nlohmann::json::error_handler_t::replace);
		out.close();
		std::filesystem::rename(tmp, path, ec);
		return !ec;
	}

	// ---- game data (OS lock) ----
	std::map<std::string, std::string> g_game;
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
		s.language = Lang::Chinese() ? 1 : 2;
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
			if (!app || Svc::Power::Percent() <= 0 || SysUi::Open()) return false;  // the keyboard / a dialog takes keys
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

	int ExtOpenKeyboard(int a_app, std::string a_tag, std::string a_hint, std::string a_text, int a_maxLen)
	{
		std::lock_guard lk(OS::Lock());
		if (!At(a_app) || a_app != g_shown || !g_phoneOut) return -1;
		OS::KeyboardSetup s;
		s.hint = std::move(a_hint);
		s.text = std::move(a_text);
		s.enter = "确定";
		s.maxLen = std::size_t(std::clamp(a_maxLen > 0 ? a_maxLen : 64, 1, 256));
		s.allowEmpty = true;
		s.done = [a_app, a_tag](const std::string& a_typed) {
			ExtEvent ev{ kExtText, a_app, a_tag, 0, 1 };
			ev.text = a_typed;
			g_queue.push_back(std::move(ev));
		};
		s.cancel = [a_app, a_tag]() { g_queue.push_back({ kExtText, a_app, a_tag, 0, 0 }); };
		OS::OpenKeyboard(std::move(s));
		return 0;
	}

	int ExtOpenDialog(int a_app, std::string a_tag, std::string a_title, std::string a_text, std::string a_button0, std::string a_button1)
	{
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app || a_app != g_shown || !g_phoneOut) return -1;
		OS::Dialog d;
		d.badge = app->Label();
		d.title = std::move(a_title);
		d.text = std::move(a_text);
		d.buttons[0] = a_button0.empty() ? std::string(Tr("确定")) : std::move(a_button0);
		d.buttons[1] = std::move(a_button1);
		d.done = [a_app, a_tag](int a_button) { g_queue.push_back({ kExtDialog, a_app, a_tag, 0, a_button }); };
		OS::OpenDialog(std::move(d));
		return 0;
	}

	int ExtSetTimer(int a_app, std::string a_tag, int a_ms, bool a_repeat)
	{
		std::lock_guard lk(OS::Lock());
		if (!At(a_app)) return -1;
		std::erase_if(g_timers, [&](const Timer& t) { return t.app == a_app && t.tag == a_tag; });
		if (a_ms <= 0) return 0;
		if (std::count_if(g_timers.begin(), g_timers.end(), [&](const Timer& t) { return t.app == a_app; }) >= std::ptrdiff_t(kMaxTimers)) return -1;
		const auto every = std::chrono::milliseconds(std::max(a_ms, 50));  // the game ticks every frame: no faster
		g_timers.push_back({ a_app, std::move(a_tag), every, clock::now() + every, a_repeat });
		return 0;
	}

	int ExtSetImage(int a_app, const std::string& a_name, std::vector<std::uint8_t> a_rgba, int a_w, int a_h)
	{
		if (a_name.empty() || a_w > 2048 || a_h > 2048) return -1;
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return -1;
		Kit::PutImage(app->MemPrefix() + a_name, std::move(a_rgba), a_w, a_h);
		return 0;
	}

	void ExtSound(int a_app, const std::string& a_name)
	{
		if (a_name.empty() || a_name.find_first_of(" \t\r\n\"") != std::string::npos) return;
		{
			std::lock_guard lk(OS::Lock());
			if (!At(a_app)) return;
		}
		OS::Send("ext:sound:" + a_name);
	}

	void ExtVibrate(int a_app, float a_strength, float a_seconds)
	{
		{
			std::lock_guard lk(OS::Lock());
			if (!At(a_app)) return;
		}
		char buf[64];
		std::snprintf(buf, sizeof(buf), "ext:rumble:%.3f:%.3f", std::clamp(a_strength, 0.0f, 1.0f), std::clamp(a_seconds, 0.0f, 2.0f));
		OS::Send(buf);
	}

	int ExtStoreSet(int a_app, const std::string& a_key, const std::string* a_value, int a_scope)
	{
		if (a_key.empty() || a_key.size() > 128 || (a_value && a_value->size() > 65536)) return -1;
		std::lock_guard lk(OS::Lock());
		const ExtApp* app = At(a_app);
		if (!app) return -1;
		Store* s = StoreOf(*app, a_scope);
		if (!s) return -1;
		if (a_value) {
			if (s->values.size() >= 1000 && !s->values.contains(a_key)) return -1;
			s->values[a_key] = *a_value;
		} else if (!s->values.erase(a_key)) {
			return 0;
		}
		return SaveStore(*app, a_scope, *s) ? 0 : -1;
	}

	bool ExtStoreGet(int a_app, const std::string& a_key, std::string& a_value, int a_scope)
	{
		std::lock_guard lk(OS::Lock());
		const ExtApp* app = At(a_app);
		Store*        s = app ? StoreOf(*app, a_scope) : nullptr;
		if (!s) return false;
		const auto it = s->values.find(a_key);
		if (it == s->values.end()) return false;
		a_value = it->second;
		return true;
	}

	void ExtSetDataDirs(std::wstring a_global, std::wstring a_character)
	{
		std::lock_guard lk(OS::Lock());
		g_globalDir = std::move(a_global);
		if (a_character != g_charDir) {
			// another character: its own values
			g_charDir = std::move(a_character);
			std::erase_if(g_stores, [](const auto& a_kv) { return a_kv.first.rfind("1|", 0) == 0; });
		}
	}

	int ExtCount()
	{
		std::lock_guard lk(OS::Lock());
		return int(g_apps.size());
	}

	void ExtSetGameData(std::map<std::string, std::string> a_data)
	{
		std::lock_guard lk(OS::Lock());
		g_game = std::move(a_data);
	}

	bool ExtQuery(const std::string& a_key, std::string& a_value)
	{
		std::lock_guard lk(OS::Lock());
		const auto it = g_game.find(a_key);
		if (it == g_game.end()) return false;
		a_value = it->second;
		return true;
	}

	std::vector<std::pair<int, std::string>> ExtSettingsApps()
	{
		std::vector<std::pair<int, std::string>> out;
		for (std::size_t i = 0; i < g_apps.size(); ++i) {
			if (g_apps[i]->desc.settings) out.emplace_back(int(i), g_apps[i]->Label());
		}
		return out;
	}

	void ExtOpenSettings(int a_app)
	{
		ExtApp* app = At(a_app);
		if (!app) return;
		g_openTarget = a_app;
		OS::Launch(*app);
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
			const auto& lang = Lang::Code();  // also English -> Russian: the value stays 2, LanguageCode() tells them apart
			if (!g_language.empty() && lang != g_language) everyone(kExtLanguage, Lang::Chinese() ? 1 : 2);
			g_language = lang;
			if (a_phoneOut != g_phoneOut) everyone(kExtPhone, a_phoneOut ? 1 : 0);
			g_phoneOut = a_phoneOut;
			// timers that are due (a repeating one that fell behind fires once and catches up)
			if (!g_timers.empty()) {
				const auto now = clock::now();
				for (auto& t : g_timers) {
					if (now < t.next) continue;
					g_queue.push_back({ kExtTimer, t.app, t.tag });
					t.next = t.repeat ? std::max(t.next + t.every, now) : clock::time_point::max();
				}
				std::erase_if(g_timers, [](const Timer& t) { return t.next == clock::time_point::max(); });
			}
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
