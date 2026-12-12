// External apps (StarPhoneAPI.h, wrapped by api.cpp): every app another plugin registers is an OS::App like the
// built-in ones, with a tile after them. Its page is a block page (os/blocks.h) the plugin sets as JSON; links, Back
// and raw keys go back to the plugin as events. Events are queued under the OS lock and sent by Ui::ExtPump on the
// game thread outside it (a handler may call back into the API).
// Also here: the system UI the apps open (keyboard, dialogs), their timers, pictures, saved values and game data.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/blocks.h"
#include "os/images.h"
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
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using clock = std::chrono::steady_clock;

	constexpr int kMaxApps = 64;  // the home screen holds 96 tiles (six pages)

	std::vector<Ui::ExtEvent> g_queue;            // events for the game thread (OS lock), sent by Ui::ExtPump
	int                       g_shown = -1;       // slot on screen
	bool                      g_phoneOut = false;  // phone out at the last ExtPump
	std::string               g_language;          // language code at the last ExtPump, empty = not sent yet
	int                       g_openTarget = -1;   // slot that opens with g_openPath next (settings page, deep link)
	std::string               g_openPath;          // its kExtOpen target
	std::vector<std::function<void()>> g_deferred;  // work for ExtPump outside the OS lock (messages)
	int                       g_captureWant = -1;  // slot that asked for typing (TextCapture)
	int                       g_captureOn = -1;    // slot typing goes to now (-1 off)

	class ExtApp final : public OS::App
	{
	public:
		explicit ExtApp(int a_slot) : App({ "", "", "", 0, 0.1f }), m_slot(a_slot), m_mem("ext" + std::to_string(a_slot) + "/") {}

		Ui::ExtAppDesc desc;
		Web::Page      page;
		Web::PageExtra extra;
		bool           hasPage = false;
		int            badge = 0;
		std::map<std::string, std::string> names;  // tile name by language code (SetName), beyond zh / en
		std::string                        widget;  // home screen line (SetWidget)
		bool                               hasCard = false;  // SetCard was given a card: the app offers a widget
		OS::Card                           card;

		bool HasCard() const override { return hasCard; }
		bool GetCard(OS::Card& a_card) const override
		{
			a_card = card;
			return true;
		}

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
					else if (b.kind == Web::Kind::kLink || b.kind == Web::Kind::kToggle || b.kind == Web::Kind::kInput || b.kind == Web::Kind::kChoice ||
					         b.kind == Web::Kind::kTile)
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

		const char* Label() const override
		{
			if (!names.empty()) {
				if (const auto it = names.find(Lang::Code()); it != names.end()) return it->second.c_str();
			}
			return Lang::Pick(desc.nameZh, desc.nameEn).c_str();
		}
		int         Badge() const override { return badge; }
		unsigned    Seq() const override { return Images::Seq(); }  // a picture of the page finished decoding

		void OnOpen() override
		{
			g_shown = m_slot;
			Ui::ExtEvent ev{ Ui::kExtOpen, m_slot };
			if (g_openTarget == m_slot) ev.target = g_openPath;
			g_openTarget = -1;
			g_openPath.clear();
			g_queue.push_back(std::move(ev));
		}

		void OnClose() override
		{
			g_shown = -1;
			if (g_captureWant == m_slot) g_captureWant = -1;  // typing ends with the page
			g_queue.push_back({ Ui::kExtClose, m_slot });
		}

		// the mouse cursor over a link of the page (a canvas page has none)
		// (a click on a button of a choice picks it, like Left / Right stepping there)
		bool OnPoint(int a_id) override
		{
			int option = -1;
			if (!extra.canvas.empty() || !BlockPoint(m_layout, Key(), a_id, m_sel, &option)) return false;
			if (option >= 0 && PointerClicking()) {
				const BlockLink* l = m_layout.Link(Key(), m_sel);
				if (l && l->kind == Web::Kind::kChoice && l->block >= 0 && l->block < int(page.blocks.size())) {
					Choose(page.blocks[std::size_t(l->block)], option);
					PointerHandled();
				}
			}
			return true;
		}

		// the wheel scrolls a page of blocks (a canvas page keeps it as arrow keys for the app)
		bool OnWheel(int a_notches) override
		{
			return extra.canvas.empty() && BlockWheel(m_layout, Key(), a_notches, m_scroll);
		}

		// one of: option a_v; a tab sends the link at once. False when it was already that one.
		bool Choose(Web::Block& b, int a_v)
		{
			const int v = std::clamp(a_v, 0, std::max(0, int(b.options.size()) - 1));
			if (b.series.empty() || v == int(b.series[0])) return false;
			b.series[0] = float(v);
			if (b.series.size() >= 2 && b.series[1] > 0.5f) Link(Web::Expand(b.target, { { "i", std::to_string(v) } }));
			OS::Invalidate();
			return true;
		}

		bool OnKey(OS::Key a_key) override
		{
			const auto       key = Key();
			const BlockLink* l = m_layout.Link(key, m_sel);
			Web::Block*      b = l && l->block >= 0 && l->block < int(page.blocks.size()) ? &page.blocks[std::size_t(l->block)] : nullptr;
			if (!extra.canvas.empty()) {  // a canvas page: keys are the app's (offered first by ExtKeyFirst); Back leaves
				if (a_key == OS::Key::kBack && !extra.back.empty()) {
					Link(extra.back);
					return true;
				}
				return false;
			}
			switch (a_key) {
			case OS::Key::kDown:
			case OS::Key::kUp: return BlockNav(m_layout, key, a_key, m_sel, m_scroll);
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (l && l->kind == Web::Kind::kTile) return TileStep(m_layout, key, m_sel, m_scroll, a_key == OS::Key::kRight);
				if (b && l->kind == Web::Kind::kChoice) {
					// one of: the next option (no wrap); tabs send the link at once
					return Choose(*b, int(b->series.empty() ? 0 : b->series[0]) + (a_key == OS::Key::kRight ? 1 : -1));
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
			if (hasPage && !extra.canvas.empty()) {
				// the app's own picture over the whole area under the status bar: no header, no prompts
				m_layout = {};
				if (!DrawCanvasPage(c, { &desc.dir, nullptr, &m_mem, desc.localPaths }, extra.canvas, 0, a_y, c.w, c.h - a_y)) {
					TextCentered(c, c.w / 2, a_y + int(H * 0.3f), Tr("加载中…"), std::max(13.0f, H * 0.04f), kDim);
				}
				return;
			}
			const BlockLink* l = m_layout.Link(key, m_sel);
			int              bottom = 0;
			if (hasPage && !extra.prompts.empty()) {
				// the app's own hints (an editor: "Esc Done")
				std::vector<std::string> labels;
				for (const auto& p : extra.prompts) labels.push_back(p.second.Get());
				switch (extra.prompts.size()) {
				case 1: bottom = Prompts(c, { { extra.prompts[0].first.c_str(), labels[0].c_str() } }); break;
				case 2: bottom = Prompts(c, { { extra.prompts[0].first.c_str(), labels[0].c_str() }, { extra.prompts[1].first.c_str(), labels[1].c_str() } }); break;
				case 3:
					bottom = Prompts(c, { { extra.prompts[0].first.c_str(), labels[0].c_str() }, { extra.prompts[1].first.c_str(), labels[1].c_str() },
						{ extra.prompts[2].first.c_str(), labels[2].c_str() } });
					break;
				default:
					bottom = Prompts(c, { { extra.prompts[0].first.c_str(), labels[0].c_str() }, { extra.prompts[1].first.c_str(), labels[1].c_str() },
						{ extra.prompts[2].first.c_str(), labels[2].c_str() }, { extra.prompts[3].first.c_str(), labels[3].c_str() } });
					break;
				}
			} else if (l && (l->slider || l->kind == Web::Kind::kChoice)) {
				bottom = Prompts(c, { { "←→", Tr(l->slider ? "调整数量" : "选择") }, { "Enter", Tr("确认") }, { Tr("退格"), backLabel } });
			} else if (l && l->kind == Web::Kind::kToggle) {
				bottom = Prompts(c, { { "Enter", Tr("切换") }, { Tr("退格"), backLabel } });
			} else if (l && l->kind == Web::Kind::kTile) {
				bottom = Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("确认") }, { Tr("退格"), backLabel } });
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
			DrawBlocks(c, top, bottom - int(H * 0.01f), page.blocks, { &desc.dir, nullptr, &m_mem, desc.localPaths }, key, m_sel, m_scroll, SelId(), m_layout);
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

	// ---- requests for the game side: fetches (merged by key) and allowed actions (OS lock) ----
	std::vector<Ui::ExtRequest> g_requests;

	// Fetch keys; a key ending in ':' takes an argument
	constexpr const char* kFetchKeys[] = { "character", "ship", "location", "planet", "quests", "quest:", "crew", "outposts",
		"nearby", "nearby:", "bank", "ledger:", "photos", "inventory", "inventory:", "book:" };
	bool KnownFetch(const std::string& a_key)
	{
		for (const char* k : kFetchKeys) {
			const std::string_view kv(k);
			if (kv.back() == ':' ? a_key.rfind(kv, 0) == 0 && a_key.size() > kv.size() : a_key == kv) return true;
		}
		return false;
	}

	// Actions. Sensitive ones change the save (credits, items, NPC positions): the player allows them per app.
	// Remote mission accept is obsolete and deliberately not an action (Quests::AcceptMission).
	struct ActionDef
	{
		const char* name;
		bool        sensitive;
		const char* zh;  // what the permission dialog says the app wants (Chinese source text)
	};
	constexpr ActionDef kActions[] = {
		{ "track_quest", false, "追踪或取消追踪任务" },
		{ "open_app", false, "打开另一个应用" },
		{ "open_camera", false, "打开相机" },
		{ "message", false, "在信息中发消息" },
		{ "call_companion", true, "把同伴叫到你身边" },
		{ "pay", true, "从你的账户扣除或存入信用币" },
		{ "give_item", true, "把物品放进你的背包" },
		{ "take_item", true, "从你的背包拿走物品" },
	};
	const ActionDef* ActionOf(const std::string& a_name)
	{
		for (const auto& d : kActions) {
			if (a_name == d.name) return &d;
		}
		return nullptr;
	}

	// the player's answers: "<app id>|<action>" -> allowed; Data\SFSE\Plugins\PhoneTest\appdata\permissions.json
	std::map<std::string, bool> g_perms;
	bool                        g_permsLoaded = false;
	void LoadPerms()
	{
		if (g_permsLoaded || g_globalDir.empty()) return;
		g_permsLoaded = true;
		std::ifstream in(std::filesystem::path(g_globalDir) / "permissions.json", std::ios::binary);
		if (!in) return;
		const auto j = nlohmann::json::parse(in, nullptr, false);
		if (!j.is_object()) return;
		for (const auto& [k, v] : j.items()) {
			if (v.is_boolean()) g_perms[k] = v.get<bool>();
		}
	}
	void SavePerms()
	{
		if (g_globalDir.empty()) return;
		std::error_code ec;
		std::filesystem::create_directories(g_globalDir, ec);
		nlohmann::json j = nlohmann::json::object();
		for (const auto& [k, v] : g_perms) j[k] = v;
		std::ofstream out(std::filesystem::path(g_globalDir) / "permissions.json", std::ios::binary | std::ios::trunc);
		out << j.dump(1, '\t');
	}

	void QueueRequest(Ui::ExtRequest a_req)
	{
		if (!a_req.action) {
			for (auto& r : g_requests) {
				if (!r.action && r.key == a_req.key) {  // the same data once for every asker
					r.to.insert(r.to.end(), a_req.to.begin(), a_req.to.end());
					return;
				}
			}
		}
		g_requests.push_back(std::move(a_req));
	}

	// ---- topics (OS lock): who wants what ----
	constexpr const char* kTopics[] = { "quest_update", "level_up", "location_change", "weapon_drawn", "item_added",
		"photo_taken", "credits_change" };
	std::map<std::string, std::set<int>> g_subs;

	// ---- home screen lines: apps' widgets take turns ----
	std::size_t g_widgetTurn = 0;
	clock::time_point g_widgetNext{};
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
			if (!app || !Svc::Settings::Get().msgApps) return;  // Messages' option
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

	void ExtForgetCharacter()
	{
		std::lock_guard lk(OS::Lock());
		std::erase_if(g_stores, [](const auto& a_kv) { return a_kv.first.rfind("1|", 0) == 0; });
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
		g_openPath = "settings";
		OS::Launch(*app);
	}

	int ExtFetch(int a_app, const std::string& a_key, const std::string& a_tag)
	{
		if (a_key.size() > 256 || !KnownFetch(a_key)) return -1;
		std::lock_guard lk(OS::Lock());
		if (!At(a_app)) return -1;
		Ui::ExtRequest r;
		r.key = a_key;
		r.to.emplace_back(a_app, a_tag);
		QueueRequest(std::move(r));
		return 0;
	}

	// open an app by id (OS lock held); false: unknown, or the phone is away
	bool ExtOpenAppLocked(const std::string& a_id, const std::string& a_path)
	{
		if (!g_phoneOut) return false;
		for (std::size_t i = 0; i < g_apps.size(); ++i) {
			if (g_apps[i]->desc.id != a_id) continue;
			g_openTarget = int(i);
			g_openPath = a_path;
			OS::Launch(*g_apps[i]);
			return true;
		}
		if (auto* app = OS::Find(a_id.c_str())) {
			OS::Launch(*app);
			return true;
		}
		return false;
	}

	bool ExtOpenApp(const std::string& a_id, const std::string& a_path)
	{
		std::lock_guard lk(OS::Lock());
		return ExtOpenAppLocked(a_id, a_path);
	}

	int ExtAction(int a_app, const std::string& a_action, const std::string& a_args, const std::string& a_tag)
	{
		const ActionDef* def = ActionOf(a_action);
		if (!def || a_args.size() > 65536) return -1;
		const auto args = nlohmann::json::parse(a_args.empty() ? std::string("{}") : a_args, nullptr, false);
		if (!args.is_object()) return -1;
		auto str = [&](const char* a_key) {
			const auto it = args.find(a_key);
			return it != args.end() && it->is_string() ? it->get<std::string>() : std::string{};
		};
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return -1;
		auto answer = [&](bool a_ok, std::string a_text) { g_queue.push_back({ kExtAction, a_app, a_tag, 0, a_ok ? 1 : 0, std::move(a_text) }); };
		// the phone's own actions, right here
		if (a_action == "open_app" || a_action == "open_camera") {
			const bool ok = ExtOpenAppLocked(a_action == "open_camera" ? std::string("camera") : str("id"), str("path"));
			if (ok && a_action == "open_camera") Ui::CameraReturnTo(app);  // after the photo: back to the app
			answer(ok, ok ? "{}" : "app not found, or the phone is away");
			OS::Log("app api: '%s' %s %s -> %s", app->desc.id.c_str(), a_action.c_str(), a_args.c_str(), ok ? "done" : "failed");
			return 0;
		}
		if (a_action == "message") {
			const auto title = str("title").empty() ? std::string(app->Label()) : str("title");
			const auto text = str("text");
			if (Svc::Settings::Get().msgApps) g_deferred.push_back([title, text]() { PushMessage(title, text); });
			answer(true, "{}");
			return 0;
		}
		Ui::ExtRequest r;
		r.action = true;
		r.key = a_action;
		r.args = a_args.empty() ? "{}" : a_args;
		r.appId = app->desc.id;
		r.to.emplace_back(a_app, a_tag);
		if (!def->sensitive) {
			QueueRequest(std::move(r));
			return 0;
		}
		LoadPerms();
		const auto permKey = app->desc.id + "|" + a_action;
		if (const auto it = g_perms.find(permKey); it != g_perms.end()) {
			if (!it->second) return -2;
			QueueRequest(std::move(r));
			return 0;
		}
		// not asked yet: ask now if the player is looking at this app
		if (a_app != g_shown || !g_phoneOut || SysUi::Open()) return -2;
		OS::Dialog d;
		d.badge = Tr("应用权限");
		d.title = app->Label();
		d.text = std::string(Tr("想要：")) + Tr(def->zh);
		d.buttons[0] = Tr("允许");
		d.buttons[1] = Tr("拒绝");
		d.done = [permKey, r](int a_button) {
			const bool allow = a_button == 0;
			if (a_button >= 0) {  // Back: ask again next time
				g_perms[permKey] = allow;
				SavePerms();
			}
			OS::Log("app api: permission %s %s", permKey.c_str(), allow ? "allowed" : "denied");
			if (allow) QueueRequest(r);
			else g_queue.push_back({ kExtAction, r.to.front().first, r.to.front().second, 0, 0, "denied by the player" });
		};
		OS::OpenDialog(std::move(d));
		return 0;
	}

	std::vector<ExtRequest> ExtTakeRequests()
	{
		std::lock_guard lk(OS::Lock());
		std::vector<ExtRequest> out;
		out.swap(g_requests);
		return out;
	}

	void ExtAnswer(int a_type, int a_app, const std::string& a_tag, bool a_ok, std::string a_text)
	{
		std::lock_guard lk(OS::Lock());
		if (!At(a_app)) return;
		g_queue.push_back({ a_type, a_app, a_tag, 0, a_ok ? 1 : 0, std::move(a_text) });
	}

	int ExtSubscribe(int a_app, const std::string& a_topic, bool a_on)
	{
		if (std::none_of(std::begin(kTopics), std::end(kTopics), [&](const char* t) { return a_topic == t; })) return -1;
		std::lock_guard lk(OS::Lock());
		if (!At(a_app)) return -1;
		if (a_on) g_subs[a_topic].insert(a_app);
		else if (auto it = g_subs.find(a_topic); it != g_subs.end()) {
			it->second.erase(a_app);
			if (it->second.empty()) g_subs.erase(it);
		}
		return 0;
	}

	std::vector<std::string> ExtTopics()
	{
		std::lock_guard lk(OS::Lock());
		std::vector<std::string> out;
		for (const auto& [t, apps] : g_subs) out.push_back(t);
		return out;
	}

	bool ExtWants(const char* a_topic)
	{
		std::lock_guard lk(OS::Lock());
		return g_subs.contains(a_topic);
	}

	void ExtPublish(const std::string& a_topic, std::string a_json)
	{
		std::lock_guard lk(OS::Lock());
		const auto it = g_subs.find(a_topic);
		if (it == g_subs.end()) return;
		for (const int app : it->second) g_queue.push_back({ kExtTopic, app, a_topic, 0, 0, a_json });
	}

	int ExtSend(int a_app, const std::string& a_to, std::string a_text)
	{
		if (a_text.size() > 65536) return -1;
		std::lock_guard lk(OS::Lock());
		const ExtApp* from = At(a_app);
		if (!from) return -1;
		for (std::size_t i = 0; i < g_apps.size(); ++i) {
			if (g_apps[i]->desc.id != a_to) continue;
			g_queue.push_back({ kExtMessage, int(i), from->desc.id, 0, 0, std::move(a_text) });
			return 0;
		}
		return -1;
	}

	int ExtSetName(int a_app, const std::string& a_code, const std::string& a_name)
	{
		if (a_code.empty() || a_code.size() > 16 || a_name.size() > 128) return -1;
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return -1;
		if (a_name.empty()) app->names.erase(a_code);
		else app->names[a_code] = a_name;
		OS::Invalidate();
		return 0;
	}

	int ExtSetWidget(int a_app, std::string a_text)
	{
		if (a_text.size() > 256) a_text.resize(256);
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return -1;
		if (app->widget == a_text) return 0;
		app->widget = std::move(a_text);
		OS::Invalidate();
		return 0;
	}

	// {"title", "text", "sub", "bar": 0..1, "icon": "E8D6" or a number}; null / "" / {} takes the widget away
	int ExtSetCard(int a_app, std::string a_json)
	{
		const auto j = a_json.empty() ? nlohmann::json() : nlohmann::json::parse(a_json, nullptr, false);
		if (!a_json.empty() && j.is_discarded()) return -2;
		OS::Card c;
		bool     any = false;
		if (j.is_object()) {
			auto str = [&](const char* a_key) {
				std::string v = j.contains(a_key) && j[a_key].is_string() ? j[a_key].get<std::string>() : std::string{};
				if (v.size() > 256) v.resize(256);
				any |= !v.empty();
				return v;
			};
			c.title = str("title");
			c.text = str("text");
			c.sub = str("sub");
			if (j.contains("bar") && j["bar"].is_number()) c.bar = std::clamp(j["bar"].get<float>(), 0.0f, 1.0f);
			if (j.contains("icon")) {
				if (j["icon"].is_number_integer()) c.icon = j["icon"].get<int>();
				else if (j["icon"].is_string()) c.icon = int(std::strtol(j["icon"].get<std::string>().c_str(), nullptr, 16));
			}
		}
		std::lock_guard lk(OS::Lock());
		ExtApp* app = At(a_app);
		if (!app) return -1;
		app->hasCard = any;
		app->card = std::move(c);
		OS::Invalidate();
		return 0;
	}

	std::string ExtWidget()
	{
		std::vector<const ExtApp*> with;
		for (const auto& a : g_apps) {
			if (!a->widget.empty()) with.push_back(a.get());
		}
		if (with.empty()) return {};
		const auto now = clock::now();
		if (with.size() > 1 && now >= g_widgetNext) {
			g_widgetNext = now + std::chrono::seconds(5);
			++g_widgetTurn;
			OS::Invalidate();
		}
		const auto* a = with[g_widgetTurn % with.size()];
		return std::string(a->Label()) + " · " + a->widget;
	}

	int ExtPlayFile(int a_app, const std::string& a_path)
	{
		std::string full;
		{
			std::lock_guard lk(OS::Lock());
			const ExtApp* app = At(a_app);
			if (!app || a_path.empty()) return -1;
			if (!Kit::PathAllowed(a_path, app->desc.localPaths)) return -1;  // never a network path
			const bool absolute = a_path.size() > 2 && a_path[1] == ':';
			full = absolute || app->desc.dir.empty() ? a_path : app->desc.dir + "\\" + a_path;
		}
		std::error_code ec;
		if (!std::filesystem::is_regular_file(std::filesystem::path(std::u8string(full.begin(), full.end())), ec)) return -1;
		OS::Send("ext:wav:" + full);
		return 0;
	}

	std::vector<std::tuple<std::string, std::string, bool>> ExtPermissions()
	{
		LoadPerms();
		std::vector<std::tuple<std::string, std::string, bool>> out;
		for (const auto& [k, allowed] : g_perms) {
			const auto bar = k.find('|');
			std::string label = k.substr(0, bar);
			for (const auto& a : g_apps) {
				if (a->desc.id == label) label = a->Label();
			}
			const ActionDef* def = ActionOf(k.substr(bar + 1));
			out.emplace_back(label, def ? std::string(Tr(def->zh)) : k.substr(bar + 1), allowed);
		}
		return out;
	}

	void ExtResetPermissions()
	{
		LoadPerms();
		g_perms.clear();
		SavePerms();
		OS::Log("app api: every app permission forgotten");
	}

	int ExtTextCapture(int a_app, bool a_on)
	{
		std::lock_guard lk(OS::Lock());
		if (!At(a_app)) return -1;
		if (a_on) {
			if (a_app != g_shown) return -1;
			g_captureWant = a_app;
		} else if (g_captureWant == a_app) {
			g_captureWant = -1;
		}
		return 0;
	}

	bool ExtCaptureWanted()
	{
		std::lock_guard lk(OS::Lock());
		return g_captureWant >= 0 && g_captureWant == g_shown && g_phoneOut && !SysUi::Open() && Svc::Power::Percent() > 0;
	}

	void ExtCaptureChanged(bool a_on)
	{
		std::lock_guard lk(OS::Lock());
		if (a_on) {
			g_captureOn = g_captureWant;
			if (g_captureOn >= 0) g_queue.push_back({ kExtCapture, g_captureOn, {}, 0, 1 });
		} else {
			if (g_captureOn >= 0) g_queue.push_back({ kExtCapture, g_captureOn, {}, 0, 0 });
			else if (g_captureWant >= 0) g_queue.push_back({ kExtCapture, g_captureWant, {}, 0, 0 });  // could not start
			g_captureWant = -1;
			g_captureOn = -1;
		}
	}

	void ExtTyped(int a_type, std::string a_text, int a_key, int a_value)
	{
		std::lock_guard lk(OS::Lock());
		if (g_captureOn < 0) return;
		ExtEvent ev{ a_type, g_captureOn, {}, a_key, a_value };
		ev.text = std::move(a_text);
		g_queue.push_back(std::move(ev));
	}

	void ExtPump(bool a_phoneOut)
	{
		std::vector<ExtEvent>                            events;
		std::vector<std::function<int(const ExtEvent&)>> handlers;
		std::vector<std::function<void()>>               deferred;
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
			deferred.swap(g_deferred);
			if (g_queue.empty() && deferred.empty()) return;
			events.swap(g_queue);
			for (const auto& ev : events) {
				const ExtApp* app = At(ev.app);
				handlers.push_back(app ? app->desc.onEvent : nullptr);
			}
		}
		// outside the lock: a handler may call ExtSetPage
		for (auto& fn : deferred) fn();
		for (std::size_t i = 0; i < events.size(); ++i) {
			if (handlers[i]) handlers[i](events[i]);
		}
	}
}
