// StarPhoneHello: the smallest external app for StarPhone Pro Max (plugin/include/StarPhoneAPI.h).
//
// Shows how an SFSE plugin adds an app tile: get the API after all plugins are loaded, register the app, give it a
// page, react to link events. Two pages ("home" and "about"), a counter, a slider and a message.
// Not part of the release package: it is the example for other authors and the API's test in game.

#include "SFSE/SFSE.h"

#include "StarPhoneAPI.h"

#include <cstdlib>
#include <string>

namespace
{
	const StarPhoneAPI* g_api = nullptr;
	int32_t             g_app = -1;
	int                 g_count = 0;
	int                 g_volume = 60;
	bool                g_about = false;  // which page is shown

	std::string HomePage()
	{
		const std::string n = std::to_string(g_count), v = std::to_string(g_volume);
		return R"({ "id": "home", "blocks": [
			{ "h": { "zh": "外部应用示例", "en": "External app example" } },
			{ "p": { "zh": "这个页面来自另一个 SFSE 插件。", "en": "This page comes from another SFSE plugin." } },
			{ "kv": [ { "zh": "计数", "en": "Count" }, ")" + n + R"(" ] },
			{ "link": { "zh": "加一", "en": "Add one" }, "to": "add" },
			{ "slider": { "zh": "音量", "en": "Volume" }, "to": "vol:{n}", "sub": { "zh": "Enter 确认 {n}%", "en": "Enter sets {n}%" },
			  "min": 0, "max": 100, "start": )" + v + R"( },
			{ "kv": [ { "zh": "已设音量", "en": "Volume set" }, ")" + v + R"(%", )" + std::to_string(g_volume / 100.0) + R"( ] },
			{ "link": { "zh": "发一条消息", "en": "Send a message" }, "to": "notify" },
			{ "link": { "zh": "关于", "en": "About" }, "to": "about", "sub": { "zh": "第二个页面", "en": "a second page" } }
		] })";
	}

	// the second page: the phone's state, and Left / Right taken as raw keys (they change the count)
	std::string AboutPage(const char* a_anim)
	{
		StarPhoneState s{};
		s.size = sizeof(s);
		g_api->GetState(&s);
		const auto num = [](int a_n) { return std::to_string(a_n); };
		return R"({ "id": "about", "back": "home", "anim": ")" + std::string(a_anim) + R"(", "title": { "zh": "关于", "en": "About" }, "blocks": [
			{ "p": { "zh": "左右键由应用自己处理：改变计数。退格回到上一页。",
			         "en": "Left / Right are handled by the app: they change the count. Back returns to the first page." } },
			{ "kv": [ { "zh": "计数", "en": "Count" }, ")" + num(g_count) + R"(" ] },
			{ "h": { "zh": "手机状态", "en": "Phone state" } },
			{ "kv": [ { "zh": "电量", "en": "Battery" }, ")" + num(s.battery) + R"(%", )" + std::to_string(s.battery / 100.0) + R"( ] },
			{ "kv": [ { "zh": "信号", "en": "Signal" }, ")" + num(s.signal) + R"(" ] },
			{ "kv": [ { "zh": "可充电", "en": "Can charge" }, ")" + num(s.can_charge) + R"(" ] },
			{ "hr": true },
			{ "note": "StarPhoneAPI v1" }
		] })";
	}

	void Show(const char* a_anim = "")
	{
		g_api->SetPage(g_app, (g_about ? AboutPage(a_anim) : HomePage()).c_str());
		g_api->SetBadge(g_app, g_count);  // the count also shows on the tile
	}

	// on the game thread
	int32_t OnEvent(void*, const StarPhoneEvent* a_ev)
	{
		switch (a_ev->type) {
		case STARPHONE_EVENT_OPEN:
			g_about = false;
			Show();
			return 0;
		case STARPHONE_EVENT_LANGUAGE:  // pages carry both languages; nothing to redo, but a real app might
			return 0;
		case STARPHONE_EVENT_KEY:
			// on the About page Left / Right are ours; everything else gets the phone's default
			if (g_about && (a_ev->key == STARPHONE_KEY_LEFT || a_ev->key == STARPHONE_KEY_RIGHT)) {
				g_count += a_ev->key == STARPHONE_KEY_RIGHT ? 1 : -1;
				Show();
				return 1;
			}
			return 0;
		case STARPHONE_EVENT_LINK:
			break;
		default:
			return 0;
		}
		const std::string to = a_ev->target;
		const char*       anim = "";
		if (to == "add") {
			++g_count;
		} else if (to.rfind("vol:", 0) == 0) {
			g_volume = std::atoi(to.c_str() + 4);
		} else if (to == "notify") {
			const bool en = g_api->Language() == 2;
			g_api->Notify(g_app, nullptr, en ? "Hello from another plugin." : "来自另一个插件的问候。");
		} else if (to == "about") {
			g_about = true;
			anim = "push";
		} else if (to == "home") {
			g_about = false;
			anim = "pop";
		}
		if (!g_about && *anim) {  // the first page has no "anim" field of its own: send it once with one
			std::string page = HomePage();
			page.insert(1, R"( "anim": "pop",)");
			g_api->SetPage(g_app, page.c_str());
			g_api->SetBadge(g_app, g_count);
			return 0;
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
		if (!g_api) {
			REX::WARN("StarPhone Pro Max not found (or too old): no app");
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
		g_app = g_api->RegisterApp(&d);
		REX::INFO("registered with the phone as app {}", g_app);
		if (g_app >= 0) Show();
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
