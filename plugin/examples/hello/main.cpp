// StarPhoneHello: the example external app for StarPhone Pro Max (plugin/include/StarPhoneAPI.h), and the API's test
// in game: every function of the API is used on one of its pages.
//
// Shows how an SFSE plugin adds an app tile: get the API after all plugins are loaded, register the app, give it pages,
// react to events. Not part of the release package.
//
// Pages: home (links to the others), controls (toggle / input / choice / slider), system (keyboard, dialog, timer,
// sound, rumble), picture (a picture drawn here), game (Query), settings (from Settings > App settings, saved values).

#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

namespace
{
	const StarPhoneAPI* g_api = nullptr;
	int32_t             g_app = -1;
	std::string         g_pageId = "home";

	// state shown on the pages
	int         g_count = 0;      // "Add one", saved for every character
	int         g_volume = 60;    // slider
	bool        g_alarm = false;  // toggle
	std::string g_name;           // input / keyboard, saved for the current character
	int         g_range = 0;      // choice (tabs)
	int         g_ticks = 0;      // timer events
	bool        g_timer = false;
	std::string g_last;           // the last keyboard / dialog answer, shown on the system page

	std::string Num(long long a_n) { return std::to_string(a_n); }

	// JSON string (the texts here have no quotes or backslashes; the player's typed name is A-Z 0-9 space)
	std::string Q(const std::string& a_text) { return "\"" + a_text + "\""; }

	std::string Get(const char* a_key)
	{
		char       buf[256];
		const auto n = g_api->Query(a_key, buf, sizeof(buf));
		return n < 0 ? std::string("-") : std::string(buf);
	}

	std::string HomePage(const char* a_anim)
	{
		return R"({ "id": "home", "anim": ")" + std::string(a_anim) + R"(", "blocks": [
			{ "h": { "zh": "外部应用示例", "en": "External app example" } },
			{ "p": { "zh": "这个应用来自另一个 SFSE 插件，用到了 StarPhoneAPI 的每个函数。",
			         "en": "This app comes from another SFSE plugin and uses every StarPhoneAPI function." } },
			{ "kv": [ { "zh": "计数（已保存）", "en": "Count, saved" }, ")" + Num(g_count) + R"(" ] },
			{ "link": { "zh": "加一", "en": "Add one" }, "to": "add" },
			{ "link": { "zh": "控件", "en": "Controls" }, "to": "go:controls", "sub": { "zh": "开关、输入框、选项、滑块", "en": "toggle, input, choice, slider" } },
			{ "link": { "zh": "系统功能", "en": "System" }, "to": "go:system", "sub": { "zh": "键盘、对话框、定时器、声音、震动", "en": "keyboard, dialog, timer, sound, rumble" } },
			{ "link": { "zh": "自绘图片", "en": "Drawn picture" }, "to": "go:picture" },
			{ "link": { "zh": "游戏数据", "en": "Game data" }, "to": "go:game" },
			{ "link": { "zh": "发一条消息", "en": "Send a message" }, "to": "notify" }
		] })";
	}

	std::string ControlsPage(const char* a_anim)
	{
		static const char* kRanges[] = { "day", "week", "month" };
		return R"({ "id": "controls", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "控件", "en": "Controls" }, "blocks": [
			{ "choice": [ { "zh": "日", "en": "Day" }, { "zh": "周", "en": "Week" }, { "zh": "月", "en": "Month" } ], "to": "range:{i}",
			  "selected": )" + Num(g_range) + R"(, "tabs": true, "label": { "zh": "标签页（左右切换）", "en": "Tabs: Left / Right" } },
			{ "kv": [ { "zh": "当前标签", "en": "Tab" }, ")" + std::string(kRanges[g_range]) + R"(" ] },
			{ "toggle": { "zh": "闹钟", "en": "Alarm" }, "to": "alarm:{on}", "on": )" + std::string(g_alarm ? "true" : "false") + R"(,
			  "sub": { "zh": "Enter 切换", "en": "Enter switches it" } },
			{ "input": { "zh": "名字", "en": "Name" }, "to": "name", "value": )" + Q(g_name) + R"(, "hint": { "zh": "输入名字", "en": "Type a name" }, "max": 16 },
			{ "kv": [ { "zh": "已保存的名字（本角色）", "en": "Name saved for this character" }, )" + Q(g_name.empty() ? "-" : g_name) + R"( ] },
			{ "slider": { "zh": "音量", "en": "Volume" }, "to": "vol:{n}", "sub": { "zh": "Enter 确认 {n}%", "en": "Enter sets {n}%" },
			  "min": 0, "max": 100, "start": )" + Num(g_volume) + R"( },
			{ "kv": [ { "zh": "已设音量", "en": "Volume set" }, ")" + Num(g_volume) + R"(%", )" + std::to_string(g_volume / 100.0) + R"( ] }
		] })";
	}

	std::string SystemPage(const char* a_anim)
	{
		const std::string timer = g_timer ? R"({ "zh": "停止定时器", "en": "Stop the timer" })" : R"({ "zh": "启动定时器（每秒）", "en": "Start the timer: every second" })";
		return R"({ "id": "system", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "系统功能", "en": "System" }, "blocks": [
			{ "kv": [ { "zh": "上一个回答", "en": "Last answer" }, )" + Q(g_last.empty() ? "-" : g_last) + R"( ] },
			{ "link": { "zh": "打开键盘", "en": "Open the keyboard" }, "to": "kbd" },
			{ "link": { "zh": "打开对话框", "en": "Open a dialog" }, "to": "dlg" },
			{ "link": { "zh": "单按钮对话框", "en": "One-button dialog" }, "to": "dlg1" },
			{ "link": )" + timer + R"(, "to": "timer", "sub": ")" + Num(g_ticks) + R"(" },
			{ "link": { "zh": "播放声音", "en": "Play a sound" }, "to": "sound" },
			{ "link": { "zh": "震动", "en": "Rumble" }, "to": "rumble" }
		] })";
	}

	std::string PicturePage(const char* a_anim)
	{
		return R"({ "id": "picture", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "自绘图片", "en": "Drawn picture" }, "blocks": [
			{ "p": { "zh": "下面的图由插件逐像素画出（SetImage 函数），不是文件。定时器开着时会转动。",
			         "en": "The picture below is drawn pixel by pixel by the plugin with SetImage, not a file. It turns while the timer runs." } },
			{ "img": "mem:rings" },
			{ "link": { "zh": "重画", "en": "Draw again" }, "to": "redraw" }
		] })";
	}

	std::string GamePage(const char* a_anim)
	{
		std::string rows;
		for (const char* key : { "name", "level", "credits", "system", "planet", "place", "date", "game_hours", "gps", "lat", "lon",
				 "location_id", "sneaking", "weapon_drawn" }) {
			rows += R"(, { "kv": [ ")" + std::string(key) + R"(", )" + Q(Get(key)) + R"( ] })";
		}
		StarPhoneState s{};
		s.size = sizeof(s);
		g_api->GetState(&s);
		return R"({ "id": "game", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "游戏数据", "en": "Game data" }, "blocks": [
			{ "h": "Query" })" + rows + R"(,
			{ "h": "GetState" },
			{ "kv": [ "battery", ")" + Num(s.battery) + R"(%", )" + std::to_string(s.battery / 100.0) + R"( ] },
			{ "kv": [ "signal", ")" + Num(s.signal) + R"(" ] },
			{ "kv": [ "can_charge", ")" + Num(s.can_charge) + R"(" ] },
			{ "link": { "zh": "刷新", "en": "Refresh" }, "to": "go:game" }
		] })";
	}

	std::string SettingsPage(const char* a_anim)
	{
		return R"({ "id": "settings", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "示例设置", "en": "Hello settings" }, "blocks": [
			{ "p": { "zh": "从 设置 > 应用设置 打开。", "en": "Opened from Settings > App settings." } },
			{ "kv": [ { "zh": "计数（所有角色）", "en": "Count, all characters" }, ")" + Num(g_count) + R"(" ] },
			{ "link": { "zh": "计数清零", "en": "Reset the count" }, "to": "reset" }
		] })";
	}

	void Show(const char* a_anim = "")
	{
		std::string page;
		if (g_pageId == "controls") page = ControlsPage(a_anim);
		else if (g_pageId == "system") page = SystemPage(a_anim);
		else if (g_pageId == "picture") page = PicturePage(a_anim);
		else if (g_pageId == "game") page = GamePage(a_anim);
		else if (g_pageId == "settings") page = SettingsPage(a_anim);
		else page = HomePage(a_anim);
		g_api->SetPage(g_app, page.c_str());
		g_api->SetBadge(g_app, g_count);  // the count also shows on the tile
	}

	// concentric rings with a colour sweep; a_phase turns it
	void DrawRings(int a_phase)
	{
		constexpr int             kW = 240, kH = 160;
		std::vector<std::uint8_t> px(std::size_t(kW) * kH * 4);
		for (int y = 0; y < kH; ++y) {
			for (int x = 0; x < kW; ++x) {
				const float dx = float(x - kW / 2), dy = float(y - kH / 2);
				const float r = std::sqrt(dx * dx + dy * dy);
				const float a = std::atan2(dy, dx) + float(a_phase) * 0.6f;
				auto*       p = &px[(std::size_t(y) * kW + x) * 4];
				p[0] = std::uint8_t(128 + 127 * std::sin(a));
				p[1] = std::uint8_t(128 + 127 * std::sin(a + 2.1f));
				p[2] = std::uint8_t(128 + 127 * std::sin(a + 4.2f));
				p[3] = std::fmod(r, 18.0f) < 9.0f ? 255 : 60;
			}
		}
		g_api->SetImage(g_app, "rings", px.data(), kW, kH);
	}

	void SaveCount()
	{
		const auto n = Num(g_count);
		g_api->StoreSet(g_app, STARPHONE_STORE_GLOBAL, "count", n.c_str());
	}

	void LoadSaved()
	{
		char buf[64];
		if (g_api->StoreGet(g_app, STARPHONE_STORE_GLOBAL, "count", buf, sizeof(buf)) >= 0) g_count = std::atoi(buf);
		g_name = g_api->StoreGet(g_app, STARPHONE_STORE_CHARACTER, "name", buf, sizeof(buf)) >= 0 ? buf : "";
	}

	// on the game thread
	int32_t OnEvent(void*, const StarPhoneEvent* a_ev)
	{
		const std::string target = a_ev->target ? a_ev->target : "";
		// an older phone sends a shorter event (no text)
		const std::string text = a_ev->size >= sizeof(StarPhoneEvent) && a_ev->text ? a_ev->text : "";
		switch (a_ev->type) {
		case STARPHONE_EVENT_OPEN:
			LoadSaved();  // the character may have changed since the last time
			g_pageId = target == "settings" ? "settings" : "home";
			Show();
			return 0;
		case STARPHONE_EVENT_TEXT:
			g_last = "text " + target + (a_ev->value ? " = " + text : " (cancelled)");
			if (a_ev->value) {
				g_name = text;
				g_api->StoreSet(g_app, STARPHONE_STORE_CHARACTER, "name", g_name.c_str());
			}
			Show();
			return 0;
		case STARPHONE_EVENT_DIALOG:
			g_last = "dialog " + target + " = " + Num(a_ev->value);
			Show();
			return 0;
		case STARPHONE_EVENT_TIMER:
			++g_ticks;
			if (g_api->IsShown(g_app) && g_pageId == "system") Show();
			if (g_api->IsShown(g_app) && g_pageId == "picture") DrawRings(g_ticks);
			return 0;
		case STARPHONE_EVENT_LINK:
			break;
		default:
			return 0;
		}
		const bool  en = g_api->Language() == 2;
		const char* anim = "";
		if (target.rfind("go:", 0) == 0) {
			const auto next = target.substr(3);
			anim = next == "home" ? "pop" : next == g_pageId ? "" : "push";
			g_pageId = next;
			if (next == "picture") DrawRings(g_ticks);
		} else if (target == "add") {
			++g_count;
			SaveCount();
		} else if (target == "reset") {
			g_count = 0;
			SaveCount();
		} else if (target.rfind("vol:", 0) == 0) {
			g_volume = std::atoi(target.c_str() + 4);
		} else if (target.rfind("alarm:", 0) == 0) {
			g_alarm = target.back() == '1';
		} else if (target.rfind("range:", 0) == 0) {
			g_range = std::atoi(target.c_str() + 6);
		} else if (target == "notify") {
			g_api->Notify(g_app, nullptr, en ? "Hello from another plugin." : "来自另一个插件的问候。");
		} else if (target == "kbd") {
			g_api->OpenKeyboard(g_app, "kbd", en ? "Your name" : "你的名字", g_name.c_str(), 16);
			return 0;
		} else if (target == "dlg") {
			g_api->OpenDialog(g_app, "dlg", en ? "Two buttons" : "两个按钮", en ? "Pick one." : "选一个。", en ? "Left" : "左", en ? "Right" : "右");
			return 0;
		} else if (target == "dlg1") {
			g_api->OpenDialog(g_app, "dlg1", en ? "One button" : "一个按钮", en ? "OK or Back." : "确定或退格。", nullptr, nullptr);
			return 0;
		} else if (target == "timer") {
			g_timer = !g_timer;
			g_api->SetTimer(g_app, "tick", g_timer ? 1000 : 0, 1);
		} else if (target == "sound") {
			g_api->Sound(g_app, "ok");
		} else if (target == "rumble") {
			g_api->Vibrate(g_app, 0.6f, 0.3f);
		} else if (target == "redraw") {
			DrawRings(++g_ticks);
		}
		Show(anim);
		return 0;
	}

	void OnMessage(SFSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg || a_msg->type != SFSE::MessagingInterface::kPostLoad) return;
		const auto phone = REX::W32::GetModuleHandleW(L"PhoneTest.dll");
		const auto get = phone ? reinterpret_cast<StarPhone_GetAPI_t>(REX::W32::GetProcAddress(phone, "StarPhone_GetAPI")) : nullptr;
		g_api = get ? get(STARPHONE_API_VERSION) : nullptr;
		if (!g_api || g_api->size < sizeof(StarPhoneAPI)) {  // an older phone has fewer functions
			REX::WARN("StarPhone Pro Max not found (or too old): no app");
			g_api = nullptr;
			return;
		}
		StarPhoneAppDesc d{};
		d.size = sizeof(d);
		d.id = "starphone.hello";
		d.name_zh = "示例";
		d.name_en = "Hello";
		d.icon = 0xE734;  // FavoriteStar (Segoe Fluent Icons code point)
		d.drain = 0.05f;
		d.on_event = OnEvent;
		d.flags = STARPHONE_APP_HAS_SETTINGS;
		g_app = g_api->RegisterApp(&d);
		REX::INFO("registered with the phone as app {}", g_app);
		if (g_app >= 0) {
			LoadSaved();
			Show();
		}
	}
}

SFSE_PLUGIN_LOAD(const SFSE::LoadInterface* a_sfse)
{
	SFSE::Init(a_sfse);
	if (const auto* msg = SFSE::GetMessagingInterface(); !msg || !msg->RegisterListener(OnMessage)) {
		REX::ERROR("could not register for SFSE messages");
	}
	return true;
}
