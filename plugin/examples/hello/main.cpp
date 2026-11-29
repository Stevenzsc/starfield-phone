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

	std::string AboutPage()
	{
		return R"({ "id": "about", "back": "home", "title": { "zh": "关于", "en": "About" }, "blocks": [
			{ "p": { "zh": "退格回到上一页：页面的 \"back\" 让返回键发给应用，而不是离开应用。",
			         "en": "Back returns to the first page: the page's \"back\" sends the Back key to the app instead of leaving it." } },
			{ "hr": true },
			{ "note": "StarPhoneAPI v1" }
		] })";
	}

	void Show()
	{
		g_api->SetPage(g_app, (g_about ? AboutPage() : HomePage()).c_str());
	}

	// on the game thread
	void OnEvent(void*, const StarPhoneEvent* a_ev)
	{
		if (a_ev->type == STARPHONE_EVENT_OPEN) {
			g_about = false;
			Show();
			return;
		}
		if (a_ev->type != STARPHONE_EVENT_LINK) return;
		const std::string to = a_ev->target;
		if (to == "add") {
			++g_count;
		} else if (to.rfind("vol:", 0) == 0) {
			g_volume = std::atoi(to.c_str() + 4);
		} else if (to == "notify") {
			const bool en = g_api->Language() == 2;
			g_api->Notify(g_app, nullptr, en ? "Hello from another plugin." : "来自另一个插件的问候。");
		} else if (to == "about") {
			g_about = true;
		} else if (to == "home") {
			g_about = false;
		}
		Show();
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
