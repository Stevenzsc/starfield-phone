// The app API other SFSE plugins use to add apps to the phone (plugin/include/StarPhoneAPI.h): a C function table
// exported as StarPhone_GetAPI, wrapping Ui::Ext*. A crash inside an app's callback is caught and logged once, and
// that app gets no more events.
// This file does not use CommonLibSF.

#include "StarPhoneAPI.h"
#include "lang.h"
#include "ui.h"

#define NOMINMAX
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <memory>
#include <string>

namespace
{
	// SEH guard: a fault in another author's callback must not take the phone (and the save) down silently.
	// Returns false when the call faulted. No C++ objects with destructors in this frame (SEH rule).
	bool CallGuarded(StarPhoneEventFn a_fn, void* a_user, const StarPhoneEvent* a_ev)
	{
		__try {
			a_fn(a_user, a_ev);
			return true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			return false;
		}
	}

	std::string Str(const char* a_text) { return a_text ? std::string(a_text) : std::string{}; }

	int32_t __cdecl RegisterApp(const StarPhoneAppDesc* a_desc)
	{
		if (!a_desc || a_desc->size < sizeof(StarPhoneAppDesc)) return -1;
		Ui::ExtAppDesc d;
		d.id = Str(a_desc->id);
		d.nameZh = Str(a_desc->name_zh);
		d.nameEn = Str(a_desc->name_en);
		d.icon = int(a_desc->icon);
		d.drain = a_desc->drain;
		d.dir = Str(a_desc->dir);
		if (const auto fn = a_desc->on_event) {
			void* const user = a_desc->user;
			const auto  id = d.id;
			auto        dead = std::make_shared<std::atomic_bool>(false);
			d.onEvent = [fn, user, id, dead](int a_type, int a_app, const std::string& a_target) {
				if (dead->load()) return;
				StarPhoneEvent ev{};
				ev.size = sizeof(StarPhoneEvent);
				ev.type = uint32_t(a_type);
				ev.app = a_app;
				ev.target = a_target.c_str();
				if (!CallGuarded(fn, user, &ev)) {
					dead->store(true);
					char msg[256];
					std::snprintf(msg, sizeof(msg), "app api: '%s' crashed in its event handler (type %d); it gets no more events", id.c_str(), a_type);
					Ui::ExtLog(msg);
					Ui::ExtNotify(a_app, {}, Tr("应用出错，已停止响应。"));
				}
			};
		}
		return Ui::ExtRegister(d);
	}

	int32_t __cdecl SetPage(int32_t a_app, const char* a_json)
	{
		if (!a_json) return -1;
		return Ui::ExtSetPage(a_app, a_json) ? 0 : -1;
	}

	void __cdecl Notify(int32_t a_app, const char* a_title, const char* a_text)
	{
		Ui::ExtNotify(a_app, Str(a_title), Str(a_text));
	}

	int32_t __cdecl Language() { return Lang::English() ? 2 : 1; }

	int32_t __cdecl IsShown(int32_t a_app) { return Ui::ExtShown(a_app) ? 1 : 0; }

	const StarPhoneAPI kApi{
		STARPHONE_API_VERSION,
		sizeof(StarPhoneAPI),
		RegisterApp,
		SetPage,
		Notify,
		Language,
		IsShown,
	};
}

extern "C" __declspec(dllexport) const StarPhoneAPI* StarPhone_GetAPI(uint32_t a_version)
{
	return a_version >= 1 && a_version <= STARPHONE_API_VERSION ? &kApi : nullptr;
}
