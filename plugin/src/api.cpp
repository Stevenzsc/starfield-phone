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
#include <cstddef>
#include <vector>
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
		// "flags" came last: a desc without it is accepted (no flags)
		if (!a_desc || a_desc->size < offsetof(StarPhoneAppDesc, flags)) return -1;
		Ui::ExtAppDesc d;
		d.id = Str(a_desc->id);
		d.nameZh = Str(a_desc->name_zh);
		d.nameEn = Str(a_desc->name_en);
		d.icon = int(a_desc->icon);
		d.drain = a_desc->drain;
		d.dir = Str(a_desc->dir);
		d.localPaths = true;  // a native plugin: absolute paths as documented in StarPhoneAPI.h (never network paths)
		d.settings = a_desc->size >= sizeof(StarPhoneAppDesc) && (a_desc->flags & STARPHONE_APP_HAS_SETTINGS);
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
				ev.text = a_ev.text.c_str();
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

	int32_t __cdecl Language() { return Lang::Chinese() ? 1 : 2; }

	const char* __cdecl LanguageCode() { return Lang::Code().c_str(); }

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

	// a_value into a_buf (a_size bytes, 0-terminated, cut), returns its full length
	int32_t CopyOut(const std::string& a_value, char* a_buf, uint32_t a_size)
	{
		if (a_buf && a_size > 0) {
			const std::size_t n = a_value.size() < a_size - 1 ? a_value.size() : a_size - 1;
			std::memcpy(a_buf, a_value.data(), n);
			a_buf[n] = 0;
		}
		return int32_t(a_value.size());
	}

	int32_t __cdecl ApiOpenKeyboard(int32_t a_app, const char* a_tag, const char* a_hint, const char* a_text, int32_t a_maxLen)
	{
		return Ui::ExtOpenKeyboard(a_app, Str(a_tag), Str(a_hint), Str(a_text), a_maxLen);
	}

	int32_t __cdecl ApiOpenDialog(int32_t a_app, const char* a_tag, const char* a_title, const char* a_text, const char* a_button0, const char* a_button1)
	{
		return Ui::ExtOpenDialog(a_app, Str(a_tag), Str(a_title), Str(a_text), Str(a_button0), Str(a_button1));
	}

	int32_t __cdecl ApiSetTimer(int32_t a_app, const char* a_tag, uint32_t a_ms, int32_t a_repeat)
	{
		return Ui::ExtSetTimer(a_app, Str(a_tag), a_ms > 86400000u ? 86400000 : int(a_ms), a_repeat != 0);
	}

	int32_t __cdecl ApiSetImage(int32_t a_app, const char* a_name, const uint8_t* a_rgba, int32_t a_w, int32_t a_h)
	{
		std::vector<std::uint8_t> px;
		if (a_rgba && a_w > 0 && a_h > 0 && a_w <= 2048 && a_h <= 2048) px.assign(a_rgba, a_rgba + std::size_t(a_w) * std::size_t(a_h) * 4);
		return Ui::ExtSetImage(a_app, Str(a_name), std::move(px), a_w, a_h);
	}

	void __cdecl ApiPlaySound(int32_t a_app, const char* a_name) { Ui::ExtSound(a_app, Str(a_name)); }

	void __cdecl ApiVibrate(int32_t a_app, float a_strength, float a_seconds) { Ui::ExtVibrate(a_app, a_strength, a_seconds); }

	int32_t __cdecl ApiStoreSet(int32_t a_app, int32_t a_scope, const char* a_key, const char* a_value)
	{
		if (!a_value) return Ui::ExtStoreSet(a_app, Str(a_key), nullptr, a_scope);
		const std::string v = a_value;
		return Ui::ExtStoreSet(a_app, Str(a_key), &v, a_scope);
	}

	int32_t __cdecl ApiStoreGet(int32_t a_app, int32_t a_scope, const char* a_key, char* a_buf, uint32_t a_size)
	{
		std::string v;
		if (!Ui::ExtStoreGet(a_app, Str(a_key), v, a_scope)) return CopyOut({}, a_buf, a_size), -1;
		return CopyOut(v, a_buf, a_size);
	}

	int32_t __cdecl ApiQuery(const char* a_key, char* a_buf, uint32_t a_size)
	{
		std::string v;
		if (!Ui::ExtQuery(Str(a_key), v)) return CopyOut({}, a_buf, a_size), -1;
		return CopyOut(v, a_buf, a_size);
	}

	int32_t __cdecl ApiFetch(int32_t a_app, const char* a_key, const char* a_tag) { return Ui::ExtFetch(a_app, Str(a_key), Str(a_tag)); }

	int32_t __cdecl ApiAction(int32_t a_app, const char* a_action, const char* a_args, const char* a_tag)
	{
		return Ui::ExtAction(a_app, Str(a_action), Str(a_args), Str(a_tag));
	}

	int32_t __cdecl ApiSubscribe(int32_t a_app, const char* a_topic, int32_t a_on) { return Ui::ExtSubscribe(a_app, Str(a_topic), a_on != 0); }

	int32_t __cdecl ApiSend(int32_t a_app, const char* a_to, const char* a_text) { return Ui::ExtSend(a_app, Str(a_to), Str(a_text)); }

	int32_t __cdecl ApiSetName(int32_t a_app, const char* a_code, const char* a_name) { return Ui::ExtSetName(a_app, Str(a_code), Str(a_name)); }

	int32_t __cdecl ApiSetWidget(int32_t a_app, const char* a_text) { return Ui::ExtSetWidget(a_app, Str(a_text)); }

	int32_t __cdecl ApiPlayFile(int32_t a_app, const char* a_path) { return Ui::ExtPlayFile(a_app, Str(a_path)); }

	int32_t __cdecl ApiTextCapture(int32_t a_app, int32_t a_on) { return Ui::ExtTextCapture(a_app, a_on != 0); }

	int32_t __cdecl ApiSetCard(int32_t a_app, const char* a_json) { return Ui::ExtSetCard(a_app, Str(a_json)); }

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
		ApiOpenKeyboard,
		ApiOpenDialog,
		ApiSetTimer,
		ApiSetImage,
		ApiPlaySound,
		ApiVibrate,
		ApiStoreSet,
		ApiStoreGet,
		ApiQuery,
		LanguageCode,
		ApiFetch,
		ApiAction,
		ApiSubscribe,
		ApiSend,
		ApiSetName,
		ApiSetWidget,
		ApiPlayFile,
		ApiTextCapture,
		ApiSetCard,
	};
}

extern "C" __declspec(dllexport) const StarPhoneAPI* StarPhone_GetAPI(uint32_t a_version)
{
	return a_version >= 1 && a_version <= STARPHONE_API_VERSION ? &kApi : nullptr;
}
