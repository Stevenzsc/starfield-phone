// Controller input for the phone: the game's button events (FeedGame) merged with XInput polling.

#include "gamepad.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xinput.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <mutex>

namespace
{
	using clock = std::chrono::steady_clock;
	using GetState_t = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);

	GetState_t g_getState = nullptr;
	bool       g_loadTried = false;
	int        g_pad = -1;  // connected pad index, -1 none
	int        g_nextSlot = 0;  // the slot the next scan looks at
	clock::time_point g_nextPoll{}, g_nextScan{};

	std::uint32_t     g_now = 0, g_prev = 0, g_pressed = 0, g_repeat = 0;
	clock::time_point g_downAt[32]{};
	clock::time_point g_nextRepeat[32]{};
	bool              g_gestureLatched = false;
	bool              g_stickActive = false;  // a stick is pushed (last poll)
	bool              g_active = false;       // pad used in the last Update (button down or stick pushed)

	// the game's button events (FeedGame, any thread): a held button sends an event every game frame, so a button not
	// heard of for kGameStale counts as released (a release event the hooks did not see must not leave it stuck)
	std::mutex        g_gameLock;
	std::uint64_t     g_gameEvents = 0;  // button events heard (diagnostics)
	bool              g_xinputSeen = false;  // an XInput pad was found at some point (diagnostics)
	std::uint32_t     g_gameHeld = 0;   // down in the last event of each button
	std::uint32_t     g_gameTaps = 0;   // went down since the last Update (a press and release between two Updates)
	clock::time_point g_gameSeen[32]{};
	clock::time_point g_gameLast{};     // last gamepad event of any button
	constexpr auto    kGameStale = std::chrono::milliseconds(250);
	constexpr auto    kGameConnected = std::chrono::seconds(30);  // a pad the game heard from lately counts as connected

	constexpr auto kPollEvery = std::chrono::milliseconds(8);
	// XInputGetState on an empty slot is slow (milliseconds on some PCs): a scan looks at one slot, and rarely. Four
	// empty slots every second made the game stutter (user report).
	constexpr auto kScanEvery = std::chrono::milliseconds(2500);
	constexpr auto kRepeatDelay = std::chrono::milliseconds(400);
	constexpr auto kRepeatEvery = std::chrono::milliseconds(110);
	constexpr float kHoldOpen = 0.5f;

	int Bit(std::uint32_t a_button)
	{
		for (int i = 0; i < 32; ++i) {
			if (a_button == (1u << i)) return i;
		}
		return 0;
	}

	bool Load()
	{
		if (g_loadTried) return g_getState != nullptr;
		g_loadTried = true;
		for (const wchar_t* dll : { L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll" }) {
			if (HMODULE m = LoadLibraryW(dll)) {
				g_getState = reinterpret_cast<GetState_t>(GetProcAddress(m, "XInputGetState"));
				if (g_getState) return true;
			}
		}
		return false;
	}

	std::uint32_t Read(int a_pad, bool& a_ok)
	{
		XINPUT_STATE st{};
		a_ok = g_getState(DWORD(a_pad), &st) == ERROR_SUCCESS;
		if (!a_ok) return 0;
		std::uint32_t b = st.Gamepad.wButtons & 0xF3FF;
		if (st.Gamepad.bLeftTrigger > 128) b |= Gamepad::kLT;
		if (st.Gamepad.bRightTrigger > 128) b |= Gamepad::kRT;
		// sticks pushed well past the dead zone count as "the pad is in use" (not as buttons)
		constexpr int kStickActive = 16000;
		g_stickActive = std::abs(int(st.Gamepad.sThumbLX)) > kStickActive || std::abs(int(st.Gamepad.sThumbLY)) > kStickActive ||
		                std::abs(int(st.Gamepad.sThumbRX)) > kStickActive || std::abs(int(st.Gamepad.sThumbRY)) > kStickActive;
		return b;
	}

	// the buttons XInput reports down (0 without an XInput pad)
	std::uint32_t ReadXInput(clock::time_point a_now)
	{
		if (!Load()) return 0;
		std::uint32_t b = 0;
		bool          ok = false;
		if (g_pad >= 0) {
			b = Read(g_pad, ok);
			if (!ok) g_pad = -1;  // unplugged: scan again
		}
		if (g_pad < 0) {
			g_stickActive = false;
			if (a_now < g_nextScan) return 0;
			g_nextScan = a_now + kScanEvery;
			const int i = g_nextSlot;
			g_nextSlot = (g_nextSlot + 1) % 4;
			b = Read(i, ok);
			if (!ok) {
				g_stickActive = false;
				return 0;
			}
			g_pad = i;
			g_xinputSeen = true;
		}
		return b;
	}

	// the buttons the game's events report down, plus the ones tapped since the last call
	std::uint32_t ReadGame(clock::time_point a_now)
	{
		std::lock_guard lk(g_gameLock);
		for (int i = 0; i < 32; ++i) {
			const std::uint32_t m = 1u << i;
			if ((g_gameHeld & m) && a_now - g_gameSeen[i] > kGameStale) g_gameHeld &= ~m;
		}
		const std::uint32_t b = g_gameHeld | g_gameTaps;
		g_gameTaps = 0;
		return b;
	}
}

namespace Gamepad
{
	void FeedGame(std::uint32_t a_code, float a_value, float a_held)
	{
		std::uint32_t m = 0;
		if (a_code == 9) {
			m = kLT;
		} else if (a_code == 10) {
			m = kRT;
		} else if (a_code != 0 && (a_code & (a_code - 1)) == 0 && (a_code & 0xF3FF)) {
			m = a_code;  // one button: its XInput mask
		}
		if (!m) return;  // thumbsticks (11, 12) and anything else
		const bool down = a_value > 0.5f;
		const auto now = clock::now();
		std::lock_guard lk(g_gameLock);
		g_gameLast = now;
		++g_gameEvents;
		const int i = Bit(m);
		if (down) {
			// a new press (not a hold that went stale over a long frame, which would press the button a second time)
			if (!(g_gameHeld & m) && a_held <= 0.0f) g_gameTaps |= m;
			g_gameHeld |= m;
			g_gameSeen[i] = now;
		} else {
			g_gameHeld &= ~m;
		}
	}

	void Update()
	{
		g_pressed = 0;
		g_repeat = 0;
		g_active = false;
		const auto now = clock::now();
		if (now < g_nextPoll) return;
		g_nextPoll = now + kPollEvery;
		const std::uint32_t b = ReadXInput(now) | ReadGame(now);
		g_prev = g_now;
		g_now = b;
		g_pressed = g_now & ~g_prev;
		g_active = g_pressed != 0 || g_stickActive;
		for (int i = 0; i < 32; ++i) {
			const std::uint32_t m = 1u << i;
			if (g_pressed & m) {
				g_downAt[i] = now;
				g_nextRepeat[i] = now + kRepeatDelay;
				g_repeat |= m;
			} else if ((g_now & m) && now >= g_nextRepeat[i]) {
				g_nextRepeat[i] = now + kRepeatEvery;
				g_repeat |= m;
			}
		}
		if (!(g_now & (kDown | kView | kLB | kRB | kLS | kRS))) {
			g_gestureLatched = false;
		}
	}

	bool Connected()
	{
		if (g_pad >= 0) return true;
		std::lock_guard lk(g_gameLock);
		return g_gameLast != clock::time_point{} && clock::now() - g_gameLast < kGameConnected;
	}
	bool          Active() { return g_active; }

	std::string DebugLine()
	{
		char buf[160];
		std::lock_guard lk(g_gameLock);
		const long long ago = g_gameLast == clock::time_point{} ? -1 :
		                      std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - g_gameLast).count();
		std::snprintf(buf, sizeof(buf), "xinput slot %d (found before %d), game button events %llu (last %lld ms ago), buttons down %X",
			g_pad, g_xinputSeen ? 1 : 0, static_cast<unsigned long long>(g_gameEvents), ago, g_now);
		return buf;
	}
	bool          Down(std::uint32_t a_buttons) { return a_buttons && (g_now & a_buttons) == a_buttons; }
	bool          Pressed(std::uint32_t a_button) { return (g_pressed & a_button) != 0; }
	bool          Repeat(std::uint32_t a_button) { return (g_repeat & a_button) != 0; }
	std::uint32_t Any() { return g_now; }

	float HeldFor(std::uint32_t a_button)
	{
		if (!(g_now & a_button)) return 0.0f;
		return std::chrono::duration<float>(clock::now() - g_downAt[Bit(a_button)]).count();
	}

	bool OpenGesture(Open a_how)
	{
		if (g_gestureLatched) return false;
		bool done = false;
		switch (a_how) {
		case Open::kHoldDpadDown: done = HeldFor(kDown) >= kHoldOpen; break;
		case Open::kHoldView: done = HeldFor(kView) >= kHoldOpen; break;
		case Open::kLbRb: done = Down(kLB | kRB); break;
		case Open::kSticks: done = Down(kLS | kRS); break;
		default: break;
		}
		if (done) g_gestureLatched = true;
		return done;
	}

	const char* OpenName(Open a_how)
	{
		switch (a_how) {
		case Open::kHoldDpadDown: return "长按十字键下";
		case Open::kHoldView: return "长按 View";
		case Open::kLbRb: return "LB + RB";
		case Open::kSticks: return "按下双摇杆";
		default: return "关";
		}
	}
}
