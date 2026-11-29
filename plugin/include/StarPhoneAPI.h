/*
 * StarPhoneAPI.h - add your own app to StarPhone Pro Max (PhoneTest.dll), version 1.
 *
 * Copy this header into your SFSE plugin. It is plain C: no CommonLibSF, no C++ runtime types cross the boundary.
 *
 * Getting the API
 *   After every SFSE plugin is loaded (SFSE message kPostLoad or later), ask PhoneTest.dll for its function table:
 *
 *     HMODULE phone = GetModuleHandleW(L"PhoneTest.dll");
 *     StarPhone_GetAPI_t get = phone ? (StarPhone_GetAPI_t)GetProcAddress(phone, "StarPhone_GetAPI") : NULL;
 *     const StarPhoneAPI* api = get ? get(STARPHONE_API_VERSION) : NULL;
 *
 *   NULL means the phone is not installed or is older than this header: run without the phone.
 *
 * Your app
 *   RegisterApp() puts a tile on the phone's home screen (after the built-in apps). When the player opens it, the
 *   phone shows the page you last gave with SetPage(). A page is JSON, the same block format as SolNet sites
 *   (Data\SFSE\Plugins\PhoneTest\web\*.json), so it looks like the rest of the phone:
 *
 *     {
 *       "id": "home",                      optional: a new id resets the scroll position and selection
 *       "title": { "zh": "你好", "en": "Hello" },   optional: the header (default: the app's name)
 *       "back": "go-home",                 optional: Back sends this link event instead of leaving the app
 *       "blocks": [
 *         { "h": "Heading" },
 *         { "p": "A paragraph that wraps." },
 *         { "kv": ["Label", "Value", 0.5] },          third item optional: a 0..1 bar
 *         { "link": "Play", "to": "play", "sub": "a dim second line" },
 *         { "slider": "Volume", "to": "vol:{n}", "sub": "{n} %", "min": 0, "max": 100, "start": 60 },
 *         { "note": "small dim text" },
 *         { "img": "C:\\path\\cover.png" },          absolute, or relative to StarPhoneAppDesc.dir
 *         { "chart": [1, 4, 2, 8], "title": "caption" },
 *         { "hr": true }
 *       ]
 *     }
 *
 *   Every text can be a string or { "zh": "...", "en": "..." }; the phone shows the player's language.
 *   Up / Down move between links, Enter on a link sends STARPHONE_EVENT_LINK with its "to" string. Left / Right
 *   change a slider; Enter on it sends its "to" with {n} replaced by the number.
 *   Pictures are cached by path: write a changed picture under a new file name.
 *
 * Threads
 *   Every function may be called from any thread. Your on_event callback runs on the game's main thread (the SFSE
 *   task that drives the phone) and must return quickly: do network or disk work on your own thread, then call
 *   SetPage() from there.
 *
 * Stability
 *   This is version 1. Later versions only add functions at the end of StarPhoneAPI and fields at the end of the
 *   structs (that is what the size fields are for); a plugin built against version 1 keeps working.
 */
#ifndef STARPHONE_API_H
#define STARPHONE_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STARPHONE_API_VERSION 1

/* event types */
#define STARPHONE_EVENT_OPEN  1 /* your app's page is now on screen (the player opened it, or took the phone out on it) */
#define STARPHONE_EVENT_CLOSE 2 /* your app's page left the screen (Back, another app, or the phone was put away) */
#define STARPHONE_EVENT_LINK  3 /* Enter on a link or slider, or Back with a page "back" target: target = its "to" */

typedef struct StarPhoneEvent
{
	uint32_t    size;   /* sizeof(StarPhoneEvent) of the phone that sent it */
	uint32_t    type;   /* STARPHONE_EVENT_* */
	int32_t     app;    /* the handle RegisterApp returned */
	const char* target; /* UTF-8; "" when the event has none. Valid only during the callback */
} StarPhoneEvent;

typedef void (*StarPhoneEventFn)(void* user, const StarPhoneEvent* event);

typedef struct StarPhoneAppDesc
{
	uint32_t         size;    /* sizeof(StarPhoneAppDesc) */
	const char*      id;      /* unique, ASCII, e.g. "author.music": registering the same id again updates that app */
	const char*      name_zh; /* tile label in Chinese (UTF-8); also the name in the battery usage list */
	const char*      name_en; /* tile label in English; NULL = name_zh */
	uint32_t         icon;    /* Segoe Fluent Icons / MDL2 code point, e.g. 0xE8D6 (Audio); 0 = first letter of the name */
	float            drain;   /* battery use while shown, on top of the screen (screen at full brightness = 1);
	                             0.05 .. 1, 0 = 0.1 */
	const char*      dir;     /* folder for relative "img" paths (UTF-8); NULL = none */
	StarPhoneEventFn on_event;
	void*            user;    /* passed back to on_event */
} StarPhoneAppDesc;

typedef struct StarPhoneAPI
{
	uint32_t version; /* STARPHONE_API_VERSION of the phone (>= the one you asked for) */
	uint32_t size;    /* sizeof(StarPhoneAPI) of the phone */

	/* Add (or update, same id) an app tile. Returns the app handle, or -1 (bad desc, or too many apps). The strings
	   are copied. */
	int32_t (*RegisterApp)(const StarPhoneAppDesc* desc);

	/* Replace the app's page (JSON, UTF-8, see above). Returns 0 on success, -1 if the handle is unknown or the JSON
	   does not parse (the old page stays; the reason is written to PhoneTest.log). */
	int32_t (*SetPage)(int32_t app, const char* page_json);

	/* Put a message in the phone's Messages app (with a banner while the phone is out). */
	void (*Notify)(int32_t app, const char* title_utf8, const char* text_utf8);

	/* The phone's UI language now: 1 Chinese, 2 English. */
	int32_t (*Language)(void);

	/* 1 while this app's page is on screen and the phone is out, else 0. */
	int32_t (*IsShown)(int32_t app);
} StarPhoneAPI;

/* exported by PhoneTest.dll; returns NULL if a_version is newer than the phone */
typedef const StarPhoneAPI* (*StarPhone_GetAPI_t)(uint32_t version);

#ifdef __cplusplus
}
#endif

#endif /* STARPHONE_API_H */
