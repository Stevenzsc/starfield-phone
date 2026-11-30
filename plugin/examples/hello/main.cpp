// StarPhoneHello: the example external app for StarPhone Pro Max (plugin/include/StarPhoneAPI.h), and the API's test
// in game: every function of the API is used on one of its pages.
//
// Shows how an SFSE plugin adds an app tile: get the API after all plugins are loaded, register the app, give it pages,
// react to events. Not part of the release package.
//
// Pages: home (links to the others), controls (toggle / input / choice / slider), system (keyboard, dialog, timer,
// sound, rumble), picture (a picture drawn here), game (Query), settings (from Settings > App settings, saved values),
// more (the later version 1 functions: Fetch, books, Action, topics, Send, new blocks, canvas, widget, PlayFile).

#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"

#include <cmath>
#include <cstdint>
#include <cstddef>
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
	std::string g_fetched;        // the last Fetch / Action answer (more page)
	std::string g_topic;          // the last topic event
	std::vector<std::pair<std::string, std::string>> g_books;  // (form id, name) from "inventory:BOOK"
	std::vector<std::string>                         g_bookPages;
	std::string                                      g_bookName;
	int                                              g_bookPage = 0;

	// JSON string with quotes, backslashes and control characters escaped (answers from the phone are JSON text)
	std::string J(const std::string& a_text)
	{
		std::string out = "\"";
		for (const unsigned char c : a_text) {
			if (c == '"' || c == '\\') out += '\\', out += char(c);
			else if (c == '\n') out += "\\n";
			else if (c < 0x20) out += ' ';
			else out += char(c);
		}
		return out + "\"";
	}

	// the later version 1 functions are there (a phone from before them has a smaller table)
	bool HasV1More() { return g_api->size >= offsetof(StarPhoneAPI, PlayFile) + sizeof(void*); }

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
			{ "link": { "zh": "发一条消息", "en": "Send a message" }, "to": "notify" },
			{ "link": { "zh": "更多接口", "en": "More API" }, "to": "go:more", "icon": "E8A4",
			  "sub": { "zh": "数据请求、书籍、操作、订阅、画布", "en": "fetch, books, actions, topics, canvas" } }
		] })";
	}

	std::string MorePage(const char* a_anim)
	{
		std::string books;
		for (const auto& [id, name] : g_books) books += R"(, { "link": )" + J(name) + R"(, "to": "book:)" + id + R"(", "icon": "E82D" })";
		return R"({ "id": "more", "back": "go:home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "更多接口", "en": "More API" }, "blocks": [
			{ "ring": )" + std::to_string((g_count % 10) / 10.0) + R"(, "title": { "zh": "计数进度", "en": "Count progress" }, "sub": ")" + Num(g_count % 10) + R"( / 10" },
			{ "kv": [ { "zh": "上一个回答", "en": "Last answer" }, "" ] },
			{ "note": )" + J(g_fetched.substr(0, 600)) + R"(, "size": "s" },
			{ "kv": [ { "zh": "上一个订阅事件", "en": "Last topic" }, )" + J(g_topic.substr(0, 120)) + R"( ] },
			{ "h": "Fetch" },
			{ "link": "character", "to": "f:character" },
			{ "link": "quests", "to": "f:quests" },
			{ "link": "crew", "to": "f:crew" },
			{ "link": "nearby", "to": "f:nearby" },
			{ "link": "bank", "to": "f:bank" },
			{ "link": "planet", "to": "f:planet" },
			{ "link": "photos", "to": "f:photos" },
			{ "link": { "zh": "身上的书", "en": "Books you carry" }, "to": "f:inventory:BOOK", "sub": ")" + Num(static_cast<long long>(g_books.size())) + R"(" })" + books + R"(,
			{ "h": "Action" },
			{ "link": { "zh": "给 1 信用币（需要允许）", "en": "Give 1 credit (asks first)" }, "to": "a:pay:1" },
			{ "link": { "zh": "拿走 1 信用币（需要允许）", "en": "Take 1 credit (asks first)" }, "to": "a:pay:-1" },
			{ "link": { "zh": "打开相机", "en": "Open the camera" }, "to": "a:camera" },
			{ "link": { "zh": "发到信息", "en": "Post to Messages" }, "to": "a:message" },
			{ "link": { "zh": "用深链接重开本页", "en": "Reopen this page by a deep link" }, "to": "a:open" },
			{ "h": { "zh": "其他", "en": "Other" } },
			{ "link": { "zh": "发给自己（Send）", "en": "Send to myself" }, "to": "send" },
			{ "link": { "zh": "播放 hello.wav", "en": "Play hello.wav" }, "to": "wav", "sub": "Data\\SFSE\\Plugins\\StarPhoneHello\\hello.wav" },
			{ "link": { "zh": "画布页", "en": "Canvas page" }, "to": "go:canvas" },
			{ "map": [[0.2, 0.3, "A"], [0.7, 0.6, "B"]], "title": { "zh": "地图块", "en": "Map block" } }
		] })";
	}

	std::string BookPage(const char* a_anim)
	{
		const std::string text = g_bookPages.empty() ? std::string("-") : g_bookPages[std::size_t(g_bookPage)];
		return R"({ "id": "book)" + Num(g_bookPage) + R"(", "back": "go:more", "anim": ")" + std::string(a_anim) + R"(", "title": )" + J(g_bookName) + R"(, "blocks": [
			{ "note": ")" + Num(g_bookPage + 1) + " / " + Num(static_cast<long long>(g_bookPages.size())) + R"(  ← →" },
			{ "p": )" + J(text) + R"(, "size": "l" }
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
		else if (g_pageId == "more") page = MorePage(a_anim);
		else if (g_pageId == "book") page = BookPage(a_anim);
		else if (g_pageId == "canvas") page = R"({ "id": "canvas", "back": "go:more", "canvas": "mem:rings" })";
		else page = HomePage(a_anim);
		g_api->SetPage(g_app, page.c_str());
		g_api->SetBadge(g_app, g_count);  // the count also shows on the tile
		if (HasV1More()) g_api->SetWidget(g_app, ("count " + Num(g_count)).c_str());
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
			g_pageId = target == "settings" ? "settings" : target == "more" ? "more" : "home";  // "more": the deep link
			Show();
			return 0;
		case STARPHONE_EVENT_FETCH:
			if (target == "books" && a_ev->value) {
				// [{"id":"0001A2B3","name":"...",...}, ...]: pick ids and names without a JSON library
				g_books.clear();
				for (std::size_t at = text.find("\"id\":\""); at != std::string::npos; at = text.find("\"id\":\"", at + 1)) {
					const auto id = text.substr(at + 6, 8);
					const auto n = text.find("\"name\":\"", at);
					const auto e = n == std::string::npos ? n : text.find('"', n + 8);
					g_books.emplace_back(id, e == std::string::npos ? id : text.substr(n + 8, e - n - 8));
				}
			} else if (target.rfind("book:", 0) == 0 && a_ev->value) {
				// {"id":..,"name":..,"pages":["...","..."]}: split the pages array (strings escaped as JSON)
				g_bookPages.clear();
				const auto at = text.find("\"pages\":[");
				for (std::size_t i = at == std::string::npos ? text.size() : at + 9; i < text.size() && text[i] != ']';) {
					if (text[i] != '"') {
						++i;
						continue;
					}
					std::string page;
					for (++i; i < text.size() && text[i] != '"'; ++i) {
						if (text[i] == '\\' && i + 1 < text.size()) {
							++i;
							page += text[i] == 'n' ? '\n' : text[i];
						} else {
							page += text[i];
						}
					}
					++i;
					g_bookPages.push_back(std::move(page));
				}
				g_bookPage = 0;
				g_pageId = "book";
				Show("push");
				return 0;
			}
			g_fetched = target + (a_ev->value ? " = " : " failed: ") + text;
			if (g_api->IsShown(g_app) && g_pageId == "more") Show();
			return 0;
		case STARPHONE_EVENT_ACTION:
			g_fetched = "action " + target + (a_ev->value ? " done " : " not done: ") + text;
			if (g_api->IsShown(g_app) && g_pageId == "more") Show();
			return 0;
		case STARPHONE_EVENT_TOPIC:
			g_topic = target + " " + text;
			if (g_api->IsShown(g_app) && g_pageId == "more") Show();
			return 0;
		case STARPHONE_EVENT_MESSAGE:
			g_fetched = "message from " + target + ": " + text;
			if (g_api->IsShown(g_app) && g_pageId == "more") Show();
			return 0;
		case STARPHONE_EVENT_KEY:
			// book pages: Left / Right turn the page
			if (g_pageId != "book" || (a_ev->key != STARPHONE_KEY_LEFT && a_ev->key != STARPHONE_KEY_RIGHT)) return 0;
			{
				const int next = g_bookPage + (a_ev->key == STARPHONE_KEY_RIGHT ? 1 : -1);
				if (next < 0 || next >= int(g_bookPages.size())) return 1;
				g_bookPage = next;
				Show(a_ev->key == STARPHONE_KEY_RIGHT ? "push" : "pop");
			}
			return 1;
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
			anim = next == "home" || (next == "more" && (g_pageId == "book" || g_pageId == "canvas")) ? "pop" : next == g_pageId ? "" : "push";
			g_pageId = next;
			if (next == "picture" || next == "canvas") DrawRings(g_ticks);
			if (next == "more" && !HasV1More()) g_pageId = "home";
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
		} else if (target.rfind("f:", 0) == 0) {  // Fetch: the answer comes as an event
			const auto key = target.substr(2);
			g_api->Fetch(g_app, key.c_str(), key == "inventory:BOOK" ? "books" : key.c_str());
		} else if (target.rfind("book:", 0) == 0) {
			for (const auto& [id, name] : g_books) {
				if ("book:" + id == target) g_bookName = name;
			}
			g_api->Fetch(g_app, target.c_str(), target.c_str());
			return 0;
		} else if (target.rfind("a:pay:", 0) == 0) {
			const auto args = R"({ "amount": )" + target.substr(6) + " }";
			const int  r = g_api->Action(g_app, "pay", args.c_str(), "pay");
			if (r < 0) g_fetched = "pay refused right away: " + Num(r);
		} else if (target == "a:camera") {
			g_api->Action(g_app, "open_camera", nullptr, "camera");
			return 0;
		} else if (target == "a:message") {
			g_api->Action(g_app, "message", R"({ "title": "Hello", "text": "Posted by Action" })", "message");
		} else if (target == "a:open") {
			g_api->Action(g_app, "open_app", R"({ "id": "starphone.hello", "path": "more" })", "open");
			return 0;
		} else if (target == "send") {
			g_api->Send(g_app, "starphone.hello", "ping");
		} else if (target == "wav") {
			g_api->PlayFile(g_app, "hello.wav");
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
		if (!g_api || g_api->size < offsetof(StarPhoneAPI, Query) + sizeof(void*)) {  // an older phone has fewer functions (HasV1More for the rest)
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
			if (HasV1More()) {
				g_api->SetName(g_app, "ru", "Пример");
				for (const char* t : { "quest_update", "level_up", "location_change", "weapon_drawn", "item_added", "photo_taken", "credits_change" }) {
					g_api->Subscribe(g_app, t, 1);
				}
			}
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
