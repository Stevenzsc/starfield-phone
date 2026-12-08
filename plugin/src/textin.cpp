// Typing with the real keyboard and IME for external apps (textin.h).
// The game registers the keyboard as raw input (WM_INPUT; RegisterRawInputDevices is imported by Starfield.exe) and
// may ask for no legacy messages. While typing is on, the keyboard is registered again without RIDEV_NOLEGACY so
// WM_KEYDOWN / WM_CHAR / IME messages come, and key presses in WM_INPUT are answered here instead of by the game.
// Typing verified in game (2026-12-08). NOT verified: whether the IME's candidate window shows over the game.
// The same subclass also gives the phone the mouse (mousein.h), with or without typing.

#include "textin.h"
#include "mousein.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <imm.h>

#include <atomic>
#include <cstdio>
#include <mutex>

namespace
{
	void (*g_log)(const char*) = nullptr;
	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	std::mutex                 g_lock;
	std::vector<TextIn::Event> g_events;
	std::atomic_bool           g_on{ false };    // applied on the window's thread
	std::atomic_bool           g_want{ false };  // asked for by the game tick (Enable)
	UINT                       g_applyMsg = 0;   // posted to the window: apply g_want on its own thread
	HWND                       g_hwnd = nullptr;
	WNDPROC                    g_prev = nullptr;
	bool                       g_haveKbd = false;  // the game had a raw keyboard registration (restored on Enable(false))
	RAWINPUTDEVICE             g_kbd{};
	HIMC                       g_ownImc = nullptr;  // our IME context while the window had none
	HIMC                       g_prevImc = nullptr;
	wchar_t                    g_high = 0;
	bool                       g_held[256]{};  // keys down when typing began (the key that opened the page): ignored until let go  // UTF-16 high surrogate waiting for its low half
	std::atomic_bool           g_translateChecked{ false };
	std::atomic_bool           g_gameTranslates{ false };

	std::string Utf8(const wchar_t* a_w, int a_n)
	{
		if (a_n <= 0) return {};
		const int   n = WideCharToMultiByte(CP_UTF8, 0, a_w, a_n, nullptr, 0, nullptr, nullptr);
		std::string s(std::size_t(std::max(0, n)), '\0');
		if (n > 0) WideCharToMultiByte(CP_UTF8, 0, a_w, a_n, s.data(), n, nullptr, nullptr);
		return s;
	}

	std::string JsonString(const std::string& a_s)
	{
		std::string out = "\"";
		for (const char ch : a_s) {
			const auto u = static_cast<unsigned char>(ch);
			if (ch == '"' || ch == '\\') {
				out += '\\';
				out += ch;
			} else if (u < 0x20) {
				char b[8];
				std::snprintf(b, sizeof(b), "\\u%04x", u);
				out += b;
			} else {
				out += ch;
			}
		}
		return out + "\"";
	}

	void Push(TextIn::Event a_ev)
	{
		std::lock_guard lk(g_lock);
		if (g_events.size() < 512) g_events.push_back(std::move(a_ev));
	}

	int Mods()
	{
		int m = 0;
		if (GetKeyState(VK_SHIFT) & 0x8000) m |= 1;
		if (GetKeyState(VK_CONTROL) & 0x8000) m |= 2;
		if (GetKeyState(VK_MENU) & 0x8000) m |= 4;
		return m;
	}

	bool EditKey(WPARAM a_vk)
	{
		switch (a_vk) {
		case VK_BACK:
		case VK_TAB:
		case VK_RETURN:
		case VK_ESCAPE:
		case VK_PRIOR:
		case VK_NEXT:
		case VK_END:
		case VK_HOME:
		case VK_LEFT:
		case VK_UP:
		case VK_RIGHT:
		case VK_DOWN:
		case VK_DELETE: return true;
		default: return false;
		}
	}

	// the IME's unfinished text, its cursor and candidates as JSON
	void SendComposition(HWND a_hwnd, bool a_ended)
	{
		std::string json = "{\"text\":";
		int         cursor = 0;
		std::string text;
		std::string cand = "[]";
		int         sel = -1;
		if (!a_ended) {
			if (HIMC imc = ImmGetContext(a_hwnd)) {
				const LONG bytes = ImmGetCompositionStringW(imc, GCS_COMPSTR, nullptr, 0);
				if (bytes > 0) {
					std::wstring w(std::size_t(bytes) / sizeof(wchar_t), L'\0');
					ImmGetCompositionStringW(imc, GCS_COMPSTR, w.data(), DWORD(bytes));
					text = Utf8(w.data(), int(w.size()));
					cursor = int(ImmGetCompositionStringW(imc, GCS_CURSORPOS, nullptr, 0));
				}
				const DWORD size = ImmGetCandidateListW(imc, 0, nullptr, 0);
				if (size >= sizeof(CANDIDATELIST)) {
					std::vector<std::uint8_t> buf(size);
					auto*                     list = reinterpret_cast<CANDIDATELIST*>(buf.data());
					if (ImmGetCandidateListW(imc, 0, list, size) == size && list->dwCount > 0) {
						// the page the IME shows: dwPageStart .. + dwPageSize
						const DWORD start = list->dwPageStart, count = list->dwPageSize ? list->dwPageSize : 9;
						cand = "[";
						for (DWORD i = start; i < list->dwCount && i < start + count; ++i) {
							const DWORD off = list->dwOffset[i];
							if (off >= size) break;
							const auto* w = reinterpret_cast<const wchar_t*>(buf.data() + off);
							if (cand.size() > 1) cand += ',';
							cand += JsonString(Utf8(w, int(wcsnlen(w, (size - off) / sizeof(wchar_t)))));
						}
						cand += "]";
						sel = list->dwSelection >= start ? int(list->dwSelection - start) : -1;
					}
				}
				ImmReleaseContext(a_hwnd, imc);
			}
		}
		json += JsonString(text) + ",\"cursor\":" + std::to_string(cursor) + ",\"cand\":" + cand + ",\"sel\":" + std::to_string(sel) + "}";
		Push({ TextIn::Event::kCompose, std::move(json) });
	}

	void Apply();

	LRESULT CALLBACK Proc(HWND a_hwnd, UINT a_msg, WPARAM a_w, LPARAM a_l)
	{
		if (g_applyMsg && a_msg == g_applyMsg) {
			Apply();
			return 0;
		}
		// the mouse on the phone (mousein.h): packets the phone takes never reach the game
		if (a_msg == WM_INPUT && MouseIn::OnRawInput(reinterpret_cast<void*>(a_l))) return DefWindowProcW(a_hwnd, a_msg, a_w, a_l);
		if (!g_on.load()) return CallWindowProcW(g_prev, a_hwnd, a_msg, a_w, a_l);
		switch (a_msg) {
		case WM_INPUT: {
			// keyboard presses are ours; releases still go to the game (a key held when typing began is let go)
			RAWINPUT  raw{};
			UINT      size = sizeof(raw);
			const UINT got = GetRawInputData(reinterpret_cast<HRAWINPUT>(a_l), RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER));
			if (got != UINT(-1) && raw.header.dwType == RIM_TYPEKEYBOARD && !(raw.data.keyboard.Flags & RI_KEY_BREAK)) {
				return DefWindowProcW(a_hwnd, a_msg, a_w, a_l);
			}
			break;
		}
		case WM_KEYDOWN: {
			if (a_w == VK_PROCESSKEY) return DefWindowProcW(a_hwnd, a_msg, a_w, a_l);  // the IME took it
			if (a_w < 256 && g_held[a_w]) return 0;  // still held from before typing began (its repeats too)
			const int mods = Mods();
			if (EditKey(a_w) || (mods & 6)) Push({ TextIn::Event::kKey, {}, int(a_w), mods });
			// no WM_CHAR from the game's loop: translate here (checked on the first letter, digit or space: other keys
			// make no character either way)
			const bool printable = (a_w == VK_SPACE || (a_w >= '0' && a_w <= '9') || (a_w >= 'A' && a_w <= 'Z')) && !(mods & 6);
			if (printable && !g_translateChecked.exchange(true)) {
				MSG peek;
				g_gameTranslates = PeekMessageW(&peek, a_hwnd, WM_CHAR, WM_CHAR, PM_NOREMOVE) != 0;
				Log("textin: the game %s key presses into characters", g_gameTranslates.load() ? "translates" : "does not translate");
			}
			if (g_translateChecked.load() && !g_gameTranslates.load() && !(mods & 2)) {
				MSG m{ a_hwnd, a_msg, a_w, a_l, 0, {} };
				TranslateMessage(&m);
			}
			return 0;
		}
		case WM_KEYUP:
			if (a_w < 256) g_held[a_w] = false;
			return 0;
		case WM_CHAR: {
			const auto ch = wchar_t(a_w);
			if (ch >= 0xD800 && ch <= 0xDBFF) {
				g_high = ch;
				return 0;
			}
			if (ch < 0x20 || ch == 0x7F) return 0;  // Backspace, Enter, Tab, Escape, Ctrl+letter: key events
			if (ch >= 0xDC00 && ch <= 0xDFFF) {
				if (g_high) {
					const wchar_t pair[2] = { g_high, ch };
					Push({ TextIn::Event::kText, Utf8(pair, 2) });
				}
				g_high = 0;
				return 0;
			}
			g_high = 0;
			Push({ TextIn::Event::kText, Utf8(&ch, 1) });
			return 0;
		}
		case WM_IME_STARTCOMPOSITION: return 0;  // the app draws the unfinished text in its page
		case WM_IME_COMPOSITION: {
			if (a_l & GCS_RESULTSTR) {
				if (HIMC imc = ImmGetContext(a_hwnd)) {
					const LONG bytes = ImmGetCompositionStringW(imc, GCS_RESULTSTR, nullptr, 0);
					if (bytes > 0) {
						std::wstring w(std::size_t(bytes) / sizeof(wchar_t), L'\0');
						ImmGetCompositionStringW(imc, GCS_RESULTSTR, w.data(), DWORD(bytes));
						Push({ TextIn::Event::kText, Utf8(w.data(), int(w.size())) });
					}
					ImmReleaseContext(a_hwnd, imc);
				}
			}
			SendComposition(a_hwnd, false);
			return 0;
		}
		case WM_IME_ENDCOMPOSITION: SendComposition(a_hwnd, true); return 0;
		case WM_IME_NOTIFY:
			if (a_w == IMN_OPENCANDIDATE || a_w == IMN_CHANGECANDIDATE || a_w == IMN_CLOSECANDIDATE) SendComposition(a_hwnd, false);
			return DefWindowProcW(a_hwnd, a_msg, a_w, a_l);
		case WM_IME_CHAR: return 0;  // results came with WM_IME_COMPOSITION
		case WM_IME_SETCONTEXT:
		case WM_IME_REQUEST:
		case WM_INPUTLANGCHANGE:
		case WM_IME_CONTROL:
		case WM_IME_SELECT: return DefWindowProcW(a_hwnd, a_msg, a_w, a_l);
		default: break;
		}
		return CallWindowProcW(g_prev, a_hwnd, a_msg, a_w, a_l);
	}

	BOOL CALLBACK FindGameWindow(HWND a_hwnd, LPARAM a_out)
	{
		DWORD pid = 0;
		GetWindowThreadProcessId(a_hwnd, &pid);
		if (pid != GetCurrentProcessId() || !IsWindowVisible(a_hwnd) || GetWindow(a_hwnd, GW_OWNER)) return TRUE;
		RECT r{};
		GetClientRect(a_hwnd, &r);
		auto* best = reinterpret_cast<std::pair<HWND, long>*>(a_out);
		const long area = (r.right - r.left) * (r.bottom - r.top);
		if (area > best->second) *best = { a_hwnd, area };
		return TRUE;
	}

	bool Hook()
	{
		if (g_prev) return true;
		std::pair<HWND, long> best{ nullptr, 0 };
		EnumWindows(FindGameWindow, reinterpret_cast<LPARAM>(&best));
		if (!best.first) {
			Log("textin: game window not found");
			return false;
		}
		g_hwnd = best.first;
		if (!g_applyMsg) g_applyMsg = RegisterWindowMessageW(L"StarPhoneTextInApply");
		g_prev = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Proc)));
		if (!g_prev) {
			Log("textin: could not subclass the game window (%lu)", GetLastError());
			g_hwnd = nullptr;
			return false;
		}
		wchar_t cls[64]{};
		GetClassNameW(g_hwnd, cls, 64);
		Log("textin: game window %p '%s' subclassed", static_cast<void*>(g_hwnd), Utf8(cls, int(wcslen(cls))).c_str());
		return true;
	}

	// raw keyboard: legacy messages on while typing, the game's own flags afterwards
	void KeyboardLegacy(bool a_typing)
	{
		if (a_typing) {
			UINT n = 0;
			GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE));
			std::vector<RAWINPUTDEVICE> devs(n);
			g_haveKbd = false;
			if (n && GetRegisteredRawInputDevices(devs.data(), &n, sizeof(RAWINPUTDEVICE)) != UINT(-1)) {
				for (const auto& d : devs) {
					if (d.usUsagePage == 1 && d.usUsage == 6) {
						g_kbd = d;
						g_haveKbd = true;
					}
				}
			}
			if (!g_haveKbd) {
				Log("textin: the game has no raw keyboard registered");
				return;
			}
			RAWINPUTDEVICE d = g_kbd;
			d.dwFlags &= ~DWORD(RIDEV_NOLEGACY | RIDEV_NOHOTKEYS);
			if (d.dwFlags & (RIDEV_INPUTSINK | RIDEV_DEVNOTIFY | RIDEV_EXINPUTSINK)) {
				if (!d.hwndTarget) d.hwndTarget = g_hwnd;
			}
			const BOOL ok = RegisterRawInputDevices(&d, 1, sizeof(d));
			Log("textin: raw keyboard flags %08lX -> %08lX (%s)", g_kbd.dwFlags, d.dwFlags, ok ? "ok" : "failed");
		} else if (g_haveKbd) {
			RegisterRawInputDevices(&g_kbd, 1, sizeof(g_kbd));
			g_haveKbd = false;
		}
	}

	void Ime(bool a_typing)
	{
		if (a_typing) {
			g_prevImc = ImmAssociateContext(g_hwnd, nullptr);  // what the window had (nullptr: IME off for the game)
			if (g_prevImc) {
				ImmAssociateContext(g_hwnd, g_prevImc);
			} else {
				if (!g_ownImc) g_ownImc = ImmCreateContext();
				ImmAssociateContext(g_hwnd, g_ownImc);
			}
			Log("textin: IME context %s", g_prevImc ? "kept the game's" : "added");
		} else {
			if (HIMC imc = ImmGetContext(g_hwnd)) {
				ImmNotifyIME(imc, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
				ImmReleaseContext(g_hwnd, imc);
			}
			ImmAssociateContext(g_hwnd, g_prevImc);
			g_prevImc = nullptr;
		}
	}

	void Apply()
	{
		const bool on = g_want.load();
		if (on == g_on.load()) return;
		if (on) {
			KeyboardLegacy(true);
			Ime(true);
			g_high = 0;
			// The key press that opened the typing page (Enter on a link) is still queued as WM_KEYDOWN / WM_CHAR, or
			// held: without this it reached the new page at once (seen: a one-line field finished empty on Enter).
			for (int vk = 1; vk < 256; ++vk) g_held[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
			for (MSG m; PeekMessageW(&m, g_hwnd, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE);) {}
			g_on = true;
			Log("textin: typing on");
		} else {
			g_on = false;
			Ime(false);
			KeyboardLegacy(false);
			std::lock_guard lk(g_lock);
			g_events.push_back({ TextIn::Event::kCompose, "{\"text\":\"\",\"cursor\":0,\"cand\":[],\"sel\":-1}" });
			Log("textin: typing off");
		}
	}
}

namespace TextIn
{
	// The game tick runs on worker threads. IMM and raw input calls made there send messages to the window's thread
	// and can deadlock while that thread waits for the tick, so the change is posted and made by the window itself.
	bool Enable(bool a_on)
	{
		if (a_on == g_want.load()) return a_on;
		if (a_on && !Hook()) return false;
		g_want = a_on;
		if (g_hwnd) PostMessageW(g_hwnd, g_applyMsg, 0, 0);
		return a_on;
	}

	bool Active() { return g_want.load(); }

	bool HookWindow() { return Hook(); }

	std::vector<Event> Take()
	{
		std::lock_guard    lk(g_lock);
		std::vector<Event> out;
		out.swap(g_events);
		return out;
	}

	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }
}
