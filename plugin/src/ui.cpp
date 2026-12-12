// ConstellationOS window manager: the status bar, the home screen (clock, date, one tile per registered app), the app
// on screen with its system UI (keyboard, dialogs: os/sysui.cpp), page transitions, the message banner, and the
// app lifecycle (OnOpen / OnClose / keys). In the game's menu style: dark panels, thin rules, white selection, the
// four-colour stripe and button prompts.
// Rendered on the CPU with stb_truetype into a cached canvas; the canvas is rebuilt only when the shown minute or
// the orientation changes, and copied into the screen texture on every write.
//
// The font is loaded from the user's Windows fonts at runtime (no font ships with the mod).
// This file does not use CommonLibSF.

#include "ui.h"
#include "gamepad.h"
#include "lang.h"
#include "music.h"
#include "web.h"

#include "os/gfx.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/app.h"
#include "os/events.h"
#include "os/svc/notify.h"
#include "os/svc/power.h"
#include "os/svc/settings.h"
#include "os/svc/signal.h"
#include "os/svc/time.h"
#include "os/sysui.h"
#include "apps/apps.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <map>
#include <set>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
	Ui::LogFn g_log = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) {
			return;
		}
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	using namespace Gfx;
	using namespace Kit;
	bool g_fontOk = false;

	// ---- home screen: one tile per registered app (OS::Apps: the built-in apps, then external ones) ----
	constexpr int kMaxTiles = 96;  // six home pages of 16
	int           g_homeCols = 4;  // tile columns of the last drawn home screen (g_lock)
	int           g_homeRows = 4;  // tile rows of one home page (g_lock); more apps go on further pages
	IRect         g_cards[Svc::Settings::kMaxWidgets]{};  // widget cards of the last drawn first home page (g_lock)

	struct State
	{
		int           rotate = 0;
		bool          mirror = false;
		float         aspect = 1.0f;  // visible screen height / width (upright)
		// navigation
		int page = 0;      // Page
		int homeSel = 0;   // selected tile on the home screen
		int widgetSel = -1;  // selected widget card on the first home page (-1: a tile is selected)
		int openedApp = 0; // tile (index in OS::Apps) of the app on screen
		// safe area (fractions of the upright screen)
		float insetL = 0, insetT = 0, insetR = 0, insetB = 0;
	};

	enum Page
	{
		kHome,
		kAppPage,  // the app of tile State::openedApp: it draws and handles its own page
	};

	OS::App* g_openApp = nullptr;  // the app on screen (OnOpen sent, OnClose not yet), g_lock
	bool     g_fromCard = false;   // the app being launched was opened from its home widget card
	int      g_charge = 0;         // tile of the Charge app (an empty battery shows only it)

	OS::App& AppOf(int a_tile) { return *OS::Apps()[std::size_t(a_tile)]; }

	std::mutex& g_lock = OS::Lock();  // the OS lock (os/os.h)
	State      g_state;     // latest values (guarded)
	State      g_drawn;     // values the canvas was drawn with
	int        g_drawnDay = -1;  // calendar day the canvas was drawn on
	int        g_drawnMinute = -1;
	std::atomic<unsigned> g_version{ 1 };  // bumped on every navigation / settings change (OS::Invalidate)
	unsigned   g_drawnVersion = 0;
	Canvas     g_canvas;  // whole upright screen
	Canvas     g_inner;   // safe area
	int        g_navDir = 0;  // OS::Transition during the key being handled: 1 deeper, -1 back (Input's sound)

	// ---- transitions (iOS-like) ----
	// A page change snapshots what is on screen (g_shown), draws the new page once into g_inner, and then only
	// composites the two bitmaps (scale / slide / dim) until the animation ends: no text is laid out per frame.
	// The status bar stays fixed; only the rows under it move.
	enum class Anim
	{
		kNone,
		kLaunch,  // home -> app: the page grows out of its tile, home zooms in and dims behind it
		kClose,   // app -> home: the page shrinks back into its tile
		kPush,    // deeper page slides in from the right, the old one moves left (parallax) and dims
		kPop,     // reverse of kPush
		kWake,    // phone taken out: the screen fades in from black while the content settles from a slight zoom
	};
	struct Transition
	{
		Anim                                  kind = Anim::kNone;
		int                                   tile = 0;  // app tile for kLaunch / kClose
		std::chrono::steady_clock::time_point start{};
		float                                 seconds = 0.4f;
	};
	Anim             g_pending = Anim::kNone;  // set by Input / OnOpen, started by the next Render (g_lock)
	int              g_pendingTile = 0;
	Transition       g_anim;
	std::atomic_bool g_animating{ false };  // read by the screen writer to raise its frame rate
	Canvas           g_from;    // the screen as it was when the transition started (safe-area size)
	Canvas           g_shown;   // last composited safe area (without the banner)
	Canvas           g_view;    // g_shown + banner
	Canvas           g_bg;      // full-screen background
	int              g_statusBottom = 0;  // safe-area row under the status bar of the last drawn page
	IRect            g_tiles[kMaxTiles]{};            // home tiles of the last drawn home screen (safe-area coordinates)
	float            g_fade = 1.0f;       // screen brightness factor of the last composite (kWake)
	bool             g_bannerWasOn = false;

	constexpr float kBannerIn = 0.45f, kBannerOut = 0.3f;  // seconds

	// ---- the mouse cursor (Ui::Pointer*, Settings > Mouse) ----
	// Pages name what the cursor can point at while they are drawn (Kit::Hit); the cursor is drawn over the finished
	// screen, so moving it only composites again.
	struct HitBox
	{
		int   id = 0;
		IRect r;
	};
	constexpr int         kNoHit = INT_MIN;
	std::vector<HitBox>   g_hitsDraw;      // filled while a page is drawn
	std::vector<HitBox>   g_hits;          // the targets of the page on screen
	std::size_t           g_hitsSys = 0;   // g_hits from here on belong to the keyboard / dialog over the app
	bool                  g_pointerOn = false;
	float                 g_px = -1, g_py = -1;  // safe-area (g_inner) coordinates
	int                   g_hover = kNoHit;      // the target under the cursor
	bool                  g_pointerDrawn = false;  // the screen on the texture shows the cursor
	std::chrono::steady_clock::time_point g_pointerMoved{};
	bool                  g_clicking = false;       // a click is being handled (Kit::PointerClicking)
	bool                  g_clickHandled = false;   // ... and the app did it all (Kit::PointerHandled)
	bool                  g_rehover = false;        // the wheel scrolled the page: pick what is under the cursor once drawn
	int                   g_wheelDraw = 0;          // prompts of the page being drawn: 1 one names ↑↓, 2 one names ←→
	std::atomic_int       g_wheelAxis{ 0 };         // the page on screen: 0 the wheel is Up / Down, 1 Left / Right

	// the wheel stands for ←→ in a prompt list that names no ↑↓ (a photo: ←→ turns the page)
	template <class It, class Key>
	bool WheelSideways(It a_begin, It a_end, Key a_key)
	{
		bool vert = false, horz = false;
		for (auto it = a_begin; it != a_end; ++it) {
			const std::string_view k = a_key(*it);
			vert = vert || k.find("↑↓") != std::string_view::npos;
			horz = horz || k == "←→";
		}
		g_wheelDraw |= (vert ? 1 : 0) | (horz ? 2 : 0);
		return horz && !vert;
	}
}
namespace Kit
{
	// critically damped spring, normalised so it settles at t = 1 (the feel of UIKit's default spring)
	float Spring(float a_t)
	{
		if (a_t <= 0) return 0;
		if (a_t >= 1) return 1;
		const float w = 7.0f * a_t;
		return std::min(1.0f, (1.0f - (1.0f + w) * std::exp(-w)) / 0.99271f);
	}
}
namespace
{

	// under-damped spring (damping 0.75, ~3% overshoot) for the banner drop
	float SpringBouncy(float a_t)
	{
		if (a_t <= 0) return 0;
		if (a_t >= 1) return 1;
		constexpr float z = 0.75f, w = 10.0f;
		const float     wd = w * std::sqrt(1 - z * z);
		return 1.0f - std::exp(-z * w * a_t) * (std::cos(wd * a_t) + z / std::sqrt(1 - z * z) * std::sin(wd * a_t));
	}


	// copy rows [y0, y1) of a_src into a_dst shifted by a_ox, darkened by a_dim (0..1)
	void BlitShift(Canvas& a_dst, const Canvas& a_src, int a_ox, int a_y0, int a_y1, float a_dim)
	{
		const int x0 = std::max(0, a_ox), x1 = std::min(a_dst.w, a_src.w + a_ox);
		if (x1 <= x0) return;
		const int k = int((1.0f - std::clamp(a_dim, 0.0f, 1.0f)) * 256.0f);
		for (int y = std::max(0, a_y0); y < std::min({ a_y1, a_dst.h, a_src.h }); ++y) {
			auto*       d = &a_dst.px[(std::size_t(y) * a_dst.w + x0) * 4];
			const auto* s = &a_src.px[(std::size_t(y) * a_src.w + (x0 - a_ox)) * 4];
			if (k >= 256) {
				std::memcpy(d, s, std::size_t(x1 - x0) * 4);
				continue;
			}
			for (int i = 0; i < (x1 - x0) * 4; i += 4) {
				d[i] = std::uint8_t(s[i] * k >> 8), d[i + 1] = std::uint8_t(s[i + 1] * k >> 8), d[i + 2] = std::uint8_t(s[i + 2] * k >> 8);
				d[i + 3] = 255;
			}
		}
	}

	// draw rows [a_sy0, a_sy1) of a_src scaled into the rectangle (a_rx, a_ry, a_rw, a_rh) of a_dst, clipped to rows
	// [a_cy0, a_cy1); a_alpha blends over a_dst, a_dim darkens; bilinear or nearest sampling
	void BlitScaled(Canvas& a_dst, const Canvas& a_src, int a_sy0, int a_sy1, float a_rx, float a_ry, float a_rw, float a_rh,
		int a_cy0, int a_cy1, float a_alpha, float a_dim, bool a_bilinear)
	{
		if (a_rw < 1 || a_rh < 1 || a_alpha <= 0 || a_sy1 <= a_sy0 || a_src.w <= 0) return;
		const int   x0 = std::max(0, int(std::floor(a_rx))), x1 = std::min(a_dst.w, int(std::ceil(a_rx + a_rw)));
		const int   y0 = std::max({ 0, a_cy0, int(std::floor(a_ry)) }), y1 = std::min({ a_dst.h, a_cy1, int(std::ceil(a_ry + a_rh)) });
		const float kx = float(a_src.w) / a_rw, ky = float(a_sy1 - a_sy0) / a_rh;
		const float a = std::min(1.0f, a_alpha), keep = 1.0f - std::clamp(a_dim, 0.0f, 1.0f);
		static thread_local std::vector<int>   xi;
		static thread_local std::vector<float> xf;
		xi.resize(std::max(0, x1 - x0));
		xf.resize(xi.size());
		for (int x = x0; x < x1; ++x) {
			const float fx = std::clamp((x + 0.5f - a_rx) * kx - 0.5f, 0.0f, float(a_src.w - 1));
			xi[x - x0] = int(fx);
			xf[x - x0] = a_bilinear ? fx - float(int(fx)) : 0.0f;
		}
		for (int y = y0; y < y1; ++y) {
			const float fy = std::clamp(a_sy0 + (y + 0.5f - a_ry) * ky - 0.5f, float(a_sy0), float(a_sy1 - 1));
			const int   r0 = int(fy), r1 = std::min(r0 + 1, a_sy1 - 1);
			const float ty = a_bilinear ? fy - float(r0) : 0.0f;
			const auto* row0 = &a_src.px[std::size_t(r0) * a_src.w * 4];
			const auto* row1 = &a_src.px[std::size_t(r1) * a_src.w * 4];
			auto*       d = &a_dst.px[(std::size_t(y) * a_dst.w + x0) * 4];
			for (int x = x0; x < x1; ++x, d += 4) {
				const int   c0 = xi[x - x0], c1 = std::min(c0 + 1, a_src.w - 1);
				const float tx = xf[x - x0];
				for (int ch = 0; ch < 3; ++ch) {
					float v;
					if (a_bilinear) {
						const float top = row0[c0 * 4 + ch] + (row0[c1 * 4 + ch] - row0[c0 * 4 + ch]) * tx;
						const float bot = row1[c0 * 4 + ch] + (row1[c1 * 4 + ch] - row1[c0 * 4 + ch]) * tx;
						v = (top + (bot - top) * ty) * keep;
					} else {
						v = row0[c0 * 4 + ch] * keep;
					}
					d[ch] = std::uint8_t(a >= 1.0f ? v : d[ch] + (v - d[ch]) * a);
				}
				d[3] = 255;
			}
		}
	}

	// soft shadow left of column a_x (the edge of a page sliding over another)
	void ShadowLeft(Canvas& c, int a_x, int a_y0, int a_y1, int a_width, float a_strength)
	{
		for (int d = 0; d < a_width; ++d) {
			const int x = a_x - 1 - d;
			if (x < 0 || x >= c.w) continue;
			const float k = 1.0f - float(d) / float(a_width);
			const float a = a_strength * k * k;
			for (int y = std::max(0, a_y0); y < std::min(c.h, a_y1); ++y) c.Blend(x, y, { 0, 0, 0 }, a);
		}
	}

	// ---- selection box: slides to the new item with a little overshoot ----
	// Pages with a white selection block draw it through SelBox before their items, and colour each item by Covered
	// (dark text where the box is). While the box moves, Render redraws the page every frame (g_selMoving).
	struct SelAnim
	{
		int                                   page = -1;
		FRect                                 from, to;
		std::chrono::steady_clock::time_point start{};
		bool                                  active = false;
	};
	SelAnim         g_sel;
	bool            g_selMoving = false;  // set by the last draw: the box is still moving
	constexpr float kSelSeconds = 0.26f;

	FRect ToF(const IRect& r) { return { float(r.x), float(r.y), float(r.w), float(r.h) }; }

}
namespace Kit
{
	FRect SelBox(int a_page, const IRect& a_target)
	{
		const auto  now = std::chrono::steady_clock::now();
		const FRect target = ToF(a_target);
		if (g_sel.page != a_page) {
			g_sel = { a_page, target, target, now, false };
			return target;
		}
		auto current = [&]() -> FRect {
			if (!g_sel.active) return g_sel.to;
			const float t = std::chrono::duration<float>(now - g_sel.start).count() / kSelSeconds;
			if (t >= 1.0f) {
				g_sel.active = false;
				return g_sel.to;
			}
			const float e = SpringBouncy(t);
			const auto& a = g_sel.from;
			const auto& b = g_sel.to;
			return { a.x + (b.x - a.x) * e, a.y + (b.y - a.y) * e, a.w + (b.w - a.w) * e, a.h + (b.h - a.h) * e };
		};
		const FRect cur = current();
		if (target.x != g_sel.to.x || target.y != g_sel.to.y || target.w != g_sel.to.w || target.h != g_sel.to.h) {
			g_sel.from = cur;
			g_sel.to = target;
			g_sel.start = now;
			g_sel.active = true;
		}
		g_selMoving = g_selMoving || g_sel.active;
		return cur;
	}

	void KeepDrawing() { g_selMoving = true; }
	void SelReset() { g_sel.page = -1; }

	// the box covers most of the item: draw it in the selected colours
	bool Covered(const FRect& a_box, int x, int y, int w, int h)
	{
		const float ix = std::max(0.0f, std::min(a_box.x + a_box.w, float(x + w)) - std::max(a_box.x, float(x)));
		const float iy = std::max(0.0f, std::min(a_box.y + a_box.h, float(y + h)) - std::max(a_box.y, float(y)));
		return w > 0 && h > 0 && ix * iy > 0.5f * float(w) * float(h);
	}
}
namespace
{

	// ---- smooth scrolling ----
	// List pages report their list area and the top y of every item they draw (RowMark). When the first item changes
	// between two draws of the same page, Render slides from the old frame to the new one by the distance a common item
	// moved (Compose), so a one-row step scrolls instead of jumping.
	struct Rows
	{
		int                              page = -1;
		int                              top = 0, bottom = 0;
		std::vector<std::pair<int, int>> items;  // (index, top y)
	};
	Rows g_rows;
	struct ScrollAnim
	{
		bool                                  active = false;
		int                                   top = 0, bottom = 0;
		float                                 d = 0;  // old y - new y of the same item
		std::chrono::steady_clock::time_point start{};
	};
	ScrollAnim      g_scroll;
	Canvas          g_scrollFrom;

}
namespace Kit
{
	void ListArea(int a_top, int a_bottom)
	{
		g_rows.top = a_top;
		g_rows.bottom = a_bottom;
	}
	void RowMark(int a_index, int a_y) { g_rows.items.emplace_back(a_index, a_y); }

	void Hit(int a_id, const IRect& a_rect)
	{
		if (a_rect.w > 0 && a_rect.h > 0 && g_hitsDraw.size() < 512) g_hitsDraw.push_back({ a_id, a_rect });
	}
	bool PointerClicking() { return g_clicking; }
	void PointerHandled() { g_clickHandled = g_clicking; }

	// ---- shared chrome ----
	int Pad(const Canvas& c) { return int(c.w * 0.05f); }
}
namespace
{


}
namespace Kit
{
	// one key cap of a prompt bar: keys in a framed box; controller face buttons as round buttons in their colours
	void KeyCap(Canvas& c, int a_x, int a_y, int a_w, int a_h, const char* a_key, float a_px, int a_dx, int a_dy)
	{
		const std::string_view k = a_key;
		Rgb                    col{};
		bool                   face = true;
		if (k == "A") col = { 96, 168, 56 };
		else if (k == "B") col = { 214, 62, 56 };
		else if (k == "X") col = { 56, 120, 210 };
		else if (k == "Y") col = { 230, 180, 40 };
		else face = false;
		if (face) {
			const int d = a_h, cx = a_x + a_w / 2;
			RoundRect(c, cx - d / 2, a_y, d, d, d / 2, col, col);
			TextCentered(c, cx, a_y + a_dy, a_key, a_px, { 255, 255, 255 });
			return;
		}
		Frame(c, a_x, a_y, a_w, a_h, 2, kText, 0.9f);
		Text(c, a_x + a_dx, a_y + a_dy, a_key, a_px, kText);
	}
}
namespace
{

	// status bar: time left, network + signal + battery right, thin rule below; returns the y under it
	int StatusBar(Canvas& c, const State& s)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float f = std::max(14.0f, H * 0.04f);
		const int   y = int(H * 0.018f);
		char        clock[16];
		Svc::Time::Clock(clock);
		Text(c, pad, y, clock, f, kText);
		int afterClock = pad + TextWidth(clock, f) + int(f * 0.6f);
		if (Svc::Notify::Unread() > 0) {  // unread messages: envelope + count after the clock
			const int mx = pad + TextWidth(clock, f) + int(f * 0.6f);
			char      cnt[8];
			std::snprintf(cnt, sizeof(cnt), "%d", std::min(Svc::Notify::Unread(), 99));
			afterClock = mx + int(f * 0.66f * 1.35f) + int(f * 0.25f) + TextWidth(cnt, f * 0.85f) + int(f * 0.6f);
			const int my = y + int(f * 0.2f), mh = int(f * 0.66f), mw = int(mh * 1.35f);
			Rect(c, mx, my, mw, mh, kGold);
			char n[8];
			std::snprintf(n, sizeof(n), "%d", std::min(Svc::Notify::Unread(), 99));
			Text(c, mx + mw + int(f * 0.25f), y + int(f * 0.06f), n, f * 0.85f, kGold);
		}
		int afterIcons = afterClock;
		if (const auto ms = Music::Get(); ms.playing && ms.index >= 0) {  // music playing: a note after the clock
			if (HasIcon(0xE8D6)) Icon(c, afterClock + int(f * 0.4f), y + int(f * 0.55f), 0xE8D6, f * 0.8f, kText);
			else Text(c, afterClock, y, "♪", f, kText);
			afterIcons = afterClock + int(f * 1.1f);
		}

		const int bh = int(f * 0.62f), bw = int(bh * 2.1f);
		const int bx = c.w - pad - bw - 3, by = y + int(f * 0.22f);
		const Rgb bc = Svc::Power::Percent() <= 20 ? kWarn : kText;
		Frame(c, bx, by, bw, bh, 2, kText);
		Rect(c, bx + 4, by + 4, std::max(Svc::Power::Percent() > 0 ? 2 : 0, int((bw - 8) * std::clamp(Svc::Power::Percent(), 0, 100) / 100.0f)), bh - 8, bc);
		Rect(c, bx + bw, by + bh / 4, 3, bh / 2, kText);
		const int sx = bx - int(f * 1.7f);
		const int bars = std::max(0, Svc::Signal::Bars());
		for (int i = 0; i < 4; ++i) {
			const int h = int(bh * (0.3f + 0.233f * i));
			Rect(c, sx + i * int(f * 0.3f), by + bh - h, std::max(2, int(f * 0.17f)), h, i < bars ? kText : kLine);
		}
		const char* net = Svc::Signal::Bars() < 0 ? Tr("搜索中…") : bars == 0 ? Tr("无服务") : Tr("星网");
		const int   netX = sx - TextWidth(net, f * 0.85f) - int(f * 0.45f);
		Text(c, netX, y + int(f * 0.06f), net, f * 0.85f, kDim);

		// an app's button prompts in the status bar (App::BarPrompts, e.g. the Camera: the bottom of the screen is behind
		// the hand in the photo pose), between the clock and the carrier; right-aligned, shrunk to fit
		thread_local std::vector<std::pair<const char*, const char*>> items;
		items.clear();
		if (s.page == kAppPage) AppOf(s.openedApp).BarPrompts(items);
		if (!items.empty()) {
			const bool sideways = WheelSideways(items.begin(), items.end(), [](const auto& p) { return p.first; });
			for (auto& it : items) it.first = ShownKey(it.first, sideways);
			const int left = afterIcons + int(f * 0.4f), right = netX - int(f * 0.8f);
			float     pf = f * 0.8f;
			auto      width = [&](float a_f) {
                int w = 0;
                for (const auto& [key, label] : items) {
                    w += TextWidth(key, a_f * 0.85f) + int(a_f * 0.8f) + int(a_f * 0.35f) + TextWidth(label, a_f) + int(a_f * 0.9f);
                }
                return w - int(a_f * 0.9f);
			};
			while (pf > 8.0f && width(pf) > right - left) pf *= 0.94f;
			if (right - left > 20) {
				int       x = right;
				const int boxH = int(pf * 1.4f);
				const int by = y + int(f * 0.55f) - boxH / 2;
				for (auto it = items.rbegin(); it != items.rend(); ++it) {
					x -= TextWidth(it->second, pf);
					Text(c, x, by + int(pf * 0.18f), it->second, pf, kText);
					const int kw = TextWidth(it->first, pf * 0.85f) + int(pf * 0.8f);
					x -= kw + int(pf * 0.35f);
					KeyCap(c, x, by, kw, boxH, it->first, pf * 0.85f, int(pf * 0.4f), int(pf * 0.26f));
					x -= int(pf * 0.9f);
				}
			}
		}
		const int line = y + int(f * 1.45f);
		Rect(c, pad, line, c.w - 2 * pad, 1, kLine);
		return line + 1;
	}

}
namespace Kit
{
	// page title with the stripe badge and a rule; optional right-aligned note; returns where content starts
	int Header(Canvas& c, int a_y, const char* a_title, const char* a_note)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float tf = std::max(18.0f, H * 0.062f);
		const int   y = a_y + int(H * 0.03f);
		const int   bw = std::max(3, int(H * 0.009f)), gap = std::max(2, bw / 2);
		Stripes(c, pad, y + int(tf * 0.18f), bw, int(tf * 0.95f), gap);
		Text(c, pad + 4 * (bw + gap) + int(tf * 0.35f), y, a_title, tf, kText);
		if (a_note) {
			const float nf = tf * 0.55f;
			Text(c, c.w - pad - TextWidth(a_note, nf), y + int(tf * 0.42f), a_note, nf, kDim);
		}
		const int line = y + int(tf * 1.45f);
		Rect(c, pad, line, c.w - 2 * pad, 1, kLine);
		return line + int(H * 0.025f);
	}
}
namespace
{


	// button prompts along the bottom, right-aligned like the game's ([Enter] Select); returns the bar's top y
	// a_top < 0: bar along the bottom, returns its top y; a_top >= 0: bar starting at a_top (rule below it), returns
	// the y under it
	std::atomic_bool g_padPrompts{ false };    // last navigation came from the controller
	std::atomic_bool g_mousePrompts{ false };  // the mouse is in use (Ui::SetMousePrompts): prompts name its buttons

	// remapped keyboard navigation keys (Ui::SetNavKeyLabels): up, down, left, right, enter, back; "" = default
	std::array<std::string, 6>         g_navLabels;
	std::atomic_bool                   g_navRemapped{ false };
	std::mutex                         g_promptLock;
	std::map<std::string, std::string> g_promptCache;  // prompt key text -> as shown with the remapped keys

	// "↑↓←→", "←→", "↓" ... with each arrow replaced by its key ("W/S/A/D"); other text unchanged
	const char* RemapArrows(const char* a_key)
	{
		static constexpr std::string_view kArrows[4] = { "↑", "↓", "←", "→" };
		std::lock_guard lk(g_promptLock);
		const auto      it = g_promptCache.find(a_key);
		if (it != g_promptCache.end()) return it->second.c_str();
		std::string_view in = a_key;
		std::string      out;
		bool             any = false;
		while (!in.empty()) {
			int arrow = -1;
			for (int i = 0; i < 4; ++i) {
				if (in.substr(0, kArrows[i].size()) == kArrows[i]) arrow = i;
			}
			if (arrow < 0) {
				out += in.front();
				in.remove_prefix(1);
				continue;
			}
			if (any) out += '/';
			out += g_navLabels[arrow].empty() ? std::string(kArrows[arrow]) : g_navLabels[arrow];
			any = true;
			in.remove_prefix(kArrows[arrow].size());
		}
		return g_promptCache.emplace(a_key, std::move(out)).first->second.c_str();
	}

	// key label as shown: the controller's button when the pad is in use, a remapped key's name otherwise
}
namespace Kit
{
	const char* PromptKey(const char* a_key)
	{
		const std::string_view k = a_key;
		const bool             enter = k == "Enter";
		const bool             back = k == Tr("退格") || k == "退格";
		if (g_padPrompts.load()) {
			if (enter) return "A";
			if (back) return "B";
			return a_key;  // arrows stay (D-pad)
		}
		if (!g_navRemapped.load()) return a_key;
		if (enter) return g_navLabels[4].empty() ? a_key : g_navLabels[4].c_str();
		if (back) return g_navLabels[5].empty() ? a_key : g_navLabels[5].c_str();
		return RemapArrows(a_key);
	}

	// a prompt key as shown now; with the mouse in use: Enter = left button, Back = right button, the arrows the wheel
	// stands for (a_sideways: ←→, else ↑↓; not on the home screen, where it turns the pages) = the wheel
	const char* ShownKey(const char* a_key, bool a_sideways)
	{
		if (!g_mousePrompts.load() || g_padPrompts.load()) return PromptKey(a_key);
		const std::string_view k = a_key;
		if (k == "Enter") return Tr("左键");
		if (k == Tr("退格") || k == "退格") return Tr("右键");
		if (g_rows.page != kHome && k == (a_sideways ? "←→" : "↑↓")) return Tr("滚轮");
		return PromptKey(a_key);
	}

	int Prompts(Canvas& c, std::initializer_list<Prompt> a_list, int a_top)
	{
		std::vector<Prompt> a_items(a_list);
		std::vector<int>    hits(a_items.size(), 0);  // the cursor can click Enter and Back
		const bool          sideways = WheelSideways(a_items.begin(), a_items.end(), [](const Prompt& p) { return p.key; });
		for (std::size_t i = 0; i < a_items.size(); ++i) {
			const std::string_view k = a_items[i].key;
			hits[i] = k == "Enter" ? kHitEnter : (k == "退格" || k == Tr("退格")) ? kHitBack : 0;
			a_items[i].key = ShownKey(a_items[i].key, sideways);
		}
		const float H = float(c.h);
		const int   pad = Pad(c);
		float       f = std::max(12.0f, H * 0.034f);
		// longer (English) labels: shrink the whole bar until it fits between the margins
		auto width = [&](float a_f) {
			int w = 0;
			for (const auto& p : a_items) {
				w += TextWidth(p.label, a_f) + TextWidth(p.key, a_f * 0.85f) + int(a_f * 0.8f) + int(a_f * 0.4f) + int(a_f * 1.1f);
			}
			return w - int(a_f * 1.1f);
		};
		while (f > 8.0f && width(f) > c.w - 2 * pad) f *= 0.94f;
		const int   barH = int(H * 0.08f);
		const bool  atTop = a_top >= 0;
		const int   lift = int(H * 0.015f);  // bottom bar sits slightly above the screen edge
		const int   top = atTop ? a_top : c.h - barH - lift;
		Rect(c, pad, atTop ? top + barH - 1 : top, c.w - 2 * pad, 1, kLine);
		const int boxH = int(f * 1.45f);
		const int by = top + (barH - boxH) / 2;
		int       x = c.w - pad;
		for (auto it = std::rbegin(a_items); it != std::rend(a_items); ++it) {
			const int lw = TextWidth(it->label, f);
			x -= lw;
			Text(c, x, by + int(f * 0.2f), it->label, f, kText);
			const int kw = TextWidth(it->key, f * 0.85f) + int(f * 0.8f);
			x -= kw + int(f * 0.4f);
			KeyCap(c, x, by, kw, boxH, it->key, f * 0.85f, int(f * 0.4f), int(f * 0.28f));
			if (const int id = hits[std::size_t(std::rend(a_items) - it - 1)]) Hit(id, { x, by, kw + int(f * 0.4f) + lw, boxH });
			x -= int(f * 1.1f);
		}
		return atTop ? top + barH : top;
	}
}
namespace
{

	// the widgets picked in Settings (Svc::Settings::Values::widgets), apps that offer a card; OS lock held
	std::vector<OS::App*> HomeWidgets()
	{
		std::vector<OS::App*> out;
		const std::string&    list = Svc::Settings::Get().widgets;
		std::size_t           at = 0;
		while (at <= list.size() && int(out.size()) < Svc::Settings::kMaxWidgets) {
			const auto comma = list.find(',', at);
			const auto id = list.substr(at, comma == std::string::npos ? std::string::npos : comma - at);
			if (OS::App* a = id.empty() ? nullptr : OS::Find(id.c_str()); a && a->HasCard() && std::find(out.begin(), out.end(), a) == out.end())
				out.push_back(a);
			if (comma == std::string::npos) break;
			at = comma + 1;
		}
		return out;
	}

	// The home pages: rows of cols tiles. The widget cards (two tile columns wide, one tile row high) take the top
	// rows of the first page, so it holds fewer tiles. Screen rows count from the top of the grid, cards included.
	struct HomeGrid
	{
		int n = 0, cols = 4, rows = 4;  // tiles, tile columns, rows of a page
		int nW = 0, wCols = 2, wRows = 0;  // cards, cards in a row, rows they take
		int Cap0() const { return cols * (rows - wRows); }
		int Cap() const { return cols * rows; }
		int Pages() const { return n <= Cap0() ? 1 : 1 + (n - Cap0() + Cap() - 1) / Cap(); }
		int PageOf(int i) const { return i < Cap0() ? 0 : 1 + (i - Cap0()) / Cap(); }
		int Start(int p) const { return p == 0 ? 0 : Cap0() + (p - 1) * Cap(); }
		int Top(int p) const { return p == 0 ? wRows : 0; }  // screen rows above the page's tiles
		int Count(int p) const { return std::clamp(n - Start(p), 0, p == 0 ? Cap0() : Cap()); }
	};

	HomeGrid MakeGrid(int a_widgets)
	{
		HomeGrid g;
		g.n = std::min(int(OS::Apps().size()), kMaxTiles);
		g.cols = g_homeCols;
		g.rows = g_homeRows;
		g.wCols = std::max(1, g.cols / 2);
		g.wRows = a_widgets > 0 ? std::min(g.rows - 1, (a_widgets + g.wCols - 1) / g.wCols) : 0;
		g.nW = std::min(a_widgets, g.wRows * g.wCols);
		return g;
	}

	// what the screen shows changes with this: the app's Seq, on the home screen the widget apps' (OS lock held)
	unsigned ShownSeq(const State& s)
	{
		if (s.page == kAppPage) return AppOf(s.openedApp).Seq();
		unsigned seq = 0, k = 1;
		for (const auto* a : HomeWidgets()) seq += a->Seq() * (k += 2);
		return seq;
	}

	void DrawHome(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   bottom = Prompts(c, { { "←→", Tr("选择") }, { "Enter", Tr("打开") } });

		// big clock, date, stripe badge
		char clock[16];
		Svc::Time::Clock(clock);
		const int   nApps = std::min(int(OS::Apps().size()), kMaxTiles);
		const float clockF = std::min(H * 0.13f, W * 0.24f);
		const int   cy = a_y + int(H * 0.02f);
		Text(c, pad, cy, clock, clockF, kText);
		const int bw = std::max(4, int(H * 0.014f)), gap = std::max(2, bw / 2);
		Stripes(c, c.w - pad - 4 * bw - 3 * gap, cy + int(clockF * 0.28f), bw, int(clockF * 0.72f), gap);
		char date[64];
		std::snprintf(date, sizeof(date), "%s", Lang::Date(Svc::Time::Get().year, Svc::Time::Get().month, Svc::Time::Get().day).c_str());
		const float dateF = std::max(13.0f, H * 0.042f);
		const int   dy = cy + int(clockF * 1.08f);
		Text(c, pad, dy, date, dateF, kDim);
		// an external app's line (StarPhoneAPI SetWidget) after the date, shrunk to what is left
		if (const auto widget = Ui::ExtWidget(); !widget.empty()) {
			const int wx = pad + TextWidth(date, dateF) + int(dateF * 0.8f);
			const int free = c.w - pad - wx - 4 * bw - 3 * gap - int(dateF * 0.5f);
			if (free > int(dateF * 3)) Text(c, wx, dy, Fit(widget, dateF * 0.9f, free).c_str(), dateF * 0.9f, kStripe[3]);
		}
		const int rule = dy + int(dateF * 1.6f);
		Rect(c, pad, rule, c.w - 2 * pad, 1, kLine);

		// app tiles, sharp corners; the selection is filled white with dark content. Pages of 4 x 4 (portrait) or
		// 8 x 2 (landscape) tiles, six pages at most, the widget cards on top of the first: the page of the selection is
		// shown, dots under the grid tell the pages
		const bool  landscape = W > H * 1.3f;
		const int   cols = landscape ? 8 : 4;
		const int   rows = landscape ? 2 : 4;
		g_homeCols = cols;  // Input moves by this grid
		g_homeRows = rows;
		const auto     widgets = HomeWidgets();
		const HomeGrid grid = MakeGrid(int(widgets.size()));
		const int      pages = grid.Pages();
		const int      pageNo = s.widgetSel >= 0 && grid.nW > 0 ? 0 : std::clamp(grid.PageOf(std::clamp(s.homeSel, 0, nApps - 1)), 0, pages - 1);
		const int      first = grid.Start(pageNo), last = first + grid.Count(pageNo);
		const int      top = grid.Top(pageNo);
		const int   dotsH = pages > 1 ? int(H * 0.035f) : 0;
		const float labelF = std::max(11.0f, H * 0.034f);
		const int   labelH = int(labelF * 1.7f);
		const int   gapX = int(W * 0.025f), gapY = int(H * 0.02f);
		const int   gridTop = rule + int(H * 0.03f);
		const int   byWidth = (c.w - 2 * pad - (cols - 1) * gapX) / cols;
		const int   byHeight = (bottom - dotsH - gridTop - int(H * 0.02f) - rows * labelH - (rows - 1) * gapY) / rows;
		const int   tile = std::max(16, std::min(byWidth, byHeight));
		// columns spread over the width, so labels have room when the tiles are height-limited
		const int   pitch = (c.w - 2 * pad + gapX) / cols;
		const int   gx = pad + (pitch - gapX - tile) / 2;
		const int   rowStep = tile + labelH + gapY;
		// widget cards: two columns wide, a tile and its label high
		const int nCards = pageNo == 0 ? grid.nW : 0;
		for (int w = 0; w < nCards; ++w) {
			const int x = pad + (w % grid.wCols) * 2 * pitch, y = gridTop + (w / grid.wCols) * rowStep;
			g_cards[w] = { x, y, 2 * pitch - gapX, tile + labelH - int(labelF * 0.2f) };
			Hit(kHitCard + w, g_cards[w]);
			Rect(c, x, y, g_cards[w].w, g_cards[w].h, kPanel, 0.9f);
			Frame(c, x, y, g_cards[w].w, g_cards[w].h, 1, kLine);
		}
		// tiles first, then the (moving) selection box over them, then icons and labels
		for (int i = first; i < last; ++i) {
			const int col = (i - first) % cols, row = top + (i - first) / cols;
			const int x = gx + col * pitch;
			const int y = gridTop + row * rowStep;
			g_tiles[i] = { x, y, tile, tile };
			Hit(kHitTile + i, { x, y, tile, tile + labelH });
			Rect(c, x, y, tile, tile, kPanel, 0.9f);
			Frame(c, x, y, tile, tile, 1, kLine);
		}
		const bool  onCard = s.widgetSel >= 0 && s.widgetSel < nCards;
		const FRect box = SelBox(kHome, onCard ? g_cards[s.widgetSel] : g_tiles[std::clamp(s.homeSel, 0, nApps - 1)]);
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		// page dots
		if (pages > 1) {
			const float r = std::max(2.0f, H * 0.0055f), gap = r * 3.2f;
			const float cx0 = W / 2.0f - gap * float(pages - 1) / 2.0f, cy = float(bottom) - float(dotsH) * 0.55f;
			for (int p = 0; p < pages; ++p) {
				Disc(c, cx0 + gap * float(p), cy, r, p == pageNo ? kText : kLine);
				Hit(kHitPage + p, { int(cx0 + gap * (float(p) - 0.5f)), bottom - dotsH, std::max(1, int(gap)), dotsH });
			}
		}
		// card contents: icon and title, the main line, a dim line, the bar
		for (int w = 0; w < nCards; ++w) {
			const OS::App& a = *widgets[std::size_t(w)];
			const IRect&   r = g_cards[w];
			const bool     sel = Covered(box, r.x, r.y, r.w, r.h);
			OS::Card       card;
			const bool     have = a.GetCard(card);
			const int      ip = std::max(4, int(r.h * 0.09f));
			const float    tf = std::max(9.0f, r.h * 0.17f), mf = std::max(11.0f, r.h * 0.25f), sf = std::max(9.0f, r.h * 0.17f);
			const int      inner = r.w - 2 * ip;
			const int      icon = card.icon ? card.icon : a.info.icon;
			int            tx = r.x + ip;
			if (icon && HasIcon(icon)) {
				Icon(c, tx + int(tf * 0.55f), r.y + ip + int(tf * 0.62f), icon, tf * 1.15f, sel ? kSelText : kStripe[3]);
				tx += int(tf * 1.5f);
			}
			const std::string title = !card.title.empty() ? card.title : std::string(a.Label() ? a.Label() : Tr(a.info.nameZh));
			Text(c, tx, r.y + ip, Fit(title, tf, r.x + r.w - ip - tx).c_str(), tf, sel ? kSelText : kDim);
			int y = r.y + ip + int(tf * 1.45f);
			const std::string main = have ? card.text : std::string(Tr("读取中…"));
			Text(c, r.x + ip, y, Fit(main, mf, inner).c_str(), mf, sel ? kSelText : kText);
			y += int(mf * 1.3f);
			if (!card.sub.empty() && y + int(sf) < r.y + r.h - ip / 2) Text(c, r.x + ip, y, Fit(card.sub, sf, inner).c_str(), sf, sel ? kSelText : kDim);
			if (card.bar >= 0.0f) {
				const int bh = std::max(2, int(r.h * 0.035f)), by = r.y + r.h - ip / 2 - bh;
				Rect(c, r.x + ip, by, inner, bh, sel ? kSelText : kLine, 0.35f);
				Rect(c, r.x + ip, by, int(float(inner) * std::clamp(card.bar, 0.0f, 1.0f)), bh, sel ? kSelText : kText);
			}
		}
		for (int i = first; i < last; ++i) {
			const OS::App& a = AppOf(i);
			const char*    label = a.Label() ? a.Label() : Tr(a.info.nameZh);
			const int   x = g_tiles[i].x, y = g_tiles[i].y;
			const bool  sel = Covered(box, x, y, tile, tile);
			const Rgb   fg = sel ? kSelText : kText;
			if (a.info.icon && HasIcon(a.info.icon)) {
				Icon(c, x + tile / 2, y + tile / 2, a.info.icon, tile * 0.58f, fg);  // big glyph, same tile
			} else {
				TextCentered(c, x + tile / 2, y + tile / 2 - int(tile * 0.32f), a.info.glyph, tile * 0.56f, fg);  // same size as the icons
			}
			// shrink a label that is wider than its column (English names)
			float lf = labelF;
			while (lf > 8.0f && TextWidth(label, lf) > pitch - std::max(4, gapX / 2)) lf *= 0.94f;
			TextCentered(c, x + tile / 2, y + tile + int(labelF * 0.3f) + int((labelF - lf) * 0.5f), label, lf, sel ? kText : kDim);
			// unread messages, an external app's own number
			const int badge = a.Badge();
			if (badge > 0) {
				char n[8];
				std::snprintf(n, sizeof(n), "%d", std::min(badge, 99));
				const float bf = std::max(10.0f, tile * 0.22f);
				const int   bw = std::max(int(bf * 1.3f), TextWidth(n, bf) + int(bf * 0.6f)), bh = int(bf * 1.3f);
				// on the tile's corner, out of the (bigger) icon's way
				const int off = int(bf * 0.5f);
				Rect(c, x + tile - bw + off, y - off, bw, bh, kWarn);
				TextCentered(c, x + tile - bw / 2 + off, y - off + int(bf * 0.1f), n, bf, kText);
			}
		}
	}

}
namespace Kit
{
	// first wrapped line, with "…" when the text is longer
	std::string Fit(const std::string& a_text, float a_px, int a_maxW)
	{
		// the whole text when it fits: room for "…" is kept only when something is cut
		if (a_text.find('\n') == std::string::npos && TextWidth(a_text.c_str(), a_px) <= a_maxW) return a_text;
		const auto lines = Wrap(a_text, a_px, a_maxW - TextWidth("…", a_px));
		if (lines.empty()) return {};
		return lines.size() > 1 ? lines[0] + "…" : lines[0];
	}
}
namespace
{

	// one quest: name, tracking, every displayed objective (open box = in progress, check = done, cross = failed)
	// label / value rows with optional bars and section headers (Character, Ship, Star map)

	// new-message banner under the status bar (any page)
	void DrawBanner(Canvas& c, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const float f = std::max(12.0f, H * 0.036f);
		const int   inner = int(W * 0.03f);
		const int   y = a_y + int(H * 0.01f), h = int(f * 3.1f);
		Rect(c, pad, y, c.w - 2 * pad, h, kBgTop, 0.96f);
		Frame(c, pad, y, c.w - 2 * pad, h, 1, kLine);
		Rect(c, pad, y, 4, h, kStripe[1]);
		Text(c, pad + inner, y + int(f * 0.25f), Fit(Svc::Notify::LastBanner().title, f * 0.82f, c.w - 2 * pad - 2 * inner).c_str(), f * 0.82f, kStripe[1]);
		Text(c, pad + inner, y + int(f * 1.45f), Fit(Svc::Notify::LastBanner().text, f, c.w - 2 * pad - 2 * inner).c_str(), f, kText);
	}
}
namespace Kit
{
	void ScrollBar(Canvas& c, int a_top, int a_view, int a_content, int a_offset)
	{
		if (a_content <= a_view || a_view <= 0) return;
		const int pad = Pad(c);
		const int w = std::max(3, pad / 5);
		const int x = c.w - pad / 2 - w / 2;
		const int th = std::max(int(c.h * 0.05f), a_view * a_view / a_content);
		const int ty = a_top + int(float(a_view - th) * float(std::clamp(a_offset, 0, a_content - a_view)) / float(a_content - a_view));
		RoundRect(c, x, a_top, w, a_view, w / 2, kPanel, kPanel, 0.9f);
		RoundRect(c, x, ty, w, th, w / 2, kText, kText, 0.95f);
	}
}
namespace
{

	// the page under the status bar (a full-screen app: the whole screen)
	void DrawPage(Canvas& c, const State& s)
	{
		g_rows.page = s.page;
		g_rows.items.clear();
		g_rows.top = g_rows.bottom = 0;
		g_hitsDraw.clear();
		g_wheelDraw = 0;
		if (s.page == kHome) {
			g_statusBottom = StatusBar(c, s);
			DrawHome(c, s, g_statusBottom);
			g_hitsSys = g_hitsDraw.size();
			g_hits.swap(g_hitsDraw);
			g_wheelAxis = 0;
			return;
		}
		OS::App& app = AppOf(s.openedApp);
		g_statusBottom = app.FullScreen() ? 0 : StatusBar(c, s);  // full screen: e.g. Charge with an empty battery
		app.Draw(c, g_statusBottom);
		g_wheelAxis = g_wheelDraw == 2 ? 1 : 0;  // the page's prompts name only ←→: the wheel turns sideways
		g_hitsSys = g_hitsDraw.size();
		SysUi::Draw(c);  // the keyboard or a dialog over the page
		g_hits.swap(g_hitsDraw);
		// the banner is a separate layer (see Compose / Render) so it can slide
	}

	// g_inner (the current page, drawn) -> g_shown, through the running transition; sets g_fade
	void Compose(std::chrono::steady_clock::time_point a_now)
	{
		const int iw = g_inner.w, ih = g_inner.h;
		if (g_shown.w != iw || g_shown.h != ih) {
			g_shown.Resize(iw, ih);
		}
		g_fade = 1.0f;
		auto& A = g_anim;
		const float t = std::chrono::duration<float>(a_now - A.start).count() / A.seconds;
		if (A.kind == Anim::kNone || t >= 1.0f || (A.kind != Anim::kWake && (g_from.w != iw || g_from.h != ih))) {
			A.kind = Anim::kNone;
			g_shown.px = g_inner.px;
			// list scroll: the new frame slides in from where the old one was; rows the new frame leaves uncovered
			// come from the old frame, moving with it
			auto& S = g_scroll;
			if (S.active) {
				const float st = std::chrono::duration<float>(a_now - S.start).count() / kScrollSeconds;
				if (st >= 1.0f || g_scrollFrom.w != iw || g_scrollFrom.h != ih) {
					S.active = false;
					return;
				}
				const int sh = int(std::lround(S.d * (1.0f - Spring(st))));  // new frame offset
				const int d = int(std::lround(S.d));
				for (int y = std::max(0, S.top); y < std::min(ih, S.bottom); ++y) {
					const int   ny = y - sh, oy = y - sh + d;
					const auto* src = (ny >= S.top && ny < S.bottom) ? &g_inner.px[std::size_t(ny) * iw * 4] :
					                  (oy >= S.top && oy < S.bottom) ? &g_scrollFrom.px[std::size_t(oy) * iw * 4] :
					                                                   nullptr;
					if (src) std::memcpy(&g_shown.px[std::size_t(y) * iw * 4], src, std::size_t(iw) * 4);
				}
			}
			return;
		}
		const int top = std::clamp(g_statusBottom, 0, ih);  // the status bar stays put
		std::memcpy(g_shown.px.data(), g_inner.px.data(), std::size_t(top) * iw * 4);
		const float W = float(iw), CH = float(ih - top);
		const float e = Spring(t);
		switch (A.kind) {
		case Anim::kLaunch:
		case Anim::kClose: {
			const bool    launch = A.kind == Anim::kLaunch;
			const float   p = launch ? e : 1.0f - e;  // 0 = tile, 1 = full page
			const Canvas& fg = launch ? g_inner : g_from;
			const Canvas& bg = launch ? g_from : g_inner;
			IRect         T = g_tiles[std::clamp(A.tile, 0, int(std::size(g_tiles)) - 1)];
			if (T.w <= 0) {
				T = { iw / 2 - iw / 10, top + int(CH / 2) - iw / 10, iw / 5, iw / 5 };
			}
			const float cx = T.x + T.w / 2.0f, cy = T.y + T.h / 2.0f;
			// home behind: zooms towards the tile and dims as the page grows
			const float s = 1.0f + 0.1f * p;
			BlitScaled(g_shown, bg, top, ih, cx - cx * s, cy + (top - cy) * s, W * s, CH * s, top, ih, 1.0f, 0.5f * p, false);
			// the page: from the tile rectangle to the content area, fading in over the first third
			const float rx = T.x * (1 - p), ry = T.y + (top - T.y) * p;
			const float rw = T.w + (W - T.w) * p, rh = T.h + (CH - T.h) * p;
			BlitScaled(g_shown, fg, top, ih, rx, ry, rw, rh, top, ih, std::clamp(p / 0.3f, 0.0f, 1.0f), 0.0f, true);
			break;
		}
		case Anim::kPush:
		case Anim::kPop: {
			const bool    push = A.kind == Anim::kPush;
			const float   p = push ? e : 1.0f - e;  // 0 = shallow page shown, 1 = deep page shown
			const Canvas& deep = push ? g_inner : g_from;
			const Canvas& shallow = push ? g_from : g_inner;
			BlitShift(g_shown, shallow, -int(std::lround(W * 0.3f * p)), top, ih, 0.3f * p);
			const int dx = int(std::lround(W * (1.0f - p)));
			BlitShift(g_shown, deep, dx, top, ih, 0.0f);
			ShadowLeft(g_shown, dx, top, ih, std::max(4, int(W * 0.04f)), 0.45f * (1.0f - p * 0.6f));
			break;
		}
		case Anim::kWake: {
			if (t < 0) {
				g_shown.px = g_inner.px;
				g_fade = 0.0f;
				return;
			}
			const float s = 1.06f - 0.06f * e;
			const float cx = W / 2, cy = top + CH / 2;
			BlitScaled(g_shown, g_inner, top, ih, cx - cx * s, cy + (top - cy) * s, W * s, CH * s, top, ih, 1.0f, 0.0f, false);
			g_fade = Spring(std::min(1.0f, t * 1.6f));
			break;
		}
		default: break;
		}
	}

	// banner slide: 0 = hidden above, 1 = in place; < 0 = not shown
	float BannerPos(std::chrono::steady_clock::time_point a_now)
	{
		if (a_now >= Svc::Notify::LastBanner().until) return -1.0f;
		const float left = std::chrono::duration<float>(Svc::Notify::LastBanner().until - a_now).count();
		const float age = 4.0f - left;  // PushMessage shows a banner for 4 s
		if (left < kBannerOut) return Spring(left / kBannerOut);
		return SpringBouncy(age / kBannerIn);
	}
}

namespace
{
	// put app a_tile on screen now, outside a key press (empty battery, phone taken out): the open app gets OnClose,
	// the new one OnOpen at its root screen (g_lock held)
	void ShowApp(int a_tile)
	{
		OS::App* const next = &AppOf(a_tile);
		if (g_openApp != next) SysUi::Close();
		if (g_openApp && g_openApp != next) g_openApp->OnClose();
		g_state.page = kAppPage;
		g_state.openedApp = a_tile;
		if (next != g_openApp) {
			next->ResetNav();
			next->OnOpen();
		}
		g_openApp = next;
	}
}

namespace
{
	// the cursor: a touch point (a soft white disc with a ring), dark-edged so it shows on the white selection too
	// the cursor: a desktop arrow (white, black edge), its tip at (a_x, a_y) = the hot spot; 4x4 samples a pixel
	void DrawPointer(Canvas& c, float a_x, float a_y)
	{
		// the classic arrow in units of 1 / 18.5 of its height, tip at 0, 0
		static constexpr float kShape[][2] = { { 0, 0 }, { 0, 16 }, { 4, 12.4f }, { 6.8f, 18.5f }, { 9.6f, 17.3f }, { 6.9f, 11.3f }, { 12, 11.3f } };
		constexpr int          n = int(std::size(kShape));
		const float            s = std::max(14.0f, float(c.w) * 0.048f) / 18.5f;  // pixels per unit
		const float            edge = std::max(1.2f, s * 1.1f);                    // the black edge, pixels
		float                  pts[n][2];
		for (int i = 0; i < n; ++i) pts[i][0] = a_x + kShape[i][0] * s, pts[i][1] = a_y + kShape[i][1] * s;
		auto inside = [&](float x, float y) {
			bool in = false;
			for (int i = 0, j = n - 1; i < n; j = i++) {
				const float xi = pts[i][0], yi = pts[i][1], xj = pts[j][0], yj = pts[j][1];
				if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) in = !in;
			}
			return in;
		};
		auto edgeDist = [&](float x, float y) {
			float best = 1e9f;
			for (int i = 0, j = n - 1; i < n; j = i++) {
				const float ax = pts[j][0], ay = pts[j][1], bx = pts[i][0] - ax, by = pts[i][1] - ay;
				const float t = std::clamp(((x - ax) * bx + (y - ay) * by) / std::max(1e-6f, bx * bx + by * by), 0.0f, 1.0f);
				const float dx = x - (ax + bx * t), dy = y - (ay + by * t);
				best = std::min(best, dx * dx + dy * dy);
			}
			return std::sqrt(best);
		};
		const int x0 = int(std::floor(a_x - 2)), y0 = int(std::floor(a_y - 2));
		const int x1 = int(std::ceil(a_x + 12 * s + 2)), y1 = int(std::ceil(a_y + 18.5f * s + 2));
		for (int y = y0; y <= y1; ++y) {
			for (int x = x0; x <= x1; ++x) {
				int any = 0, white = 0;
				for (int sy = 0; sy < 4; ++sy) {
					for (int sx = 0; sx < 4; ++sx) {
						const float fx = float(x) + (float(sx) + 0.5f) / 4.0f, fy = float(y) + (float(sy) + 0.5f) / 4.0f;
						if (!inside(fx, fy)) continue;
						++any;
						if (edgeDist(fx, fy) > edge) ++white;
					}
				}
				if (!any) continue;
				c.Blend(x, y, { 0, 0, 0 }, float(any) / 16.0f * 0.9f);
				if (white) c.Blend(x, y, { 255, 255, 255 }, float(white) / float(any));
			}
		}
	}

	// the target under the cursor (the top one); the keyboard / dialog over an app hides the app's targets
	int HitAt(float a_x, float a_y)
	{
		const std::size_t from = SysUi::Open() ? std::min(g_hitsSys, g_hits.size()) : 0;
		for (std::size_t i = g_hits.size(); i > from; --i) {
			const auto& h = g_hits[i - 1];
			if (a_x >= h.r.x && a_x < h.r.x + h.r.w && a_y >= h.r.y && a_y < h.r.y + h.r.h) return h.id;
		}
		return kNoHit;
	}

	// the home screen shows page a_page (g_lock held): its first tile selected, the page slides in
	bool FlipHome(int a_page)
	{
		auto& st = g_state;
		if (st.page != kHome || SysUi::Open()) return false;
		const int      n = std::min(int(OS::Apps().size()), kMaxTiles);
		const HomeGrid g = MakeGrid(int(HomeWidgets().size()));
		const int      cur = st.widgetSel >= 0 ? 0 : g.PageOf(std::clamp(st.homeSel, 0, std::max(0, n - 1)));
		const int      to = std::clamp(a_page, 0, g.Pages() - 1);
		if (to == cur || g.Count(to) <= 0) return false;
		st.widgetSel = -1;
		st.homeSel = g.Start(to);
		SelReset();
		g_pending = to > cur ? Anim::kPush : Anim::kPop;
		g_animating = true;
		++g_version;
		return true;
	}

	// select the target a_id (g_lock held); false: nothing to select there
	bool PointAt(int a_id)
	{
		auto& st = g_state;
		if (a_id == kNoHit) return false;
		if (a_id == kHitEnter || a_id == kHitBack) return true;
		if (a_id >= kHitTile && a_id < kHitTile + kMaxTiles) {
			if (st.page != kHome || a_id - kHitTile >= int(OS::Apps().size())) return false;
			st.widgetSel = -1;
			st.homeSel = a_id - kHitTile;
			return true;
		}
		if (a_id >= kHitCard && a_id < kHitCard + Svc::Settings::kMaxWidgets) {
			if (st.page != kHome) return false;
			st.widgetSel = a_id - kHitCard;
			return true;
		}
		if (a_id >= kHitSysUi && a_id < kHitSysUi + 0x100000) return SysUi::Point(a_id);
		if (a_id >= kHitSystem || st.page != kAppPage || SysUi::Open()) return false;
		return AppOf(st.openedApp).OnPoint(a_id);
	}
}

namespace Ui
{
	void PointerShow(bool a_on)
	{
		std::lock_guard lk(g_lock);
		if (a_on == g_pointerOn) return;
		g_pointerOn = a_on;
		g_hover = kNoHit;
		if (a_on && (g_px < 0 || g_py < 0)) {  // the first time: the middle of the screen
			g_px = float(std::max(1, g_inner.w)) * 0.5f;
			g_py = float(std::max(1, g_inner.h)) * 0.5f;
		}
		g_pointerMoved = std::chrono::steady_clock::now();
		g_animating = true;
	}

	void PointerMove(float a_dx, float a_dy)
	{
		std::lock_guard lk(g_lock);
		if (!g_pointerOn || g_inner.w <= 0) return;
		g_px = std::clamp(g_px + a_dx, 0.0f, float(g_inner.w - 1));
		g_py = std::clamp(g_py + a_dy, 0.0f, float(g_inner.h - 1));
		g_pointerMoved = std::chrono::steady_clock::now();
		g_animating = true;
		const int id = HitAt(g_px, g_py);
		if (id == g_hover) return;
		g_hover = id;
		if (PointAt(id)) ++g_version;
	}

	bool HomeFlip(int a_dir)
	{
		std::lock_guard lk(g_lock);
		if (g_state.page != kHome) return false;
		const int      n = std::min(int(OS::Apps().size()), kMaxTiles);
		const HomeGrid g = MakeGrid(int(HomeWidgets().size()));
		const int      cur = g_state.widgetSel >= 0 ? 0 : g.PageOf(std::clamp(g_state.homeSel, 0, std::max(0, n - 1)));
		return FlipHome(cur + a_dir);
	}

	bool Wheel(int a_notches)
	{
		std::lock_guard lk(g_lock);
		auto&           st = g_state;
		if (st.page != kAppPage || SysUi::Open()) return false;
		if (!AppOf(st.openedApp).OnWheel(a_notches)) return false;
		g_rehover = g_pointerOn;
		g_animating = true;
		++g_version;
		return true;
	}

	int PointerHover()
	{
		std::lock_guard lk(g_lock);
		return g_hover;
	}

	bool PointerClick(Key* a_key)
	{
		std::lock_guard lk(g_lock);
		if (!g_pointerOn) return false;
		const int id = HitAt(g_px, g_py);
		g_hover = id;
		if (id >= kHitPage && id < kHitPage + 16) {  // a page dot: that page (nothing to send)
			FlipHome(id - kHitPage);
			return false;
		}
		if (id == kNoHit) {
			// a page that names no targets of its own (only prompts): a click anywhere is Enter
			const bool any = std::any_of(g_hits.begin(), g_hits.end(), [](const HitBox& h) { return h.id < kHitSystem || h.id >= kHitTile; });
			if (any || g_state.page != kAppPage) return false;
			*a_key = Key::kEnter;
			return true;
		}
		g_clicking = true;
		g_clickHandled = false;
		const bool pointed = PointAt(id);
		g_clicking = false;
		if (!pointed && !g_clickHandled) return false;
		++g_version;
		if (g_clickHandled) return false;  // the app did the click itself (a tab)
		*a_key = id == kHitBack ? Key::kBack : Key::kEnter;
		return true;
	}

	void SetMousePrompts(bool a_on)
	{
		if (g_mousePrompts.exchange(a_on) != a_on) {
			std::lock_guard lk(g_lock);
			++g_version;  // redraw the prompt bar
		}
	}

	bool WheelSideways() { return g_wheelAxis.load() == 1; }

	bool Init(LogFn a_log)
	{
		g_log = a_log;
		OS::SetLog(a_log);
		g_fontOk = LoadFont();
		Apps::RegisterAll();
		Apps::InstallHidden();
		for (std::size_t i = 0; i < OS::Apps().size(); ++i) {
			if (OS::Apps()[i] == OS::Find("charge")) g_charge = int(i);
		}
		return g_fontOk;
	}

	void SetGameTime(std::uint32_t a_year, std::uint32_t a_month, std::uint32_t a_day, float a_hour)
	{
		std::lock_guard lk(g_lock);
		Svc::Time::Set(a_year, a_month, a_day, a_hour);
	}

	void SetOrientation(int a_rotateDeg, bool a_mirror, float a_aspect)
	{
		std::lock_guard lk(g_lock);
		g_state.rotate = ((a_rotateDeg % 360) + 360) % 360 / 90 * 90;
		g_state.mirror = a_mirror;
		g_state.aspect = std::clamp(a_aspect, 0.2f, 5.0f);
	}

	void Input(Key a_key, Feedback* a_feedback)
	{
		if (a_feedback) *a_feedback = Feedback::kNone;
		std::lock_guard lk(g_lock);
		auto&           st = g_state;
		const int       before = st.page;
		const int       n = std::min(int(OS::Apps().size()), kMaxTiles);
		const int       cols = g_homeCols;  // as last drawn (8 in landscape)
		bool            launched = false;   // an app opened from the home screen by this key
		g_navDir = 0;
		if (Svc::Power::Percent() <= 0 && !(st.page == kAppPage && st.openedApp == g_charge)) ShowApp(g_charge);  // empty: only Charge
		if (a_key == Key::kBackHold) {  // back to the open app's first page: open it again from the home screen
			if (st.page == kHome || (AppOf(st.openedApp).Depth() == 1 && !SysUi::Open())) return;
			st.homeSel = st.openedApp;
			st.widgetSel = -1;
			st.page = kHome;
			a_key = Key::kEnter;
		}
		if (st.page == kHome) {
			// Left / Right along a screen row; past its end the same row of the next page (none after the last),
			// before its start the previous page's. Up / Down stay on the page; on the first page Up from the top
			// tiles goes to the widget cards.
			const auto     widgets = HomeWidgets();
			const HomeGrid g = MakeGrid(int(widgets.size()));
			const int      pages = g.Pages();
			if (st.widgetSel >= g.nW) st.widgetSel = g.nW - 1;
			st.homeSel = std::clamp(st.homeSel, 0, std::max(0, n - 1));
			const bool onCard = st.widgetSel >= 0;
			const int  pageBefore = onCard ? 0 : g.PageOf(st.homeSel);
			const int  in = st.homeSel - g.Start(pageBefore);
			const int  row = onCard ? st.widgetSel / g.wCols : g.Top(pageBefore) + in / cols;  // screen row
			const int  wc = onCard ? st.widgetSel % g.wCols : 0;
			const int  col = in % cols;
			// the first (a_last: last) item of screen row a_row on page a_page
			auto place = [&](int a_page, int a_row, bool a_last) {
				if (a_page == 0 && a_row < g.wRows && a_row * g.wCols < g.nW) {
					const int first = a_row * g.wCols, lastW = std::min(g.nW, first + g.wCols) - 1;
					st.widgetSel = a_last ? lastW : first;
					return;
				}
				const int count = g.Count(a_page);
				if (count <= 0) return;
				const int used = (count + cols - 1) / cols;
				const int r = std::clamp(a_row - g.Top(a_page), 0, used - 1);
				st.widgetSel = -1;
				st.homeSel = g.Start(a_page) + r * cols + (a_last ? std::min(cols - 1, count - 1 - r * cols) : 0);
			};
			switch (a_key) {
			case Key::kLeft:
				if (onCard && wc > 0) --st.widgetSel;
				else if (!onCard && col > 0) --st.homeSel;
				else if (pageBefore > 0) place(pageBefore - 1, row, true);  // the first page: no wrap to the last
				break;
			case Key::kRight:
				if (onCard && wc < g.wCols - 1 && st.widgetSel + 1 < g.nW) ++st.widgetSel;
				else if (!onCard && col < cols - 1 && in + 1 < g.Count(pageBefore)) ++st.homeSel;
				else if (pageBefore + 1 < pages) place(pageBefore + 1, row, false);  // the last page: Right stays
				break;
			case Key::kUp:
				if (onCard) {
					if (st.widgetSel >= g.wCols) st.widgetSel -= g.wCols;
				} else if (in >= cols) {
					st.homeSel -= cols;
				} else if (pageBefore == 0 && g.nW > 0) {
					const int r = g.wRows - 1;
					st.widgetSel = std::min(g.nW - 1, r * g.wCols + std::min(g.wCols - 1, col / 2));
				}
				break;
			case Key::kDown:
				if (onCard) {
					if (st.widgetSel + g.wCols < g.nW) st.widgetSel += g.wCols;
					else if (row + 1 < g.wRows) st.widgetSel = g.nW - 1;  // a short last row of cards
					else if (g.Count(0) > 0) st.widgetSel = -1, st.homeSel = std::min(g.Count(0) - 1, wc * 2);
				} else if (in + cols < g.Count(pageBefore)) {
					st.homeSel += cols;
				} else if ((g.Count(pageBefore) - 1) / cols > in / cols) {
					st.homeSel = g.Start(pageBefore) + g.Count(pageBefore) - 1;  // short last row
				}
				break;
			case Key::kEnter:
				if (onCard) {
					// the card's app; the launch zooms from the card
					const auto apps = OS::Apps();
					const auto it = std::find(apps.begin(), apps.end(), widgets[std::size_t(st.widgetSel)]);
					if (it == apps.end()) return;
					st.openedApp = int(it - apps.begin());
					if (st.openedApp < kMaxTiles) g_tiles[st.openedApp] = g_cards[st.widgetSel];
					g_fromCard = true;
				} else {
					st.openedApp = std::clamp(st.homeSel, 0, n - 1);
				}
				st.page = kAppPage;
				launched = true;
				break;
			default: return;
			}
			const int pageAfter = st.widgetSel >= 0 ? 0 : g.PageOf(st.homeSel);
			if (st.page == kHome && pageAfter != pageBefore) {  // another home page slides in
				SelReset();
				g_pending = pageAfter > pageBefore ? Anim::kPush : Anim::kPop;
			}
		} else if (SysUi::Open()) {  // the keyboard or a dialog over the app takes every key
			if (!SysUi::Key(a_key)) return;
		} else if (OS::App& app = AppOf(st.openedApp); !app.OnKey(a_key)) {
			if (a_key != Key::kBack) return;
			if (app.Depth() > 1) app.Pop();  // Back: the previous screen, the home screen from the root
			else st.page = kHome;
		}
		if (a_feedback) {
			*a_feedback = st.page != before ? (st.page == kAppPage ? Feedback::kOpen : Feedback::kBack) :
			              g_navDir != 0        ? (g_navDir > 0 ? Feedback::kOpen : Feedback::kBack) :
			              a_key == Key::kEnter ? Feedback::kAction :
			              a_key == Key::kBack  ? Feedback::kBack :
			                                     Feedback::kMove;
		}
		if (st.page != before) {
			g_pending = st.page == kAppPage ? Anim::kLaunch : Anim::kClose;
			g_pendingTile = st.openedApp;
			g_animating = true;  // raise the screen writer's frame rate before the next Render
		}
		// app lifecycle: OnClose for the app that left the screen, OnOpen for the one launched (again, after Back held)
		if (OS::App* const shown = st.page == kAppPage ? &AppOf(st.openedApp) : nullptr; shown != g_openApp || launched) {
			SysUi::Close();
			if (g_openApp) g_openApp->OnClose();
			if (shown) {
				shown->ResetNav();
				shown->OnOpen();
				if (g_fromCard) {
					const auto pending = g_pending;  // the launch zoom, not the app's own page slide
					shown->OnCardOpen();
					g_pending = pending;
				}
			}
			g_openApp = shown;
		}
		g_fromCard = false;
		++g_version;
	}

	void OnOpen()
	{
		std::lock_guard lk(g_lock);
		SysUi::Close();
		if (g_openApp) {  // still open from before the phone was put away (OS::Pump closes it as the phone goes)
			g_openApp->OnClose();
			g_openApp = nullptr;
		}
		g_state.page = kHome;
		if (Svc::Power::Percent() <= 0) ShowApp(g_charge);  // empty: only the Charge app
		Svc::Signal::Reset();  // measured again by the game thread (the player may have moved since)
		g_anim.kind = Anim::kNone;
		g_pending = Anim::kWake;
		g_animating = true;
		++g_version;
	}

	bool Animating() { return g_animating.load(); }

	bool AtHome()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kHome;
	}

	void SetNavKeyLabels(const std::array<std::string, 6>& a_labels)
	{
		{
			std::lock_guard lk(g_promptLock);
			g_navLabels = a_labels;
			g_promptCache.clear();
		}
		g_navRemapped = std::any_of(a_labels.begin(), a_labels.end(), [](const std::string& s) { return !s.empty(); });
	}

	void SetPadPrompts(bool a_pad)
	{
		if (g_padPrompts.exchange(a_pad) != a_pad) {
			std::lock_guard lk(g_lock);
			++g_version;  // redraw the prompt bar
		}
	}

	void ShownApp(std::string& a_name, float& a_drain)
	{
		std::lock_guard lk(g_lock);
		if (g_state.page == kHome) {
			a_name = "主屏幕";
			a_drain = 0.0f;
			return;
		}
		// battery usage is kept by Chinese name (the Charge page shows Tr(name)); external names are registered there
		const auto& info = AppOf(g_state.openedApp).info;
		a_name = info.nameZh;
		a_drain = info.drain;
	}

	void SetInsets(float a_left, float a_top, float a_right, float a_bottom)
	{
		std::lock_guard lk(g_lock);
		g_state.insetL = std::clamp(a_left, 0.0f, 0.45f);
		g_state.insetT = std::clamp(a_top, 0.0f, 0.45f);
		g_state.insetR = std::clamp(a_right, 0.0f, 0.45f);
		g_state.insetB = std::clamp(a_bottom, 0.0f, 0.45f);
		++g_version;
	}

	void SetSignal(int a_bars, std::string a_source)
	{
		std::lock_guard lk(g_lock);
		if (!Svc::Signal::Set(a_bars, std::move(a_source))) return;
		++g_version;
	}

	void PushMessage(std::string a_title, std::string a_text)
	{
		std::lock_guard lk(g_lock);
		Svc::Notify::Push(std::move(a_title), std::move(a_text));
		++g_version;
	}

	void FlashBanner(std::string a_title, std::string a_text)
	{
		std::lock_guard lk(g_lock);
		Svc::Notify::Flash(std::move(a_title), std::move(a_text));
		++g_version;
	}

	void SetMessageFile(const std::string& a_file)
	{
		std::lock_guard lk(g_lock);
		Svc::Notify::SetFile(a_file);
		++g_version;
	}

	int UnreadMessages()
	{
		std::lock_guard lk(g_lock);
		return Svc::Notify::Unread();
	}

	Settings GetSettings()
	{
		std::lock_guard lk(g_lock);
		return Svc::Settings::Get();
	}

	void SetSettings(const Settings& a_settings)
	{
		std::lock_guard lk(g_lock);
		Svc::Settings::Set(a_settings);
		Apps::InstallHidden();
		++g_version;
	}

	void SetBattery(int a_percent, bool a_canCharge)
	{
		std::lock_guard lk(g_lock);
		const int change = Svc::Power::Set(a_percent, a_canCharge);
		if (change == Svc::Power::kSame) return;
		if (change & Svc::Power::kRanOut) ShowApp(g_charge);  // just ran out: only the Charge app
		++g_version;
	}

	void SetBatteryUsage(std::vector<std::pair<std::string, double>> a_uses, double a_screenSeconds, bool a_drainOff)
	{
		std::lock_guard lk(g_lock);
		if (Svc::Power::SetUses({ std::move(a_uses), a_screenSeconds, a_drainOff }) && g_state.page == kAppPage && g_state.openedApp == g_charge) ++g_version;
	}

	int OpenKeyCount() { return int(Svc::Settings::OpenKeys().size()); }

	int OpenKeyVk(int a_index)
	{
		const auto keys = Svc::Settings::OpenKeys();
		return keys[std::size_t(std::clamp(a_index, 0, int(keys.size()) - 1))].vk;
	}

	const char* OpenKeyName(int a_index)
	{
		const auto keys = Svc::Settings::OpenKeys();
		return keys[std::size_t(std::clamp(a_index, 0, int(keys.size()) - 1))].name;
	}

	bool Render(std::uint8_t* a_dst, std::uint32_t a_pitch, std::uint32_t a_width, std::uint32_t a_height)
	{
		if (!g_fontOk) {
			return false;
		}
		std::lock_guard lk(g_lock);
		const State s = g_state;
		const bool  sideways = s.rotate == 90 || s.rotate == 270;
		// the upright view spans the texture's width (or height when sideways); its height follows the aspect
		const int   tw = sideways ? int(a_height) : int(a_width);  // upright width in texture pixels
		const int   th = sideways ? int(a_width) : int(a_height);  // upright height in texture pixels
		const int   cw = tw;
		const int   ch = std::max(16, int(std::lround(cw * s.aspect)));
		const int   minute = Svc::Time::Minute();
		const auto  now = std::chrono::steady_clock::now();
		const int   ix = std::clamp(int(cw * s.insetL), 0, cw - 16), iy = std::clamp(int(ch * s.insetT), 0, ch - 16);
		const int   iw = std::max(16, cw - ix - int(cw * s.insetR)), ih = std::max(16, ch - iy - int(ch * s.insetB));
		bool        compose = false;
		if (g_bg.w != cw || g_bg.h != ch) {
			g_bg.Resize(cw, ch);
			FillBackground(g_bg);
		}
		static unsigned appSeq = 0;  // App::Seq of the app on screen (home: of the widget cards) at the last redraw
		static bool     musicPlaying = false;
		const bool      nowPlaying = Music::Get().playing;
		if (g_canvas.w != cw || g_canvas.h != ch || g_inner.w != iw || g_inner.h != ih || minute != g_drawnMinute ||
			int(Svc::Time::Get().day) != g_drawnDay || g_version != g_drawnVersion || g_selMoving || nowPlaying != musicPlaying ||
			ShownSeq(s) != appSeq) {
			appSeq = ShownSeq(s);
			musicPlaying = nowPlaying;
			const Rows before = g_rows;
			bool       transition = false;
			// a page change: animate from what is on screen now
			if (g_pending != Anim::kNone) {
				if (g_pending == Anim::kWake || (g_shown.w == iw && g_shown.h == ih)) {
					if (g_pending != Anim::kWake) {
						g_from.w = g_shown.w, g_from.h = g_shown.h, g_from.px = g_shown.px;
					}
					const bool wake = g_pending == Anim::kWake;
					const bool open = g_pending == Anim::kLaunch || g_pending == Anim::kClose;
					g_anim = { g_pending, g_pendingTile, now + std::chrono::milliseconds(wake ? 120 : 0), wake ? 0.5f : open ? 0.42f : 0.38f };
					g_scroll.active = false;
					transition = true;
				}
				g_pending = Anim::kNone;
			}
			// draw the page on the safe area, over the background under it
			if (g_inner.w != iw || g_inner.h != ih) {
				g_inner.Resize(iw, ih);
			}
			for (int y = 0; y < ih; ++y) {
				std::memcpy(&g_inner.px[std::size_t(y) * iw * 4], &g_bg.px[(std::size_t(iy + y) * cw + ix) * 4], std::size_t(iw) * 4);
			}
			g_selMoving = false;
			DrawPage(g_inner, s);
			// the list's first item changed on the same page: scroll from the frame on screen to the new one
			if (!transition && g_anim.kind == Anim::kNone && before.page == s.page && !before.items.empty() &&
				!g_rows.items.empty() && before.items.front().first != g_rows.items.front().first &&
				before.top == g_rows.top && g_shown.w == iw && g_shown.h == ih) {
				for (const auto& [idx, oldY] : before.items) {
					const auto it = std::find_if(g_rows.items.begin(), g_rows.items.end(), [&](const auto& r) { return r.first == idx; });
					if (it != g_rows.items.end() && it->second != oldY) {
						g_scrollFrom.w = g_shown.w, g_scrollFrom.h = g_shown.h, g_scrollFrom.px = g_shown.px;
						g_scroll = { true, g_rows.top, std::max(g_rows.bottom, before.bottom), float(oldY - it->second), now };
						break;
					}
				}
			}
			g_drawnMinute = minute;
			g_drawnVersion = g_version;
			compose = true;
		}
		const float bannerPos = s.page == kAppPage && !AppOf(s.openedApp).Banners() ? -1.0f : BannerPos(now);  // no banner over the list
		const bool  bannerOn = bannerPos >= 0.0f;
		const bool pointer = g_pointerOn && g_px >= 0;
		if (g_anim.kind != Anim::kNone || g_scroll.active || bannerOn || bannerOn != g_bannerWasOn || g_canvas.w != cw ||
			g_canvas.h != ch || pointer || g_pointerDrawn) {
			compose = true;
		}
		if (compose) {
			Compose(now);
			// the wheel moved the page under a still cursor: what it is over now gets selected, as on a desktop
			if (g_rehover) {
				g_rehover = false;
				const int id = g_pointerOn ? HitAt(g_px, g_py) : kNoHit;
				if (g_pointerOn && id != g_hover) {
					g_hover = id;
					if (PointAt(id)) {
						++g_version;
						g_animating = true;
					}
				}
			}
			const Canvas* out = &g_shown;
			if (bannerOn) {
				// the banner drops from above the screen edge (bouncy), and slides back up before it goes
				g_view.w = g_shown.w, g_view.h = g_shown.h, g_view.px = g_shown.px;
				const float f = std::max(12.0f, ih * 0.036f);
				const int   rest = g_statusBottom;
				const int   hidden = -(g_statusBottom + int(ih * 0.01f) + int(f * 3.1f) + 4);
				DrawBanner(g_view, int(std::lround(hidden + (rest - hidden) * bannerPos)));
				out = &g_view;
			}
			if (g_canvas.w != cw || g_canvas.h != ch) {
				g_canvas.Resize(cw, ch);
			}
			g_canvas.px = g_bg.px;
			for (int y = 0; y < ih; ++y) {
				std::memcpy(&g_canvas.px[(std::size_t(iy + y) * cw + ix) * 4], &out->px[std::size_t(y) * iw * 4], std::size_t(iw) * 4);
			}
			g_bannerWasOn = bannerOn;
			if (pointer) DrawPointer(g_canvas, ix + std::clamp(g_px, 0.0f, float(iw - 1)), iy + std::clamp(g_py, 0.0f, float(ih - 1)));
			g_pointerDrawn = pointer;
		}
		// fast frames while something moves: a transition, or the banner sliding in / out
		const float bannerAge = std::chrono::duration<float>(now - (Svc::Notify::LastBanner().until - std::chrono::seconds(4))).count();
		const bool  bannerMoving = bannerOn && (bannerAge < kBannerIn || bannerAge > 4.0f - kBannerOut - 0.1f);
		const bool pointerMoving = pointer && now - g_pointerMoved < std::chrono::milliseconds(400);
		g_animating = g_anim.kind != Anim::kNone || g_pending != Anim::kNone || bannerMoving || g_selMoving || g_scroll.active || pointerMoving;
		const float bright = Svc::Settings::Get().brightness / 100.0f * g_fade;
		g_drawn = s;
		g_drawnDay = int(Svc::Time::Get().day);
		const float sy = float(ch) / float(th);  // canvas rows per upright texture row
		for (std::uint32_t ty = 0; ty < a_height; ++ty) {
			auto* row = a_dst + std::size_t(ty) * a_pitch;
			for (std::uint32_t tx = 0; tx < a_width; ++tx) {
				// texture pixel -> upright position (ux, uy) in texture-pixel units
				int ux, uy;
				switch (s.rotate) {
				case 90: ux = int(ty), uy = int(a_width - 1 - tx); break;
				case 180: ux = int(a_width - 1 - tx), uy = int(a_height - 1 - ty); break;
				case 270: ux = int(a_height - 1 - ty), uy = int(tx); break;
				default: ux = int(tx), uy = int(ty); break;
				}
				if (s.mirror) {
					ux = tw - 1 - ux;
				}
				// vertical resample with linear filtering (horizontal is 1:1)
				const float fy = std::clamp((uy + 0.5f) * sy - 0.5f, 0.0f, float(ch - 1));
				const int   y0 = int(fy), y1 = std::min(y0 + 1, ch - 1);
				const float t = fy - float(y0);
				const auto* a = &g_canvas.px[(std::size_t(y0) * cw + ux) * 4];
				const auto* b = &g_canvas.px[(std::size_t(y1) * cw + ux) * 4];
				auto*       d = row + std::size_t(tx) * 4;
				d[0] = std::uint8_t((a[0] + (b[0] - a[0]) * t) * bright);
				d[1] = std::uint8_t((a[1] + (b[1] - a[1]) * t) * bright);
				d[2] = std::uint8_t((a[2] + (b[2] - a[2]) * t) * bright);
				d[3] = 255;
			}
		}
		return true;
	}
}

namespace OS
{
	void Invalidate() { ++g_version; }

	void Transition(int a_dir)
	{
		g_pending = a_dir > 0 ? Anim::kPush : Anim::kPop;
		g_navDir = a_dir > 0 ? 1 : -1;
		g_animating = true;
	}

	void GoHome() { g_state.page = kHome; }

	void Launch(App& a_app)
	{
		const auto apps = Apps();
		for (std::size_t i = 0; i < apps.size(); ++i) {
			if (apps[i] != &a_app) continue;
			ShowApp(int(i));
			Transition(1);
			return;
		}
	}

	App* Shown() { return g_openApp; }

	void Pump(bool a_phoneOut)
	{
		// This runs on the game thread every frame. While the phone is out the render worker holds the OS lock for a
		// whole draw (milliseconds): don't wait for it, the work below comes again next frame.
		App* tick = nullptr;
		{
			std::unique_lock lk(g_lock, std::defer_lock);
			if (a_phoneOut) {
				if (!lk.try_lock()) return;
			} else {
				lk.lock();
			}
			// the open app closes when the phone is put away (before Ui::ExtPump tells external apps it went away)
			if (!a_phoneOut && g_openApp) {
				SysUi::Close();
				g_openApp->OnClose();
				g_openApp = nullptr;
			}
			tick = g_openApp;
		}
		Ui::ExtPump(a_phoneOut);
		if (tick) tick->Tick();  // without the OS lock (App::Tick)
		Svc::Settings::SaveIfChanged();
		// data feeds for the page on screen
		std::vector<std::string> topics;
		if (a_phoneOut) {
			topics.reserve(8);
			topics.emplace_back("signal");  // status bar: while the phone is out
			std::unique_lock lk(g_lock, std::try_to_lock);
			if (!lk.owns_lock()) {
				RunCommands();
				return;  // feeds next frame (Feed would forget the open app's topics)
			}
			if (g_openApp) {
				g_openApp->Wants(topics);
			} else if (g_state.page == kHome) {
				for (const auto* a : HomeWidgets()) a->CardWants(topics);  // the widget cards' data
			}
		}
		Feed(topics);
		RunCommands();
	}
}
