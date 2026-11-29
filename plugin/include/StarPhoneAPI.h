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
 *       "anim": "push",                    optional: "push" (deeper page) or "pop" (back): slides like the
 *                                          built-in apps when the page is on screen; default no animation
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
 *   Pictures are cached by path: write a changed picture under a new file name.
 *
 * Keys
 *   While your page is on screen, every key first goes to you as STARPHONE_EVENT_KEY (with the selected link's "to"
 *   in target). Return 1 if you used it: the phone then does nothing else with it (and clicks). Return 0 and the
 *   phone does its default: Up / Down move between links, Left / Right change a slider, Enter on a link or slider
 *   sends STARPHONE_EVENT_LINK with its "to" ({n} replaced by the slider's number), Back sends the page's "back"
 *   target as a link event, or leaves the app. Holding Back always goes to the app's first page via the home screen.
 *   Return values of other events are ignored.
 *
 * Threads
 *   Every function may be called from any thread. Your on_event callback runs on the game's main thread (the SFSE
 *   task that drives the phone) and must return quickly: do network or disk work on your own thread, then call
 *   SetPage() from there. A crash inside on_event is caught: the phone logs it and sends that app no more events.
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
#define STARPHONE_EVENT_OPEN     1 /* your page is now on screen (the player opened the app, or took the phone out on it) */
#define STARPHONE_EVENT_CLOSE    2 /* your page left the screen (Back, another app, or the phone was put away) */
#define STARPHONE_EVENT_LINK     3 /* Enter on a link or slider, or Back with a page "back": target = its "to" */
#define STARPHONE_EVENT_KEY      4 /* a key while your page is shown: key = STARPHONE_KEY_*; return 1 if used */
#define STARPHONE_EVENT_LANGUAGE 5 /* to every app: the UI language changed, value = 1 Chinese / 2 English */
#define STARPHONE_EVENT_PHONE    6 /* to every app: value = 1 the phone was taken out, 0 put away */

/* keys (keyboard arrows / Enter / Backspace and the controller's D-pad / A / B) */
#define STARPHONE_KEY_UP    1
#define STARPHONE_KEY_DOWN  2
#define STARPHONE_KEY_LEFT  3
#define STARPHONE_KEY_RIGHT 4
#define STARPHONE_KEY_ENTER 5
#define STARPHONE_KEY_BACK  6

typedef struct StarPhoneEvent
{
	uint32_t    size;   /* sizeof(StarPhoneEvent) of the phone that sent it */
	uint32_t    type;   /* STARPHONE_EVENT_* */
	int32_t     app;    /* the handle RegisterApp returned */
	const char* target; /* UTF-8; "" when the event has none. Valid only during the callback */
	int32_t     key;    /* STARPHONE_EVENT_KEY: STARPHONE_KEY_*; else 0 */
	int32_t     value;  /* STARPHONE_EVENT_LANGUAGE / _PHONE: see above; else 0 */
} StarPhoneEvent;

/* return 1 to say "used" for STARPHONE_EVENT_KEY; 0 otherwise */
typedef int32_t (*StarPhoneEventFn)(void* user, const StarPhoneEvent* event);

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

/* the phone's state, from GetState */
typedef struct StarPhoneState
{
	uint32_t size;       /* set it to sizeof(StarPhoneState) before the call */
	int32_t  battery;    /* 0..100 percent (0 = empty: the phone shows only its Charge page) */
	int32_t  can_charge; /* 1 at an outpost, aboard the home ship or in a player house */
	int32_t  signal;     /* SolNet bars 0..4, -1 not measured yet */
	int32_t  language;   /* 1 Chinese, 2 English */
	int32_t  phone_out;  /* 1 while the phone is in the player's hand */
	int32_t  shown_app;  /* handle of the external app on screen, -1 none */
} StarPhoneState;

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

	/* Put a message in the phone's Messages app (with a banner while the phone is out). NULL title = app name. */
	void (*Notify)(int32_t app, const char* title_utf8, const char* text_utf8);

	/* The phone's UI language now: 1 Chinese, 2 English. */
	int32_t (*Language)(void);

	/* 1 while this app's page is on screen and the phone is out, else 0. */
	int32_t (*IsShown)(int32_t app);

	/* Number in a red badge on the app's tile (like unread messages); 0 hides it. Shown up to 99. */
	void (*SetBadge)(int32_t app, int32_t count);

	/* Fill *state (set state->size first; fields past it are not written). Returns 0, or -1 if state is NULL. */
	int32_t (*GetState)(StarPhoneState* state);
} StarPhoneAPI;

/* exported by PhoneTest.dll; returns NULL if a_version is newer than the phone */
typedef const StarPhoneAPI* (*StarPhone_GetAPI_t)(uint32_t version);

#ifdef __cplusplus
}
#endif

#endif /* STARPHONE_API_H */
