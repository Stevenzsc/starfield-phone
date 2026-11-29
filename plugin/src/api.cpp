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
#include <cstring>
#include <memory>
#include <string>

namespace
{
	// SEH guard: a fault in another author's callback must not take the phone (and the save) down silently.
	// Returns false when the call faulted. No C++ objects with destructors in this frame (SEH rule).
	bool CallGuarded(StarPhoneEventFn a_fn, void* a_user, const StarPhoneEvent* a_ev, int32_t* a_result)
	{
		__try {
			*a_result = a_fn(a_user, a_ev);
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
			d.onEvent = [fn, user, id, dead](const Ui::ExtEvent& a_ev) -> int {
				if (dead->load()) return 0;
				StarPhoneEvent ev{};
				ev.size = sizeof(StarPhoneEvent);
				ev.type = uint32_t(a_ev.type);
				ev.app = a_ev.app;
				ev.target = a_ev.target.c_str();
				ev.key = a_ev.key;
				ev.value = a_ev.value;
				int32_t result = 0;
				if (!CallGuarded(fn, user, &ev, &result)) {
					dead->store(true);
					char msg[256];
					std::snprintf(msg, sizeof(msg), "app api: '%s' crashed in its event handler (type %d); it gets no more events", id.c_str(), a_ev.type);
					Ui::ExtLog(msg);
					Ui::ExtNotify(a_ev.app, {}, Tr("应用出错，已停止响应。"));
					return 0;
				}
				return result;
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

	void __cdecl SetBadge(int32_t a_app, int32_t a_count) { Ui::ExtSetBadge(a_app, a_count); }

	int32_t __cdecl GetState(StarPhoneState* a_state)
	{
		if (!a_state || a_state->size < sizeof(uint32_t)) return -1;
		const auto     s = Ui::ExtGetState();
		StarPhoneState full{};
		full.size = sizeof(StarPhoneState);
		full.battery = s.battery;
		full.can_charge = s.canCharge ? 1 : 0;
		full.signal = s.signal;
		full.language = s.language;
		full.phone_out = s.phoneOut ? 1 : 0;
		full.shown_app = s.shownApp;
		// only what the caller's struct has room for (an older header has a shorter struct); size stays theirs
		const std::size_t n = a_state->size < sizeof(full) ? a_state->size : sizeof(full);
		std::memcpy(reinterpret_cast<char*>(a_state) + sizeof(uint32_t), reinterpret_cast<const char*>(&full) + sizeof(uint32_t), n - sizeof(uint32_t));
		return 0;
	}

	const StarPhoneAPI kApi{
		STARPHONE_API_VERSION,
		sizeof(StarPhoneAPI),
		RegisterApp,
		SetPage,
		Notify,
		Language,
		IsShown,
		SetBadge,
		GetState,
	};
}

extern "C" __declspec(dllexport) const StarPhoneAPI* StarPhone_GetAPI(uint32_t a_version)
{
	return a_version >= 1 && a_version <= STARPHONE_API_VERSION ? &kApi : nullptr;
}
