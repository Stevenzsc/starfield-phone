// Phone UI in the game's menu style: dark panels, thin rules, white selection, the four-colour stripe and button
// prompts. Status bar, home (clock, date, app tiles) and the app pages.
// Rendered on the CPU with stb_truetype into a cached canvas; the canvas is rebuilt only when the shown minute or
// the orientation changes, and copied into the screen texture on every write.
//
// The font is loaded from the user's Windows fonts at runtime (no font ships with the mod).
// This file does not use CommonLibSF.

#include "ui.h"
#include "camera.h"
#include "gamepad.h"
#include "lang.h"
#include "gallery.h"
#include "music.h"
#include "web.h"

#define STB_TRUETYPE_IMPLEMENTATION
#if __has_include(<stb_truetype.h>)
#	include <stb_truetype.h>
#else
#	include <stb/stb_truetype.h>
#endif

#include <algorithm>
#include <atomic>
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

	struct Rgb
	{
		std::uint8_t r, g, b;
	};

	// ---- fonts ----
	// Latin text and digits use Bahnschrift (DIN-like, close to the game's UI font), app icons use the Segoe Fluent /
	// MDL2 icon font, everything else (CJK) uses a Chinese system font. All are loaded from the user's Windows fonts.
	struct Face
	{
		std::vector<unsigned char> data;
		stbtt_fontinfo             info{};
		bool                       ok = false;
	};
	Face g_cjk, g_latin, g_icons;
	bool g_fontOk = false;

	bool LoadFace(Face& a_face, std::initializer_list<const char*> a_paths, const char* a_what)
	{
		for (const char* path : a_paths) {
			std::ifstream in(path, std::ios::binary);
			if (!in) {
				continue;
			}
			a_face.data.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
			const int offset = stbtt_GetFontOffsetForIndex(a_face.data.data(), 0);
			if (offset >= 0 && stbtt_InitFont(&a_face.info, a_face.data.data(), offset)) {
				a_face.ok = true;
				Log("ui: %s font %s (%zu bytes)", a_what, path, a_face.data.size());
				return true;
			}
		}
		Log("ui: no %s font found", a_what);
		return false;
	}

	bool LoadFont()
	{
		// .ttc files hold several faces, face 0 is the regular one
		LoadFace(g_latin, { "C:\\Windows\\Fonts\\bahnschrift.ttf", "C:\\Windows\\Fonts\\segoeui.ttf" }, "latin");
		LoadFace(g_icons, { "C:\\Windows\\Fonts\\SegoeIcons.ttf", "C:\\Windows\\Fonts\\segmdl2.ttf" }, "icon");
		return LoadFace(g_cjk,
			{ "C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\simhei.ttf", "C:\\Windows\\Fonts\\simsun.ttc",
				"C:\\Windows\\Fonts\\segoeui.ttf" },
			"text");
	}

	// face and glyph for a code point: icons (private use area) -> latin (below U+2000) -> CJK
	const Face& FaceFor(int a_cp, int& a_glyph)
	{
		if (a_cp >= 0xE000 && a_cp <= 0xF8FF && g_icons.ok) {
			if ((a_glyph = stbtt_FindGlyphIndex(&g_icons.info, a_cp)) != 0) {
				return g_icons;
			}
		}
		if (a_cp < 0x2000 && g_latin.ok) {
			if ((a_glyph = stbtt_FindGlyphIndex(&g_latin.info, a_cp)) != 0) {
				return g_latin;
			}
		}
		a_glyph = stbtt_FindGlyphIndex(&g_cjk.info, a_cp);
		return g_cjk;
	}

	bool HasIcon(int a_cp)
	{
		return g_icons.ok && stbtt_FindGlyphIndex(&g_icons.info, a_cp) != 0;
	}

	// UTF-8 -> code points
	std::vector<int> Decode(const char* a_utf8)
	{
		std::vector<int> out;
		const auto*      s = reinterpret_cast<const unsigned char*>(a_utf8);
		while (*s) {
			int cp = 0, extra = 0;
			if (*s < 0x80) {
				cp = *s++;
			} else if ((*s >> 5) == 0x6) {
				cp = *s++ & 0x1F, extra = 1;
			} else if ((*s >> 4) == 0xE) {
				cp = *s++ & 0x0F, extra = 2;
			} else if ((*s >> 3) == 0x1E) {
				cp = *s++ & 0x07, extra = 3;
			} else {
				++s;
				continue;
			}
			while (extra-- > 0 && (*s & 0xC0) == 0x80) {
				cp = (cp << 6) | (*s++ & 0x3F);
			}
			out.push_back(cp);
		}
		return out;
	}

	// ---- canvas (logical, upright) ----
	struct Canvas
	{
		int                       w = 0, h = 0;
		std::vector<std::uint8_t> px;  // RGBA
		int                       clipY0 = 0, clipY1 = 1 << 30;  // rows drawn (a scrolling list sets these)

		void Resize(int a_w, int a_h)
		{
			w = a_w;
			h = a_h;
			px.assign(std::size_t(w) * h * 4, 0);
		}
		void Blend(int x, int y, Rgb c, float a)
		{
			if (x < 0 || y < clipY0 || x >= w || y >= h || y >= clipY1 || a <= 0) {
				return;
			}
			a = std::min(a, 1.0f);
			auto* p = &px[(std::size_t(y) * w + x) * 4];
			p[0] = std::uint8_t(p[0] + (c.r - p[0]) * a);
			p[1] = std::uint8_t(p[1] + (c.g - p[1]) * a);
			p[2] = std::uint8_t(p[2] + (c.b - p[2]) * a);
			p[3] = 255;
		}
	};

	Rgb Mix(Rgb a, Rgb b, float t)
	{
		return { std::uint8_t(a.r + (b.r - a.r) * t), std::uint8_t(a.g + (b.g - a.g) * t), std::uint8_t(a.b + (b.b - a.b) * t) };
	}

	// ---- palette (Starfield menus: near-black panels, off-white text, white selection, the four-colour stripe) ----
	constexpr Rgb kBgTop{ 11, 14, 19 };
	constexpr Rgb kBgBottom{ 20, 25, 32 };
	constexpr Rgb kPanel{ 30, 36, 45 };
	constexpr Rgb kLine{ 78, 88, 100 };
	constexpr Rgb kText{ 236, 236, 230 };
	constexpr Rgb kDim{ 150, 158, 168 };
	constexpr Rgb kSelBg{ 236, 236, 230 };
	constexpr Rgb kSelText{ 14, 17, 22 };
	constexpr Rgb kStripe[4] = { { 214, 66, 44 }, { 234, 139, 44 }, { 243, 198, 62 }, { 48, 128, 194 } };
	constexpr Rgb kWarn{ 214, 66, 44 };
	constexpr Rgb kGold{ 243, 198, 62 };

	void FillBackground(Canvas& c)
	{
		for (int y = 0; y < c.h; ++y) {
			Rgb row = Mix(kBgTop, kBgBottom, float(y) / float(c.h - 1));
			if (y % 4 == 0) {  // faint scan lines
				row = Mix(row, kText, 0.025f);
			}
			for (int x = 0; x < c.w; ++x) {
				auto* p = &c.px[(std::size_t(y) * c.w + x) * 4];
				p[0] = row.r, p[1] = row.g, p[2] = row.b, p[3] = 255;
			}
		}
	}

	// sharp-cornered filled rectangle
	void Rect(Canvas& c, int x0, int y0, int w, int h, Rgb col, float alpha = 1.0f)
	{
		for (int y = std::max(0, y0); y < std::min(c.h, y0 + h); ++y)
			for (int x = std::max(0, x0); x < std::min(c.w, x0 + w); ++x)
				c.Blend(x, y, col, alpha);
	}

	// rectangle outline of thickness t
	void Frame(Canvas& c, int x0, int y0, int w, int h, int t, Rgb col, float alpha = 1.0f)
	{
		Rect(c, x0, y0, w, t, col, alpha);
		Rect(c, x0, y0 + h - t, w, t, col, alpha);
		Rect(c, x0, y0 + t, t, h - 2 * t, col, alpha);
		Rect(c, x0 + w - t, y0 + t, t, h - 2 * t, col, alpha);
	}

	// four short corner brackets (viewfinder / photo frame)
	void Brackets(Canvas& c, int x0, int y0, int w, int h, int len, int t, Rgb col)
	{
		Rect(c, x0, y0, len, t, col), Rect(c, x0, y0, t, len, col);
		Rect(c, x0 + w - len, y0, len, t, col), Rect(c, x0 + w - t, y0, t, len, col);
		Rect(c, x0, y0 + h - t, len, t, col), Rect(c, x0, y0 + h - len, t, len, col);
		Rect(c, x0 + w - len, y0 + h - t, len, t, col), Rect(c, x0 + w - t, y0 + h - len, t, len, col);
	}

	// the game's four-colour stripe badge: four vertical bars of width a_bw, gap a_gap
	void Stripes(Canvas& c, int x0, int y0, int a_bw, int h, int a_gap)
	{
		for (int i = 0; i < 4; ++i) {
			Rect(c, x0 + i * (a_bw + a_gap), y0, a_bw, h, kStripe[i]);
		}
	}

	// anti-aliased rounded rectangle (circles for the shutter)
	void RoundRect(Canvas& c, int x0, int y0, int w, int h, int r, Rgb top, Rgb bottom, float alpha = 1.0f)
	{
		for (int y = y0; y < y0 + h; ++y) {
			const Rgb col = Mix(top, bottom, h > 1 ? float(y - y0) / float(h - 1) : 0.0f);
			for (int x = x0; x < x0 + w; ++x) {
				// distance outside the rounded corner
				const float cx = float(std::clamp(x, x0 + r, x0 + w - 1 - r));
				const float cy = float(std::clamp(y, y0 + r, y0 + h - 1 - r));
				const float d = std::hypot(float(x) - cx, float(y) - cy) - float(r);
				const float cover = std::clamp(0.5f - d, 0.0f, 1.0f);
				c.Blend(x, y, col, cover * alpha);
			}
		}
	}

	int TextWidth(const char* a_utf8, float a_px)
	{
		const auto cps = Decode(a_utf8);
		float      x = 0;
		for (std::size_t i = 0; i < cps.size(); ++i) {
			int         glyph = 0;
			const Face& f = FaceFor(cps[i], glyph);
			const float scale = stbtt_ScaleForPixelHeight(&f.info, a_px);
			int         adv = 0, lsb = 0;
			stbtt_GetGlyphHMetrics(&f.info, glyph, &adv, &lsb);
			x += adv * scale;
			if (i + 1 < cps.size()) {
				int         g2 = 0;
				const Face& f2 = FaceFor(cps[i + 1], g2);
				if (&f2 == &f) {
					x += scale * stbtt_GetGlyphKernAdvance(&f.info, glyph, g2);
				}
			}
		}
		return int(std::ceil(x));
	}

	// a_y = top of the text line; the baseline comes from the CJK face so mixed text lines up
	void Text(Canvas& c, int a_x, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha = 1.0f)
	{
		int ascent = 0, descent = 0, gap = 0;
		stbtt_GetFontVMetrics(&g_cjk.info, &ascent, &descent, &gap);
		const int  baseline = a_y + int(std::round(ascent * stbtt_ScaleForPixelHeight(&g_cjk.info, a_px)));
		const auto cps = Decode(a_utf8);
		float      x = float(a_x);
		std::vector<unsigned char> bmp;
		for (std::size_t i = 0; i < cps.size(); ++i) {
			int         glyph = 0;
			const Face& f = FaceFor(cps[i], glyph);
			const float scale = stbtt_ScaleForPixelHeight(&f.info, a_px);
			int         adv = 0, lsb = 0;
			stbtt_GetGlyphHMetrics(&f.info, glyph, &adv, &lsb);
			int bx0, by0, bx1, by1;
			stbtt_GetGlyphBitmapBox(&f.info, glyph, scale, scale, &bx0, &by0, &bx1, &by1);
			const int gw = bx1 - bx0, gh = by1 - by0;
			if (gw > 0 && gh > 0) {
				bmp.assign(std::size_t(gw) * gh, 0);
				stbtt_MakeGlyphBitmap(&f.info, bmp.data(), gw, gh, gw, scale, scale, glyph);
				const int ox = int(std::round(x)) + bx0, oy = baseline + by0;
				for (int yy = 0; yy < gh; ++yy)
					for (int xx = 0; xx < gw; ++xx)
						c.Blend(ox + xx, oy + yy, a_color, a_alpha * bmp[std::size_t(yy) * gw + xx] / 255.0f);
			}
			x += adv * scale;
			if (i + 1 < cps.size()) {
				int         g2 = 0;
				const Face& f2 = FaceFor(cps[i + 1], g2);
				if (&f2 == &f) {
					x += scale * stbtt_GetGlyphKernAdvance(&f.info, glyph, g2);
				}
			}
		}
	}

	// one icon glyph centred on (a_cx, a_cy) by its own bitmap box
	void Icon(Canvas& c, int a_cx, int a_cy, int a_cp, float a_px, Rgb a_color)
	{
		const int glyph = stbtt_FindGlyphIndex(&g_icons.info, a_cp);
		if (!g_icons.ok || !glyph) {
			return;
		}
		const float scale = stbtt_ScaleForPixelHeight(&g_icons.info, a_px);
		int         bx0, by0, bx1, by1;
		stbtt_GetGlyphBitmapBox(&g_icons.info, glyph, scale, scale, &bx0, &by0, &bx1, &by1);
		const int gw = bx1 - bx0, gh = by1 - by0;
		if (gw <= 0 || gh <= 0) {
			return;
		}
		std::vector<unsigned char> bmp(std::size_t(gw) * gh, 0);
		stbtt_MakeGlyphBitmap(&g_icons.info, bmp.data(), gw, gh, gw, scale, scale, glyph);
		const int ox = a_cx - gw / 2, oy = a_cy - gh / 2;
		for (int yy = 0; yy < gh; ++yy)
			for (int xx = 0; xx < gw; ++xx)
				c.Blend(ox + xx, oy + yy, a_color, bmp[std::size_t(yy) * gw + xx] / 255.0f);
	}

	std::vector<std::string> Wrap(const std::string& a_utf8, float a_px, int a_maxW)
	{
		std::vector<std::string> lines;
		std::string              line;
		const auto*              p = reinterpret_cast<const unsigned char*>(a_utf8.c_str());
		while (*p) {
			int len = 1;
			if ((*p >> 5) == 0x6) len = 2;
			else if ((*p >> 4) == 0xE) len = 3;
			else if ((*p >> 3) == 0x1E) len = 4;
			std::string ch(reinterpret_cast<const char*>(p), std::min<std::size_t>(len, std::strlen(reinterpret_cast<const char*>(p))));
			p += ch.size();
			// closing punctuation never starts a line (it may overhang the edge a little instead)
			static const std::string_view kNoStart[] = { "。", "，", "、", "！", "？", "；", "：", "）", "」", "』", "…", ".", ",", "!", "?", ";", ":", ")" };
			const bool closing = std::find(std::begin(kNoStart), std::end(kNoStart), std::string_view(ch)) != std::end(kNoStart);
			if (!line.empty() && !closing && TextWidth((line + ch).c_str(), a_px) > a_maxW) {
				// inside a Latin word: break at the line's last space and carry the word over (CJK breaks anywhere)
				const auto sp = line.rfind(' ');
				const bool latin = ch.size() == 1 && ch != " " && static_cast<unsigned char>(line.back()) < 0x80;
				if (latin && sp != std::string::npos && sp > 0) {
					lines.push_back(line.substr(0, sp));
					line.erase(0, sp + 1);
				} else {
					lines.push_back(line);
					line.clear();
					if (ch == " ") continue;
				}
			}
			line += ch;
		}
		if (!line.empty()) lines.push_back(line);
		return lines;
	}

	void TextCentered(Canvas& c, int a_cx, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha = 1.0f)
	{
		Text(c, a_cx - TextWidth(a_utf8, a_px) / 2, a_y, a_utf8, a_px, a_color, a_alpha);
	}

	// ---- home screen ----
	struct App
	{
		const char* label;
		const char* glyph;  // fallback when the icon font is missing
		int         icon;   // Segoe Fluent / MDL2 code point
		float       drain;  // battery drain while the app is shown, on top of the screen (screen at full brightness = 1);
		                    // every app needs one (checked below)
	};
	constexpr App kApps[] = {
		{ "消息", "信", 0xE8BD, 0.10f },    // Message
		{ "任务", "务", 0xE7C1, 0.10f },    // Flag
		{ "档案", "档", 0xE77B, 0.15f },    // Contact: character / ship / outposts tabs
		{ "星图", "星", 0xE774, 0.25f },    // Globe
		{ "日历", "历", 0xE787, 0.05f },    // Calendar
		{ "相机", "相", 0xE722, 1.00f },    // Camera: the viewfinder renders the game a second time
		{ "相册", "册", 0xE8B9, 0.15f },    // Picture
		{ "音乐", "乐", 0xE8D6, 0.10f },    // Audio (playback itself is Battery::kMusicDrain, also in the background)
		{ "联系人", "人", 0xE716, 0.10f },  // People
		{ "扫描仪", "扫", 0xE721, 0.50f },  // Search
		{ "星网", "网", 0xE909, 0.30f },    // World: radio and data
		{ "设置", "设", 0xE713, 0.05f },    // Settings
		{ "充电", "电", 0xE945, 0.05f },    // LightningBolt
	};
	// a new app without a drain fails to build
	constexpr bool EveryAppDrains()
	{
		for (const auto& a : kApps) {
			if (!(a.drain > 0.0f)) return false;
		}
		return true;
	}
	static_assert(EveryAppDrains(), "every app in kApps needs a battery drain (App::drain > 0)");
	enum AppId
	{
		kAppMessages,
		kAppQuests,
		kAppProfile,
		kAppMap,
		kAppCalendar,
		kAppCamera,
		kAppGallery,
		kAppMusic,
		kAppContacts,
		kAppScanner,
		kAppWeb,
		kAppSettings,
		kAppCharge,
	};
	constexpr int kBuiltinApps = int(std::size(kApps));

	// ---- external apps (StarPhoneAPI.h): tiles after the built-in ones, app index = kBuiltinApps + slot ----
	constexpr int kMaxExtApps = 8;  // 21 tiles at most: five rows in portrait
	struct ExtApp
	{
		Ui::ExtAppDesc desc;
		std::string    glyph;  // first character of the Chinese name (no icon font, or icon 0)
		Web::Page      page;
		Web::PageExtra extra;
		bool           hasPage = false;
		int            sel = -1, scroll = 0;  // selected link and scroll position on its page
		int            badge = 0;             // number on the tile (Ui::ExtSetBadge)
	};
	std::vector<ExtApp>        g_ext;  // g_lock; slots never move (an id registered again updates its slot)
	std::vector<Ui::ExtEvent>  g_extQueue;           // events for the game thread (g_lock), sent by Ui::ExtPump
	int                        g_extShown = -1;      // slot whose page was on screen at the last ExtPump
	bool                       g_extPhoneOut = false; // phone out at the last ExtPump (g_lock)
	int                        g_extLanguage = 0;    // language at the last ExtPump, 0 = not sent yet (g_lock)
	int                        g_homeCols = 4;       // tile columns of the last drawn home screen (g_lock)

	int AppCount() { return kBuiltinApps + int(g_ext.size()); }

	// a tile: built-in or external (g_lock held; the pointers last until the next ExtRegister)
	App AppAt(int a_app)
	{
		if (a_app < kBuiltinApps) return kApps[std::max(0, a_app)];
		const auto& e = g_ext[std::size_t(a_app - kBuiltinApps)];
		// the app's own name in the UI language (not through Tr: a built-in translation of the same Chinese name would win)
		const auto& name = Lang::English() ? e.desc.nameEn : e.desc.nameZh;
		return { name.c_str(), e.glyph.c_str(), e.desc.icon, e.desc.drain };
	}

	struct State
	{
		std::uint32_t year = 2330, month = 0, day = 1;
		float         hour = 12.0f;
		int           rotate = 0;
		bool          mirror = false;
		float         aspect = 1.0f;  // visible screen height / width (upright)
		// navigation
		int page = 0;      // Page
		int homeSel = 0;   // selected app on the home screen
		int setSel = 0;    // selected row in Settings
		int openedApp = 0; // app whose page is shown (for placeholder titles)
		// settings
		int  brightness = 100;
		int  openKey = 0;
		bool sound = true;
		bool vibration = true;
		int  musicVolume = 60;
		int  language = 2;  // Lang mode: 0 auto, 1 中文, 2 English (default)
		int  padOpen = 1;   // Gamepad::Open
		int  battery = 1;   // Battery::Mode: 0 off, 1 light, 2 real
		// Charge app: 0 asking, 1 the game is faded out (any key fills the battery)
		int  chargeStep = 0;
		// quests
		int questScroll = 0;  // selected quest (drawn first, highlighted)
		int detailScroll = 0; // first objective row on the quest details page
		// gallery
		int  galIndex = 0;         // shown photo in the open album (0 = newest)
		bool galConfirm = false;   // Enter pressed once: the next Enter deletes
		int  albumSel = 0;         // selected album on the album list
		int  galFilter = 0;        // 0 all, 1 phone, 2 photo mode
		// contacts / scanner
		int  contactSel = 0;
		int  radarRange = 1;       // index into kRadarRanges
		// music track list
		int  musicSel = 0;
		// info pages / messages
		int  infoScroll = 0;       // first row shown
		int  infoTab = 0;          // Profile app: 0 character, 1 ship, 2 outposts
		int  msgScroll = 0;        // first message shown
		bool msgConfirm = false;   // Enter pressed once: the next Enter clears all
		// safe area (fractions of the upright screen)
		float insetL = 0, insetT = 0, insetR = 0, insetB = 0;
	};

	enum Page
	{
		kHome,
		kSettingsPage,
		kQuestsPage,
		kCameraPage,
		kGalleryPage,
		kPlaceholderPage,
		kQuestDetailPage,
		kInfoPage,
		kCalendarPage,
		kMessagesPage,
		kPhotoPage,      // one album's photos (kGalleryPage is the album list)
		kContactsPage,
		kCallPage,
		kRadarPage,
		kMusicPage,
		kGridPage,  // one album as a masonry grid, newest first, by day (between the album list and kPhotoPage)
		kWebPage,   // SolNet browser: bookmarks (g_webCur.site < 0) or a site page
		kChargePage,  // Charge app; also the only page while the battery is empty
		kMusicListPage,  // Music app's track list (first page); kMusicPage is the player
		kExtPage,        // an external app's page (StarPhoneAPI.h)
	};

	constexpr float kRadarRanges[] = { 25.0f, 50.0f, 100.0f, 200.0f };

	// app index -> page (order of kApps)
	int PageFor(int a_app)
	{
		if (a_app >= kBuiltinApps) return kExtPage;
		switch (a_app) {
		case kAppMessages: return kMessagesPage;
		case kAppQuests: return kQuestsPage;
		case kAppProfile:
		case kAppMap: return kInfoPage;
		case kAppContacts: return kContactsPage;
		case kAppScanner: return kRadarPage;
		case kAppCalendar: return kCalendarPage;
		case kAppCamera: return kCameraPage;
		case kAppGallery: return kGalleryPage;
		case kAppMusic: return kMusicListPage;
		case kAppWeb: return kWebPage;
		case kAppSettings: return kSettingsPage;
		case kAppCharge: return kChargePage;
		default: return kPlaceholderPage;
		}
	}

	// Profile app tabs (Left / Right)
	constexpr const char* kProfileTabs[] = { "角色", "飞船", "前哨站" };
	constexpr int         kProfileTabCount = int(std::size(kProfileTabs));

	Ui::Info InfoFor(int a_app, int a_tab)
	{
		switch (a_app) {
		case kAppProfile:
			switch (a_tab) {
			case 1: return Ui::Info::kShip;
			case 2: return Ui::Info::kOutposts;
			default: return Ui::Info::kCharacter;
			}
		case kAppMap: return Ui::Info::kMap;
		default: return Ui::Info::kNone;
		}
	}

	struct OpenKey
	{
		int         vk;
		const char* name;
	};
	// numpad keys are taken by the placement tuner; F5 / F9 are quicksave / quickload
	constexpr OpenKey kOpenKeys[] = {
		{ 0x76, "F7" }, { 0x75, "F6" }, { 0x79, "F10" }, { 0x2D, "Insert" }, { 0x24, "Home" }, { 0x23, "End" },
	};
	constexpr int kSettingsRows = 7;  // brightness, open key, button sounds, rumble, language, controller open, battery
	constexpr const char* kBatteryModes[] = { "关闭", "轻度", "真实" };

	std::mutex g_lock;
	State      g_state;     // latest values (guarded)
	State      g_drawn;     // values the canvas was drawn with
	int        g_drawnMinute = -1;
	unsigned   g_version = 1;  // bumped on every navigation / settings change
	unsigned   g_drawnVersion = 0;
	std::vector<Ui::QuestEntry> g_quests;   // guarded by g_lock
	bool                        g_questsLoaded = false;
	int                         g_questFirst = 0;  // first quest shown on the Quests page (render side)
	// info pages (g_lock)
	Ui::Info                 g_infoPage = Ui::Info::kNone;  // page g_infoRows belongs to
	std::vector<Ui::InfoRow> g_infoRows;
	// messages (g_lock), newest first
	struct Message
	{
		std::string title, text, stamp;
	};
	std::vector<Message>                  g_messages;
	std::string                           g_messageFile;  // UTF-8; empty until a character is loaded
	constexpr std::size_t                 kMaxMessages = 100;

	void SaveMessages()
	{
		if (g_messageFile.empty()) return;
		std::ofstream out(std::filesystem::path(std::u8string(g_messageFile.begin(), g_messageFile.end())), std::ios::binary | std::ios::trunc);
		auto clean = [](std::string a_s) {
			for (auto& ch : a_s) {
				if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
			}
			return a_s;
		};
		for (const auto& m : g_messages) out << clean(m.stamp) << '\t' << clean(m.title) << '\t' << clean(m.text) << '\n';
	}

	void LoadMessages()
	{
		g_messages.clear();
		std::ifstream in(std::filesystem::path(std::u8string(g_messageFile.begin(), g_messageFile.end())), std::ios::binary);
		for (std::string line; std::getline(in, line) && g_messages.size() < kMaxMessages;) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const auto t1 = line.find('\t');
			const auto t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
			if (t2 == std::string::npos) continue;
			g_messages.push_back({ line.substr(t1 + 1, t2 - t1 - 1), line.substr(t2 + 1), line.substr(0, t1) });
		}
	}
	// battery (g_lock), from the game thread
	int                                   g_battery = 100;     // percent; 0 = empty
	bool                                  g_canCharge = false;  // at an outpost, aboard the home ship, in a house
	std::vector<std::pair<std::string, double>> g_batteryUses;  // since the last full charge (SetBatteryUsage)
	double                                g_screenSeconds = 0;
	bool                                  g_drainOff = false;
	int                                   g_unread = 0;
	std::string                           g_bannerTitle, g_bannerText;
	std::chrono::steady_clock::time_point g_bannerUntil{};
	Canvas     g_canvas;  // whole upright screen
	Canvas     g_inner;   // safe area

	// camera: frame and toast come from the render thread's Present hook (own lock, taken after g_lock)
	std::mutex                g_camLock;
	std::vector<std::uint8_t> g_camFrame;  // RGBA8
	int                       g_camFrameW = 0, g_camFrameH = 0;
	std::string               g_camStatus;
	std::chrono::steady_clock::time_point g_camStatusUntil{}, g_camFlashUntil{};
	std::atomic_uint32_t      g_camSeq{ 0 };  // bumped by every new frame / toast
	// digital zoom of the viewfinder and photos: Left / Right on the Camera page, 1x .. 3x in 0.5x steps
	constexpr float           kZoomMin = 1.0f, kZoomMax = 3.0f, kZoomStep = 0.5f;
	std::atomic<float>        g_camZoom{ 1.0f };
	std::atomic_int           g_camFilter{ 0 };  // Camera::kFilterNames index; Down on the Camera page
	std::uint32_t             g_drawnCamSeq = 0;
	std::atomic_bool          g_camOpen{ false };
	std::atomic_int           g_camW{ 0 }, g_camH{ 0 };

	// contacts / scanner (g_lock)
	std::vector<Ui::Contact> g_contacts;
	bool                     g_contactsLoaded = false;
	Ui::Contact              g_callee;       // the contact on the call screen
	std::string              g_callResult;  // Tr("已呼叫，正在赶来") etc.
	std::vector<Ui::Blip>    g_blips;
	bool                     g_radarLoaded = false;

	// gallery: photo list and albums (g_lock); the decoded photo comes from a worker thread (g_camLock, bumps g_camSeq)
	struct Album
	{
		std::string      title;  // place, Tr("全部照片") or Tr("未知位置")
		std::string      sub;    // star system / count line
		std::vector<int> photos;  // indexes into g_photos, newest first
	};
	std::vector<Gallery::Photo> g_photos;
	std::vector<Album>          g_albums;
	std::vector<std::wstring>   g_galFiles;  // display paths of the open album (viewer)
	std::wstring              g_galImgPath;  // photo in g_galImg (or being loaded)
	std::vector<std::uint8_t> g_galImg;      // RGBA8; empty = could not be opened
	int                       g_galImgW = 0, g_galImgH = 0, g_galImgMaxW = 0, g_galImgMaxH = 0;
	bool                      g_galLoading = false;
	std::vector<std::pair<int, int>> g_galDims;  // picture size of each g_galFiles entry (0, 0 = unknown), g_lock

	// grid thumbnails: decoded on one worker thread, newest request first (g_camLock; a finished one bumps g_camSeq)
	struct Thumb
	{
		std::vector<std::uint8_t> px;  // RGBA8; empty = could not be decoded
		int                       w = 0, h = 0;
	};
	std::map<std::wstring, Thumb> g_thumbs;
	std::map<std::wstring, Thumb> g_webImages;        // SolNet pictures by path (g_lock)
	std::deque<std::wstring>      g_webImageOrder;    // g_webImages paths, least recently used first (g_lock)
	constexpr std::size_t         kWebImageCache = 32;  // pictures kept decoded
	std::set<std::wstring>        g_webImagePending;  // being decoded by a worker thread (g_lock)
	std::deque<std::wstring>      g_thumbQueue;
	std::set<std::wstring>        g_thumbPending;
	int                           g_thumbWidth = 0;  // tile width the cache was decoded for
	std::condition_variable       g_thumbCv;
	bool                          g_thumbWorker = false;

	// grid layout of the last draw (g_lock): content coordinates, y = 0 at the top of the list
	struct GridItem
	{
		int x = 0, y = 0, w = 0, h = 0;
	};
	std::vector<GridItem> g_gridItems;
	bool                  g_gridReset = true;  // next draw: jump to the selection without scrolling
	float                 g_gridFrom = 0, g_gridTo = 0;
	bool                  g_gridAnim = false;
	std::chrono::steady_clock::time_point g_gridStart{};

	// ---- SolNet browser (g_lock) ----
	struct WebLoc
	{
		int         site = -1;  // index in Web::Sites(); -1 = the bookmarks
		std::string page;       // page key, or a live page id ("@here")
		std::string title;      // live pages: the label of the link that opened them
		int         sel = -1;   // selected link (index in g_webLinks), -1 none
		int         scroll = 0; // content pixels scrolled
	};
	WebLoc                                         g_webCur;
	std::vector<WebLoc>                            g_webBack;      // history
	int                                            g_webBookmark = 0;
	int                                            g_signal = -1;  // bars 0..4; -1 = not known yet (shown as full)
	std::string                                    g_signalSource; // Chinese source text, Tr() when shown
	std::map<std::string, std::vector<Web::Block>> g_webLive;      // live pages by id, as last fed
	std::map<std::string, std::string>             g_webVars;      // {name} etc.
	std::set<std::string>                          g_webVisited;   // "site/page" opened online: readable offline
	// links of the last drawn site page, content coordinates (Input moves the selection over them)
	struct WebLinkPos
	{
		int         y = 0, h = 0;
		std::string target, label;
		bool        slider = false;  // a number picker (Web::Kind::kSlider): Left / Right change it
		int         lo = 0, hi = 0;  // its range
		int         value = 0;       // the number it shows
	};
	std::vector<WebLinkPos> g_webLinks;
	int                     g_webContentH = 0, g_webViewH = 1;
	std::string             g_webDrawnKey;  // page g_webLinks belongs to
	// start page: favourites (favorites.tsv next to the web folder) and the pages opened this session
	struct WebFav
	{
		WebLoc      loc;
		std::string title;
	};
	std::vector<WebFav> g_webFavs;
	std::vector<WebFav> g_webRecent;   // newest first
	std::string         g_webFavFile;  // UTF-8 path
	// on-screen keyboard: SolSearch ("#search") or a site's own search ("#kbd:<site>:<page prefix>")
	struct Kbd
	{
		bool        open = false;
		std::string text;
		int         row = 1, col = 0;
		std::string site = "search", prefix = "@search:";  // the results page: site, page id = prefix + query
		const char* title = "星搜：";                       // results page title (source text) before the query
	};
	Kbd g_kbd;
	int g_webPopup = -1;    // index in Web::Ads() shown as a pop-up, -1 none
	int g_webPopupSel = 0;  // pop-up button: 0 open the ad page, 1 close
	int g_webOpens = 0;     // forum pages opened since the last pop-up ad
	constexpr float kPopupChance = 0.02f;  // chance that opening a forum page shows a pop-up ad
	// slider values by "page key#link index"; a slider not in here shows its start value
	std::map<std::string, int> g_webSliders;
	int                        g_sliderStreak = 0;  // Left / Right presses in a row on a slider (faster steps)
	std::chrono::steady_clock::time_point g_sliderLast{};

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
	struct IRect
	{
		int x = 0, y = 0, w = 0, h = 0;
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
	IRect            g_tiles[kBuiltinApps + kMaxExtApps]{};  // home tiles of the last drawn home screen (safe-area coordinates)
	float            g_fade = 1.0f;       // screen brightness factor of the last composite (kWake)
	bool             g_bannerWasOn = false;

	constexpr float kBannerIn = 0.45f, kBannerOut = 0.3f;  // seconds

	// critically damped spring, normalised so it settles at t = 1 (the feel of UIKit's default spring)
	float Spring(float a_t)
	{
		if (a_t <= 0) return 0;
		if (a_t >= 1) return 1;
		const float w = 7.0f * a_t;
		return std::min(1.0f, (1.0f - (1.0f + w) * std::exp(-w)) / 0.99271f);
	}

	// under-damped spring (damping 0.75, ~3% overshoot) for the banner drop
	float SpringBouncy(float a_t)
	{
		if (a_t <= 0) return 0;
		if (a_t >= 1) return 1;
		constexpr float z = 0.75f, w = 10.0f;
		const float     wd = w * std::sqrt(1 - z * z);
		return 1.0f - std::exp(-z * w * a_t) * (std::cos(wd * a_t) + z / std::sqrt(1 - z * z) * std::sin(wd * a_t));
	}

	int Depth(int a_page);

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
	struct FRect
	{
		float x = 0, y = 0, w = 0, h = 0;
	};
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

	// the box covers most of the item: draw it in the selected colours
	bool Covered(const FRect& a_box, int x, int y, int w, int h)
	{
		const float ix = std::max(0.0f, std::min(a_box.x + a_box.w, float(x + w)) - std::max(a_box.x, float(x)));
		const float iy = std::max(0.0f, std::min(a_box.y + a_box.h, float(y + h)) - std::max(a_box.y, float(y)));
		return w > 0 && h > 0 && ix * iy > 0.5f * float(w) * float(h);
	}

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
	constexpr float kScrollSeconds = 0.3f;

	void ListArea(int a_top, int a_bottom)
	{
		g_rows.top = a_top;
		g_rows.bottom = a_bottom;
	}
	void RowMark(int a_index, int a_y) { g_rows.items.emplace_back(a_index, a_y); }

	// ---- shared chrome ----
	int Pad(const Canvas& c) { return int(c.w * 0.05f); }

	void ClockText(const State& s, char (&a_out)[16])
	{
		const int hh = int(s.hour) % 24;
		const int mm = int((s.hour - std::floor(s.hour)) * 60.0f) % 60;
		std::snprintf(a_out, sizeof(a_out), "%02d:%02d", hh, mm);
	}

	const char* PromptKey(const char* a_key);  // below: key label as shown (A / B while the controller is in use)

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

	// status bar: time left, network + signal + battery right, thin rule below; returns the y under it
	int StatusBar(Canvas& c, const State& s)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float f = std::max(14.0f, H * 0.04f);
		const int   y = int(H * 0.018f);
		char        clock[16];
		ClockText(s, clock);
		Text(c, pad, y, clock, f, kText);
		int afterClock = pad + TextWidth(clock, f) + int(f * 0.6f);
		if (g_unread > 0) {  // unread messages: envelope + count after the clock
			const int mx = pad + TextWidth(clock, f) + int(f * 0.6f);
			char      cnt[8];
			std::snprintf(cnt, sizeof(cnt), "%d", std::min(g_unread, 99));
			afterClock = mx + int(f * 0.66f * 1.35f) + int(f * 0.25f) + TextWidth(cnt, f * 0.85f) + int(f * 0.6f);
			const int my = y + int(f * 0.2f), mh = int(f * 0.66f), mw = int(mh * 1.35f);
			Rect(c, mx, my, mw, mh, kGold);
			char n[8];
			std::snprintf(n, sizeof(n), "%d", std::min(g_unread, 99));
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
		const Rgb bc = g_battery <= 20 ? kWarn : kText;
		Frame(c, bx, by, bw, bh, 2, kText);
		Rect(c, bx + 4, by + 4, std::max(g_battery > 0 ? 2 : 0, int((bw - 8) * std::clamp(g_battery, 0, 100) / 100.0f)), bh - 8, bc);
		Rect(c, bx + bw, by + bh / 4, 3, bh / 2, kText);
		const int sx = bx - int(f * 1.7f);
		const int bars = std::max(0, g_signal);
		for (int i = 0; i < 4; ++i) {
			const int h = int(bh * (0.3f + 0.233f * i));
			Rect(c, sx + i * int(f * 0.3f), by + bh - h, std::max(2, int(f * 0.17f)), h, i < bars ? kText : kLine);
		}
		const char* net = g_signal < 0 ? Tr("搜索中…") : bars == 0 ? Tr("无服务") : Tr("星联");
		const int   netX = sx - TextWidth(net, f * 0.85f) - int(f * 0.45f);
		Text(c, netX, y + int(f * 0.06f), net, f * 0.85f, kDim);

		// Camera page: its button prompts sit in the status bar, between the clock and the carrier (the bottom of the
		// screen is behind the hand in the photo pose); right-aligned, shrunk to fit
		if (s.page == kCameraPage) {
			struct KeyLabel
			{
				const char* key;
				const char* label;
			};
			const KeyLabel items[] = { { PromptKey("Enter"), Tr("拍照") }, { PromptKey("←→"), Tr("变焦") }, { PromptKey("↓"), Tr("滤镜") },
				                           { PromptKey(Tr("退格")), Tr("返回") } };
			const int      left = afterIcons + int(f * 0.4f), right = netX - int(f * 0.8f);
			float          pf = f * 0.8f;
			auto           width = [&](float a_f) {
                int w = 0;
                for (const auto& it : items) {
                    w += TextWidth(it.key, a_f * 0.85f) + int(a_f * 0.8f) + int(a_f * 0.35f) + TextWidth(it.label, a_f) + int(a_f * 0.9f);
                }
                return w - int(a_f * 0.9f);
			};
			while (pf > 8.0f && width(pf) > right - left) pf *= 0.94f;
			if (right - left > 20) {
				int       x = right;
				const int boxH = int(pf * 1.4f);
				const int by = y + int(f * 0.55f) - boxH / 2;
				for (int i = int(std::size(items)) - 1; i >= 0; --i) {
					x -= TextWidth(items[i].label, pf);
					Text(c, x, by + int(pf * 0.18f), items[i].label, pf, kText);
					const int kw = TextWidth(items[i].key, pf * 0.85f) + int(pf * 0.8f);
					x -= kw + int(pf * 0.35f);
					KeyCap(c, x, by, kw, boxH, items[i].key, pf * 0.85f, int(pf * 0.4f), int(pf * 0.26f));
					x -= int(pf * 0.9f);
				}
			}
		}
		const int line = y + int(f * 1.45f);
		Rect(c, pad, line, c.w - 2 * pad, 1, kLine);
		return line + 1;
	}

	// page title with the stripe badge and a rule; optional right-aligned note; returns where content starts
	int Header(Canvas& c, int a_y, const char* a_title, const char* a_note = nullptr)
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

	struct Prompt
	{
		const char* key;
		const char* label;
	};

	// button prompts along the bottom, right-aligned like the game's ([Enter] Select); returns the bar's top y
	// a_top < 0: bar along the bottom, returns its top y; a_top >= 0: bar starting at a_top (rule below it), returns
	// the y under it
	std::atomic_bool g_padPrompts{ false };  // last navigation came from the controller

	// key label as shown: the controller's button when the pad is in use
	const char* PromptKey(const char* a_key)
	{
		if (!g_padPrompts.load()) return a_key;
		const std::string_view k = a_key;
		if (k == "Enter") return "A";
		if (k == Tr("退格") || k == "退格") return "B";
		return a_key;  // arrows stay (D-pad)
	}

	int Prompts(Canvas& c, std::initializer_list<Prompt> a_list, int a_top = -1)
	{
		std::vector<Prompt> a_items(a_list);
		for (auto& p : a_items) p.key = PromptKey(p.key);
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
			x -= int(f * 1.1f);
		}
		return atTop ? top + barH : top;
	}

	void DrawHome(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   bottom = Prompts(c, { { "←→", Tr("选择") }, { "Enter", Tr("打开") } });

		// big clock, date, stripe badge
		char clock[16];
		ClockText(s, clock);
		// four rows of apps (portrait, 13 apps): a smaller clock leaves the tiles room
		const int   nApps = AppCount();
		const bool  fourRows = !(W > H * 1.3f) && nApps > 12;
		const float clockF = std::min(H * (fourRows ? 0.13f : 0.17f), W * 0.24f);
		const int   cy = a_y + int(H * 0.02f);
		Text(c, pad, cy, clock, clockF, kText);
		const int bw = std::max(4, int(H * 0.014f)), gap = std::max(2, bw / 2);
		Stripes(c, c.w - pad - 4 * bw - 3 * gap, cy + int(clockF * 0.28f), bw, int(clockF * 0.72f), gap);
		char date[64];
		std::snprintf(date, sizeof(date), "%s", Lang::Date(s.year, s.month, s.day).c_str());
		const float dateF = std::max(13.0f, H * 0.042f);
		const int   dy = cy + int(clockF * 1.08f);
		Text(c, pad, dy, date, dateF, kDim);
		const int rule = dy + int(dateF * 1.6f);
		Rect(c, pad, rule, c.w - 2 * pad, 1, kLine);

		// app tiles: 4 x 2, sharp corners; the selection is filled white with dark content
		const int   cols = W > H * 1.3f ? 8 : 4;
		g_homeCols = cols;  // Input moves Up / Down by a row of this grid
		const int   rows = (nApps + cols - 1) / cols;
		const float labelF = std::max(11.0f, H * 0.034f);
		const int   labelH = int(labelF * 1.7f);
		const int   gapX = int(W * 0.025f), gapY = int(H * 0.02f);
		const int   gridTop = rule + int(H * 0.03f);
		const int   byWidth = (c.w - 2 * pad - (cols - 1) * gapX) / cols;
		const int   byHeight = (bottom - gridTop - int(H * 0.02f) - rows * labelH - (rows - 1) * gapY) / rows;
		const int   tile = std::max(16, std::min(byWidth, byHeight));
		// columns spread over the width, so labels have room when the tiles are height-limited
		const int   pitch = (c.w - 2 * pad + gapX) / cols;
		const int   gx = pad + (pitch - gapX - tile) / 2;
		// tiles first, then the (moving) selection box over them, then icons and labels
		for (int i = 0; i < nApps; ++i) {
			const int col = i % cols, row = i / cols;
			const int x = gx + col * pitch;
			const int y = gridTop + row * (tile + labelH + gapY);
			g_tiles[i] = { x, y, tile, tile };
			Rect(c, x, y, tile, tile, kPanel, 0.9f);
			Frame(c, x, y, tile, tile, 1, kLine);
		}
		const FRect box = SelBox(kHome, g_tiles[std::clamp(s.homeSel, 0, nApps - 1)]);
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		for (int i = 0; i < nApps; ++i) {
			const App   a = AppAt(i);
			const int   x = g_tiles[i].x, y = g_tiles[i].y;
			const bool  sel = Covered(box, x, y, tile, tile);
			const Rgb   fg = sel ? kSelText : kText;
			if (a.icon && HasIcon(a.icon)) {
				Icon(c, x + tile / 2, y + tile / 2, a.icon, tile * 0.58f, fg);  // big glyph, same tile
			} else {
				TextCentered(c, x + tile / 2, y + tile / 2 - int(tile * 0.32f), a.glyph, tile * 0.56f, fg);  // same size as the icons
			}
			// shrink a label that is wider than its column (English names)
			float lf = labelF;
			while (lf > 8.0f && TextWidth(Tr(a.label), lf) > pitch - std::max(4, gapX / 2)) lf *= 0.94f;
			TextCentered(c, x + tile / 2, y + tile + int(labelF * 0.3f) + int((labelF - lf) * 0.5f), Tr(a.label), lf, sel ? kText : kDim);
			// unread badge on the Messages tile; external apps set their own
			const int badge = i == kAppMessages ? g_unread : i >= kBuiltinApps ? g_ext[std::size_t(i - kBuiltinApps)].badge : 0;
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

	void DrawSettings(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr("调整") }, { Tr("退格"), Tr("返回") } });
		int         y = Header(c, a_y, Tr("设置"));
		const int   rowH = int(H * 0.095f);
		const float f = std::max(13.0f, H * 0.044f);
		char        bright[16];
		std::snprintf(bright, sizeof(bright), "%d%%", s.brightness);
		const char* labels[kSettingsRows] = { Tr("屏幕亮度"), Tr("打开手机"), Tr("按键音效"), Tr("手柄震动"), Lang::English() ? "Language" : "语言 / Language",
			Tr("手柄打开"), Tr("电池消耗") };
		const char* values[kSettingsRows] = { bright, kOpenKeys[s.openKey].name, s.sound ? Tr("开") : Tr("关"), s.vibration ? Tr("开") : Tr("关"),
			Lang::ModeName(s.language), Tr(Gamepad::OpenName(Gamepad::Open(s.padOpen))), Tr(kBatteryModes[std::clamp(s.battery, 0, 2)]) };
		const FRect box = SelBox(kSettingsPage, { pad, y + s.setSel * rowH, c.w - 2 * pad, rowH - 2 });
		for (int i = 0; i < kSettingsRows; ++i) {
			if (!Covered(box, pad, y + i * rowH, c.w - 2 * pad, rowH - 2)) {
				Rect(c, pad, y + i * rowH + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
			}
		}
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		for (int i = 0; i < kSettingsRows; ++i) {
			const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
			const int  ty = y + rowH / 2 - int(f * 0.62f);
			const Rgb  fg = sel ? kSelText : kText;
			Text(c, pad + int(W * 0.03f), ty, labels[i], f, fg);
			char val[40];
			std::snprintf(val, sizeof(val), sel ? "‹  %s  ›" : "%s", values[i]);
			Text(c, c.w - pad - int(W * 0.03f) - TextWidth(val, f), ty, val, f, sel ? kSelText : kDim);
			y += rowH;
		}
	}

	// live viewfinder (frames from camera.cpp), shutter, toast after a photo
	void DrawCamera(Canvas& c, const State&, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const float f = std::max(12.0f, H * 0.034f);
		// the button prompts are in the status bar (StatusBar); the bottom of the screen is behind the hand
		const int   bottom = c.h - int(H * 0.02f);
		const int   d = int(std::min(W * 0.16f, H * 0.1f));  // shutter size
		const int   vx = int(W * 0.03f), vy = a_y + int(H * 0.015f);
		const int   vw = c.w - 2 * vx, vh = bottom - vy - d - int(H * 0.04f);
		g_camW = vw;
		g_camH = vh;
		const auto now = std::chrono::steady_clock::now();
		{
			std::lock_guard lk(g_camLock);
			if (g_camFrameW == vw && g_camFrameH == vh && !g_camFrame.empty()) {
				for (int y = 0; y < vh; ++y) {
					if (vy + y >= c.h) break;
					std::memcpy(&c.px[(std::size_t(vy + y) * c.w + vx) * 4], &g_camFrame[std::size_t(y) * vw * 4], std::size_t(vw) * 4);
				}
			} else {
				Rect(c, vx, vy, vw, vh, { 0, 0, 0 });
				TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("取景中…"), f * 1.2f, kDim);
			}
			if (now < g_camFlashUntil) {
				Rect(c, vx, vy, vw, vh, { 255, 255, 255 }, 0.7f);
			}
			const int m = int(W * 0.02f);
			Brackets(c, vx + m, vy + m, vw - 2 * m, vh - 2 * m, int(std::min(vw, vh) * 0.09f), 3, kText);
			if (now < g_camStatusUntil && !g_camStatus.empty()) {
				const int tw = TextWidth(g_camStatus.c_str(), f) + int(f * 1.6f);
				const int ty = vy + vh - int(f * 3.0f);
				Rect(c, c.w / 2 - tw / 2, ty, tw, int(f * 1.8f), kBgTop, 0.8f);
				Rect(c, c.w / 2 - tw / 2, ty, 3, int(f * 1.8f), kStripe[1]);
				TextCentered(c, c.w / 2, ty + int(f * 0.3f), g_camStatus.c_str(), f, kText);
			}
		}
		// shutter: white ring around a white disc
		const int sy = vy + vh + (bottom - vy - vh - d) / 2;
		RoundRect(c, c.w / 2 - d / 2, sy, d, d, d / 2, kText, kText);
		const int ring = std::max(3, d / 14);
		RoundRect(c, c.w / 2 - d / 2 + ring, sy + ring, d - 2 * ring, d - 2 * ring, d / 2 - ring, kBgBottom, kBgBottom);
		const int in = d - 4 * ring;
		RoundRect(c, c.w / 2 - in / 2, sy + (d - in) / 2, in, in, in / 2, kText, kText);
	}

	std::string Fit(const std::string& a_text, float a_px, int a_maxW);

	const char* kGalFilters[] = { "全部", "手机", "拍照模式" };

	// (g_lock held) group g_photos into albums by place: "全部照片", then places (newest first), then "未知位置"
	void BuildAlbums(int a_filter)
	{
		g_albums.clear();
		Album              all{ Tr("全部照片"), "", {} };
		Album              unknown{ Tr("未知位置"), Tr("没有位置记录的照片"), {} };
		std::vector<Album> places;
		for (int i = 0; i < int(g_photos.size()); ++i) {
			const auto& p = g_photos[i];
			if ((a_filter == 1 && p.source != Gallery::Source::kPhone) || (a_filter == 2 && p.source != Gallery::Source::kPhotoMode)) {
				continue;
			}
			all.photos.push_back(i);
			const auto title = p.tagged ? Gallery::PlaceTitle(p.geo) : std::string{};
			if (title.empty()) {
				unknown.photos.push_back(i);
				continue;
			}
			auto it = std::find_if(places.begin(), places.end(), [&](const Album& a) { return a.title == title; });
			if (it == places.end()) {
				places.push_back({ title, p.geo.system, {} });
				it = places.end() - 1;
			}
			it->photos.push_back(i);
		}
		if (all.photos.empty()) {
			return;
		}
		g_albums.push_back(std::move(all));
		for (auto& a : places) g_albums.push_back(std::move(a));
		if (!unknown.photos.empty()) g_albums.push_back(std::move(unknown));
	}

	// (g_lock held) the viewer's list = display paths of the selected album
	void OpenAlbum(const State& s)
	{
		g_galFiles.clear();
		g_galDims.clear();
		if (g_albums.empty()) return;
		for (const int i : g_albums[std::clamp(s.albumSel, 0, int(g_albums.size()) - 1)].photos) {
			g_galFiles.push_back(g_photos[i].display);
			int w = 0, h = 0;
			if (!Gallery::Size(g_photos[i].display, w, h)) w = h = 0;
			g_galDims.emplace_back(w, h);
		}
	}

	void ThumbWorker()
	{
		for (;;) {
			std::wstring path;
			int          width = 0;
			{
				std::unique_lock lk(g_camLock);
				g_thumbCv.wait(lk, [] { return !g_thumbQueue.empty(); });
				path = g_thumbQueue.back();  // the newest request is on screen now
				g_thumbQueue.pop_back();
				width = g_thumbWidth;
			}
			Thumb t;
			if (!Gallery::Load(path, width, width * 3, t.px, t.w, t.h)) t.px.clear();
			{
				std::lock_guard lk(g_camLock);
				g_thumbPending.erase(path);
				if (width == g_thumbWidth) {
					if (g_thumbs.size() > 240) g_thumbs.clear();  // simple bound: about 240 x 50 KB
					g_thumbs[path] = std::move(t);
				}
			}
			++g_camSeq;
		}
	}

	// (g_camLock held) the thumbnail of a_path, or nullptr after queueing it
	const Thumb* ThumbFor(const std::wstring& a_path, int a_width)
	{
		if (a_width != g_thumbWidth) {
			g_thumbs.clear();
			g_thumbQueue.clear();
			g_thumbPending.clear();
			g_thumbWidth = a_width;
		}
		if (const auto it = g_thumbs.find(a_path); it != g_thumbs.end()) return &it->second;
		if (g_thumbPending.insert(a_path).second) {
			g_thumbQueue.push_back(a_path);
			if (!g_thumbWorker) {
				g_thumbWorker = true;
				std::thread(ThumbWorker).detach();
			}
			g_thumbCv.notify_one();
		}
		return nullptr;
	}

	void ReloadPhotos(int a_filter)
	{
		g_photos = Gallery::List();
		BuildAlbums(a_filter);
	}

	// album list: place, star system, photo count
	void DrawAlbums(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   n = int(g_albums.size());
		const int   bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr(kGalFilters[s.galFilter]) }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
		char        note[32];
		std::snprintf(note, sizeof(note), Tr("%d 张"), n ? int(g_albums[0].photos.size()) : 0);
		int         y = Header(c, a_y, Tr("相册"), note);
		const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
		if (!n) {
			TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("还没有照片"), std::max(16.0f, H * 0.05f), kText);
			TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("手机相机或拍照模式拍的照片会出现在这里"), sf, kDim);
			return;
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.03f);
		const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
		const int sel = std::clamp(s.albumSel, 0, n - 1);
		// keep the selection visible
		const int visible = std::max(1, (limit - y) / rowH);
		const int first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
		ListArea(y, limit + 2);
		const FRect box = SelBox(kGalleryPage, { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
		for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
			if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
		}
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
			const auto& a = g_albums[i];
			const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
			RowMark(i, y);
			const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
			// pin mark for place albums
			const bool place = i > 0 && a.title != Tr("未知位置");
			int        tx = pad + inner;
			if (place) {
				Rect(c, tx, y + int(f * 0.3f), int(f * 0.28f), int(f * 0.75f), on ? kSelText : kStripe[1]);
				tx += int(f * 0.6f);
			}
			char count[16];
			std::snprintf(count, sizeof(count), "%d", int(a.photos.size()));
			const int cw = TextWidth(count, f);
			Text(c, tx, y + int(H * 0.008f), Fit(a.title, f, c.w - pad - inner - tx - cw - inner).c_str(), f, fg);
			Text(c, c.w - pad - inner - cw, y + int(H * 0.008f), count, f, dim);
			const std::string sub = i == 0 ? std::string(Tr(kGalFilters[s.galFilter])) + Tr("照片") : (a.sub.empty() ? "—" : a.sub);
			Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, dim);
			y += rowH;
		}
	}

	// one photo of the open album; decoded on a worker thread
	void DrawPhoto(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const float f = std::max(12.0f, H * 0.034f);
		const int   n = int(g_galFiles.size());
		const bool  confirm = s.galConfirm;
		const int   bottom = n ? Prompts(c, { { "←→", Tr("翻看") }, { "Enter", confirm ? Tr("确认删除") : Tr("删除") }, { Tr("退格"), Tr("返回") } }) :
		                         Prompts(c, { { Tr("退格"), Tr("返回") } });
		if (!n || g_albums.empty()) {
			const int y = Header(c, a_y, Tr("相册"));
			TextCentered(c, c.w / 2, y + int(H * 0.15f), Tr("这个相册是空的"), std::max(16.0f, H * 0.05f), kText);
			return;
		}
		const auto& album = g_albums[std::clamp(s.albumSel, 0, int(g_albums.size()) - 1)];
		const int   idx = std::clamp(s.galIndex, 0, n - 1);
		const auto& path = g_galFiles[idx];
		const auto& photo = g_photos[album.photos[std::clamp(idx, 0, int(album.photos.size()) - 1)]];
		const int   infoH = int(f * 4.4f);
		const int   vx = int(W * 0.03f), vy = a_y + int(H * 0.02f);
		const int   vw = c.w - 2 * vx, vh = bottom - vy - infoH - int(H * 0.015f);
		Rect(c, vx, vy, vw, vh, { 0, 0, 0 }, 0.85f);
		{
			std::lock_guard lk(g_camLock);
			const bool current = g_galImgPath == path && g_galImgMaxW == vw && g_galImgMaxH == vh;
			if (current && !g_galLoading) {
				if (g_galImg.empty()) {
					TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("无法打开"), f * 1.2f, kWarn);
				} else {
					const int ox = vx + (vw - g_galImgW) / 2, oy = vy + (vh - g_galImgH) / 2;
					for (int y = 0; y < g_galImgH && oy + y < c.h; ++y) {
						std::memcpy(&c.px[(std::size_t(oy + y) * c.w + ox) * 4], &g_galImg[std::size_t(y) * g_galImgW * 4],
							std::size_t(g_galImgW) * 4);
					}
				}
			} else {
				TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("加载中…"), f * 1.2f, kDim);
				if (!g_galLoading) {
					g_galLoading = true;
					g_galImgPath = path;
					g_galImgMaxW = vw;
					g_galImgMaxH = vh;
					std::thread([path, vw, vh] {
						std::vector<std::uint8_t> px;
						int                       w = 0, h = 0;
						if (!Gallery::Load(path, vw, vh, px, w, h)) {
							px.clear();
						}
						{
							std::lock_guard lk2(g_camLock);
							if (g_galImgPath == path) {
								g_galImg = std::move(px);
								g_galImgW = w;
								g_galImgH = h;
							}
							g_galLoading = false;
						}
						++g_camSeq;  // redraw (also starts the next load if the selection moved meanwhile)
					}).detach();
				}
			}
		}
		Brackets(c, vx, vy, vw, vh, int(std::min(vw, vh) * 0.08f), 3, kText);
		// source badge on the photo
		const char* src = photo.source == Gallery::Source::kPhone ? Tr("手机") : Tr("拍照模式");
		const int   bw = TextWidth(src, f * 0.8f) + int(f * 0.8f);
		Rect(c, vx + int(f * 0.5f), vy + int(f * 0.5f), bw, int(f * 1.3f), kBgTop, 0.8f);
		Text(c, vx + int(f * 0.9f), vy + int(f * 0.62f), src, f * 0.8f, kText);
		// info: counter + time, then place (the album key) and GPS
		const int pad = vx;
		int       ty = vy + vh + int(H * 0.012f);
		char      count[32];
		std::snprintf(count, sizeof(count), "%02d / %02d", idx + 1, n);
		Text(c, pad, ty, count, f, kText);
		if (confirm) {
			const char* warn = Tr("再按 Enter 删除（移到回收站）");
			Text(c, c.w - pad - TextWidth(warn, f), ty, warn, f, kWarn);
		} else {
			const auto& cap = photo.tagged && !photo.geo.date.empty() ? photo.geo.date : photo.caption;
			Text(c, c.w - pad - TextWidth(cap.c_str(), f), ty, cap.c_str(), f, kDim);
		}
		ty += int(f * 1.45f);
		const auto place = photo.tagged ? Gallery::PlaceTitle(photo.geo) : std::string{};
		std::string where = place.empty() ? Tr("位置未知") : place;
		if (photo.tagged && !photo.geo.system.empty()) where += Tr("，") + photo.geo.system;
		Rect(c, pad, ty + int(f * 0.25f), int(f * 0.28f), int(f * 0.8f), place.empty() ? kDim : kStripe[1]);
		Text(c, pad + int(f * 0.6f), ty, Fit(where, f, c.w - 2 * pad - int(f * 0.6f)).c_str(), f, place.empty() ? kDim : kText);
		ty += int(f * 1.4f);
		const auto gps = photo.tagged ? Gallery::GpsText(photo.geo) : std::string{};
		Text(c, pad + int(f * 0.6f), ty, gps.empty() ? Tr("GPS 无信号") : ("GPS  " + gps).c_str(), f * 0.85f, kDim);
	}

	// day of a photo for the grid's section headers: in-game date when tagged, else the real-world capture date
	std::string DayOf(const Gallery::Photo& a_p)
	{
		if (a_p.tagged && !a_p.geo.date.empty()) {
			const auto sp = a_p.geo.date.rfind(' ');  // "<date> 14:05"
			return sp == std::string::npos ? a_p.geo.date : a_p.geo.date.substr(0, sp);
		}
		return a_p.caption.size() >= 10 ? a_p.caption.substr(0, 10) : std::string(Tr("未知日期"));
	}

	// one album as a masonry grid: newest first, a header for each day, each photo in the shorter column at its own
	// aspect; the selection frame slides and the list scrolls smoothly to keep it in view
	void DrawGrid(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   n = int(g_galFiles.size());
		const int   bottom = n ? Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("查看") }, { Tr("退格"), Tr("返回") } }) :
		                         Prompts(c, { { Tr("退格"), Tr("返回") } });
		if (!n || g_albums.empty()) {
			const int y = Header(c, a_y, Tr("相册"));
			TextCentered(c, c.w / 2, y + int(H * 0.15f), Tr("这个相册是空的"), std::max(16.0f, H * 0.05f), kText);
			return;
		}
		const auto& album = g_albums[std::clamp(s.albumSel, 0, int(g_albums.size()) - 1)];
		char        note[32];
		std::snprintf(note, sizeof(note), Tr("%d 张"), n);
		const float tf = std::max(18.0f, H * 0.062f);
		const int   top = Header(c, a_y, Fit(album.title, tf, int(c.w * 0.62f)).c_str(), note);
		const int   viewH = std::max(1, bottom - int(H * 0.01f) - top);
		// layout (content coordinates)
		const int   cols = W > H ? 3 : 2;
		const int   gap = std::max(4, int(W * 0.02f));
		const int   colW = (c.w - 2 * pad - (cols - 1) * gap) / cols;
		const float hf = std::max(11.0f, H * 0.032f);
		const int   headH = int(hf * 1.8f);
		struct Head
		{
			int         y;
			std::string text;
		};
		std::vector<Head> heads;
		std::vector<int>  colY(std::size_t(cols), 0);
		g_gridItems.assign(std::size_t(n), {});
		std::string day;
		for (int i = 0; i < n && i < int(album.photos.size()); ++i) {
			const auto& p = g_photos[album.photos[i]];
			const auto  d = DayOf(p);
			if (i == 0 || d != day) {  // new day: below every column
				day = d;
				int y0 = *std::max_element(colY.begin(), colY.end());
				if (i > 0) y0 += gap;
				heads.push_back({ y0, d });
				std::fill(colY.begin(), colY.end(), y0 + headH);
			}
			const auto [pw, ph] = i < int(g_galDims.size()) ? g_galDims[i] : std::pair<int, int>{ 0, 0 };
			const float aspect = pw > 0 && ph > 0 ? float(ph) / float(pw) : 0.5625f;
			const int   h = std::clamp(int(colW * aspect), colW / 2, colW * 2);
			const int   col = int(std::min_element(colY.begin(), colY.end()) - colY.begin());
			g_gridItems[i] = { pad + col * (colW + gap), colY[col], colW, h };
			colY[col] += h + gap;
		}
		const int total = *std::max_element(colY.begin(), colY.end());
		// scroll: keep the selection (and its day header) in view
		const int   sel = std::clamp(s.galIndex, 0, n - 1);
		const auto& si = g_gridItems[sel];
		const float maxScroll = float(std::max(0, total - viewH));
		float       target = g_gridReset ? 0.0f : g_gridTo;
		if (si.y - headH < target) target = float(si.y - headH);
		if (si.y + si.h + gap > target + viewH) target = float(si.y + si.h + gap - viewH);
		target = std::clamp(target, 0.0f, maxScroll);
		const auto now = std::chrono::steady_clock::now();
		float      scroll = target;
		if (g_gridReset) {
			g_gridReset = false;
			g_gridTo = g_gridFrom = target;
			g_gridAnim = false;
		} else {
			float cur = g_gridTo;
			if (g_gridAnim) {
				const float t = std::chrono::duration<float>(now - g_gridStart).count() / kScrollSeconds;
				cur = t >= 1.0f ? g_gridTo : g_gridFrom + (g_gridTo - g_gridFrom) * Spring(t);
				if (t >= 1.0f) g_gridAnim = false;
			}
			if (target != g_gridTo) {
				g_gridFrom = cur;
				g_gridTo = target;
				g_gridStart = now;
				g_gridAnim = true;
			}
			scroll = cur;
		}
		g_selMoving = g_selMoving || g_gridAnim;
		const int oy = top - int(std::lround(scroll));
		c.clipY0 = top;
		c.clipY1 = top + viewH;
		for (const auto& h : heads) {
			if (oy + h.y > top + viewH || oy + h.y + headH < top) continue;
			Text(c, pad, oy + h.y + int(hf * 0.2f), h.text.c_str(), hf, kStripe[1]);
			const int tw = TextWidth(h.text.c_str(), hf) + int(hf * 0.6f);
			Rect(c, pad + tw, oy + h.y + int(hf * 0.82f), c.w - 2 * pad - tw, 1, kLine);
		}
		{
			std::lock_guard lk(g_camLock);
			for (int i = 0; i < n; ++i) {
				const auto& it = g_gridItems[i];
				const int   y = oy + it.y;
				if (y > top + viewH || y + it.h < top) continue;
				Rect(c, it.x, y, it.w, it.h, kPanel);
				const Thumb* t = ThumbFor(g_galFiles[i], colW);
				if (!t || t->px.empty()) {
					if (t) TextCentered(c, it.x + it.w / 2, y + it.h / 2 - int(hf * 0.6f), "×", hf, kDim);
					continue;
				}
				// centre the decoded picture in the tile (cropped when the tile is shorter)
				const int dx = it.x + (it.w - t->w) / 2, dy = y + (it.h - t->h) / 2;
				const int x0 = std::max(it.x, dx), x1 = std::min({ it.x + it.w, dx + t->w, c.w });
				const int y0 = std::max({ y, dy, top, 0 }), y1 = std::min({ y + it.h, dy + t->h, top + viewH, c.h });
				for (int yy = y0; yy < y1 && x1 > x0; ++yy) {
					std::memcpy(&c.px[(std::size_t(yy) * c.w + x0) * 4], &t->px[(std::size_t(yy - dy) * t->w + (x0 - dx)) * 4],
						std::size_t(x1 - x0) * 4);
				}
			}
		}
		// selection frame (content coordinates, so it does not lag behind the scroll)
		const FRect box = SelBox(kGridPage, { si.x, si.y, si.w, si.h });
		const int   b = std::max(3, int(W * 0.006f));
		Frame(c, int(std::lround(box.x)) - b, oy + int(std::lround(box.y)) - b, int(std::lround(box.w)) + 2 * b,
			int(std::lround(box.h)) + 2 * b, b, kSelBg);
		c.clipY0 = 0;
		c.clipY1 = 1 << 30;
		// scroll bar
		if (total > viewH) {
			const int bh = std::max(int(H * 0.04f), viewH * viewH / total);
			const int by = top + int((viewH - bh) * (scroll / std::max(1.0f, maxScroll)));
			Rect(c, c.w - pad / 2 - 1, by, 2, bh, kDim, 0.8f);
		}
	}

	void DrawQuests(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const float nameF = std::max(13.0f, H * 0.044f);
		const float objF = std::max(11.0f, H * 0.035f);
		const bool  any = g_questsLoaded && !g_quests.empty();
		const int   selIdx = any ? std::clamp(s.questScroll, 0, int(g_quests.size()) - 1) : 0;
		const int   bottom = any ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("详情") }, { Tr("退格"), Tr("返回") } }) :
		                           Prompts(c, { { Tr("退格"), Tr("返回") } });
		char        note[32] = "";
		if (any) {
			std::snprintf(note, sizeof(note), "%d / %d", selIdx + 1, int(g_quests.size()));
		}
		int y = Header(c, a_y, Tr("任务"), any ? note : nullptr);
		if (!g_questsLoaded) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), nameF, kDim);
			return;
		}
		if (g_quests.empty()) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有进行中的任务"), nameF, kDim);
			return;
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.025f);  // text inset inside the selection block
		const int n = int(g_quests.size());
		// layout of every quest: section header (where the type changes), wrapped name and objectives
		struct Block
		{
			bool                                  header = false;
			std::vector<std::string>              name;
			std::vector<std::vector<std::string>> obj;
			int                                   h = 0;  // name + objectives
		};
		std::vector<Block> blocks(static_cast<std::size_t>(n));  // not std::size_t(n): that parses as a function declaration
		for (int i = 0; i < n; ++i) {
			const auto& q = g_quests[i];
			auto&       b = blocks[i];
			b.name = Wrap(q.tracked ? "◆ " + q.name : q.name, nameF, c.w - 2 * pad - 2 * inner);
			b.h = int(nameF * 1.3f) * int(b.name.size());
			for (const auto& o : q.objectives) {
				b.obj.push_back(Wrap(o, objF, c.w - 2 * pad - 2 * inner - int(objF * 1.2f)));
				b.h += int(objF * 1.3f) * int(b.obj.back().size());
			}
		}
		const int headerH = int(objF * 1.6f), gapH = int(H * 0.028f);
		auto hasHeader = [&](int i, int a_first) { return !g_quests[i].group.empty() && (i == a_first || g_quests[i].group != g_quests[i - 1].group); };
		// first quest shown: keep the previous one, scroll only as far as needed to show the selected quest whole
		int first = std::clamp(g_questFirst, 0, selIdx);
		for (;;) {
			int h = 0;
			for (int i = first; i <= selIdx; ++i) h += (hasHeader(i, first) ? headerH : 0) + blocks[i].h + (i < selIdx ? gapH : 0);
			if (first >= selIdx || y + h <= limit) break;
			++first;
		}
		g_questFirst = first;
		// the selection box (slides between quests)
		int selY = y;
		for (int i = first; i < selIdx; ++i) selY += (hasHeader(i, first) ? headerH : 0) + blocks[i].h + gapH;
		selY += hasHeader(selIdx, first) ? headerH : 0;
		const FRect box = SelBox(kQuestsPage, { pad, selY - int(H * 0.008f), c.w - 2 * pad,
		                                          std::min(blocks[selIdx].h, limit - selY) + int(H * 0.016f) });
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		int shown = 0;
		ListArea(y - int(H * 0.008f), limit + int(H * 0.008f));
		for (int i = first; i < n; ++i) {
			const auto& q = g_quests[i];
			RowMark(i, y);
			// section header at the top of the page and wherever the quest type changes
			if (hasHeader(i, first)) {
				if (shown > 0 && y + int(objF * 1.8f) + int(nameF * 1.3f) > limit) {
					break;
				}
				Text(c, pad, y, q.group.c_str(), objF * 0.92f, kStripe[1]);
				const int gw = TextWidth(q.group.c_str(), objF * 0.92f) + int(objF * 0.6f);
				Rect(c, pad + gw, y + int(objF * 0.62f), c.w - 2 * pad - gw, 1, kLine);
				y += headerH;
			}
			const auto& nameLines = blocks[i].name;
			const auto& objLines = blocks[i].obj;
			const int   blockH = blocks[i].h;
			if (shown > 0 && y + int(nameF * 1.3f) * int(nameLines.size()) > limit) {
				break;
			}
			const bool sel = Covered(box, pad, y - int(H * 0.008f), c.w - 2 * pad, std::min(blockH, limit - y) + int(H * 0.016f));
			const Rgb nameColor = sel ? kSelText : (q.tracked ? kGold : kText);
			const Rgb objColor = sel ? Rgb{ 70, 76, 84 } : kDim;
			for (const auto& l : nameLines) {
				Text(c, pad + inner, y, l.c_str(), nameF, nameColor);
				y += int(nameF * 1.3f);
			}
			for (const auto& lines : objLines) {
				for (std::size_t k = 0; k < lines.size(); ++k) {
					if (y + int(objF * 1.3f) > limit) break;
					if (k == 0) Text(c, pad + inner, y, "·", objF, objColor);
					Text(c, pad + inner + int(objF * 1.2f), y, lines[k].c_str(), objF, objColor);
					y += int(objF * 1.3f);
				}
			}
			y += int(H * 0.028f);
			++shown;
			if (y > limit) break;
		}
	}

	// first wrapped line, with "…" when the text is longer
	std::string Fit(const std::string& a_text, float a_px, int a_maxW)
	{
		const auto lines = Wrap(a_text, a_px, a_maxW - TextWidth("…", a_px));
		if (lines.empty()) return {};
		return lines.size() > 1 ? lines[0] + "…" : lines[0];
	}

	// one quest: name, tracking, every displayed objective (open box = in progress, check = done, cross = failed)
	void DrawQuestDetail(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float nameF = std::max(15.0f, H * 0.05f);
		const float objF = std::max(11.0f, H * 0.037f);
		if (g_quests.empty()) {
			Prompts(c, { { Tr("退格"), Tr("返回") } });
			const int y = Header(c, a_y, Tr("任务详情"));
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有进行中的任务"), nameF * 0.85f, kDim);
			return;
		}
		const auto& q = g_quests[std::clamp(s.questScroll, 0, int(g_quests.size()) - 1)];
		const int   bottom = Prompts(c, { { "↑↓", Tr("滚动") }, { "Enter", q.tracked ? Tr("取消追踪") : Tr("追踪") }, { Tr("退格"), Tr("返回") } });
		int         y = Header(c, a_y, Tr("任务详情"), q.group.c_str());
		for (const auto& l : Wrap(q.name, nameF, c.w - 2 * pad)) {
			Text(c, pad, y, l.c_str(), nameF, q.tracked ? kGold : kText);
			y += int(nameF * 1.3f);
		}
		Text(c, pad, y + int(objF * 0.2f), q.tracked ? Tr("◆ 正在追踪") : Tr("未追踪"), objF, q.tracked ? kGold : kDim);
		y += int(objF * 1.9f);
		Rect(c, pad, y, c.w - 2 * pad, 1, kLine);
		y += int(H * 0.02f);
		const int limit = bottom - int(H * 0.01f);
		const int indent = int(objF * 1.6f);
		const int n = int(q.details.size());
		ListArea(y, limit);
		for (int i = std::clamp(s.detailScroll, 0, std::max(0, n - 1)); i < n; ++i) {
			const auto& o = q.details[i];
			RowMark(i, y);
			if (y + int(objF * 1.3f) > limit) break;
			const Rgb col = o.state == 1 ? kText : (o.state == 2 ? kDim : kWarn);
			const int ms = int(objF * 0.6f), mx = pad + int(objF * 0.2f), my = y + int(objF * 0.35f);
			if (o.state == 1) {
				Frame(c, mx, my, ms, ms, 2, kText);
			} else if (o.state == 2) {
				if (HasIcon(0xE73E)) Icon(c, mx + ms / 2, my + ms / 2, 0xE73E, objF * 0.8f, kDim);
				else Rect(c, mx, my, ms, ms, kDim);
			} else {
				Text(c, mx, y, "×", objF, kWarn);
			}
			for (const auto& l : Wrap(o.text, objF, c.w - 2 * pad - indent)) {
				if (y + int(objF * 1.3f) > limit) break;
				Text(c, pad + indent, y, l.c_str(), objF, col);
				y += int(objF * 1.3f);
			}
			y += int(objF * 0.55f);
		}
	}

	// label / value rows with optional bars and section headers (Character, Ship, Star map)
	void DrawInfo(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const bool  tabs = s.openedApp == kAppProfile;
		const int   bottom = tabs ? Prompts(c, { { "←→", Tr("切换") }, { "↑↓", Tr("滚动") }, { Tr("退格"), Tr("返回") } }) :
		                            Prompts(c, { { "↑↓", Tr("滚动") }, { Tr("退格"), Tr("返回") } });
		int         y = Header(c, a_y, Tr(kApps[s.openedApp].label));
		const float f = std::max(13.0f, H * 0.042f);
		if (tabs) {
			// tab strip: Character | Ship | Outposts, the open one filled
			const float tf = f * 0.85f;
			const int   th = int(tf * 1.9f);
			const int   tw = (c.w - 2 * pad) / kProfileTabCount;
			for (int i = 0; i < kProfileTabCount; ++i) {
				const int  tx = pad + i * tw;
				const bool on = i == s.infoTab;
				Rect(c, tx + 2, y, tw - 4, th, on ? kSelBg : kPanel, on ? 1.0f : 0.75f);
				TextCentered(c, tx + tw / 2, y + int((th - tf * 1.2f) / 2), Tr(kProfileTabs[i]), tf, on ? kSelText : kDim);
			}
			y += th + int(H * 0.02f);
		}
		const auto want = InfoFor(s.openedApp, s.infoTab);
		if (g_infoPage != want) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), f, kDim);
			return;
		}
		if (g_infoRows.empty()) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), want == Ui::Info::kShip ? Tr("没有家园飞船") : want == Ui::Info::kOutposts ? Tr("没有找到前哨站") : Tr("暂无数据"), f, kDim);
			return;
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.02f);
		const int barH = std::max(3, int(H * 0.008f));
		const int n = int(g_infoRows.size());
		ListArea(y, limit);
		for (int i = std::clamp(s.infoScroll, 0, n - 1); i < n; ++i) {
			const auto& r = g_infoRows[i];
			RowMark(i, y);
			if (r.header) {
				if (y + int(f * 1.7f) > limit) break;
				y += int(f * 0.3f);
				const float hf = f * 0.8f;
				Text(c, pad, y, r.label.c_str(), hf, kStripe[1]);
				const int gw = TextWidth(r.label.c_str(), hf) + int(hf * 0.6f);
				Rect(c, pad + gw, y + int(hf * 0.62f), c.w - 2 * pad - gw, 1, kLine);
				y += int(f * 1.4f);
				continue;
			}
			const int lw = TextWidth(r.label.c_str(), f);
			const int avail = c.w - 2 * pad - 2 * inner;
			const int vw = TextWidth(r.value.c_str(), f);
			const bool twoLines = lw + int(f) + vw > avail;
			const auto valueLines = twoLines ? Wrap(r.value, f, avail) : std::vector<std::string>{ r.value };
			int h = int(f * 1.5f) + (twoLines ? int(f * 1.3f) * int(valueLines.size()) : 0) + (r.fraction >= 0 ? barH + int(f * 0.4f) : 0);
			if (y + h > limit) break;
			Text(c, pad + inner, y, r.label.c_str(), f, kDim);
			int yy = y;
			if (twoLines) {
				for (const auto& l : valueLines) {
					yy += int(f * 1.3f);
					Text(c, pad + inner, yy, l.c_str(), f, kText);
				}
			} else {
				Text(c, c.w - pad - inner - vw, y, r.value.c_str(), f, kText);
			}
			if (r.fraction >= 0) {
				const int by = yy + int(f * 1.4f);
				const int bw = c.w - 2 * pad - 2 * inner;
				Rect(c, pad + inner, by, bw, barH, kPanel);
				Rect(c, pad + inner, by, int(bw * r.fraction), barH, r.fraction < 0.25f ? kWarn : kText);
			}
			y += h + int(f * 0.35f);
			Rect(c, pad, y - int(f * 0.2f), c.w - 2 * pad, 1, kLine, 0.5f);
		}
	}

	bool Leap(int a_y) { return (a_y % 4 == 0 && a_y % 100 != 0) || a_y % 400 == 0; }

	int DaysIn(int a_y, int a_m0)
	{
		constexpr int d[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
		return a_m0 == 1 && Leap(a_y) ? 29 : d[std::clamp(a_m0, 0, 11)];
	}

	// 0 = Sunday (Sakamoto)
	int Weekday(int a_y, int a_m0, int a_d)
	{
		constexpr int t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
		const int     m = std::clamp(a_m0, 0, 11);
		const int     y = m < 2 ? a_y - 1 : a_y;
		return (y + y / 4 - y / 100 + y / 400 + t[m] + a_d) % 7;
	}


	void DrawCalendar(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		Prompts(c, { { Tr("退格"), Tr("返回") } });
		char note[16];
		std::snprintf(note, sizeof(note), "%s", Lang::Year(s.year).c_str());
		int y = Header(c, a_y, Tr("日历"), note);
		const int year = int(s.year), m0 = int(s.month), day = int(s.day);
		// time and the full date
		char clock[16];
		ClockText(s, clock);
		const float clockF = std::min(H * 0.1f, W * 0.16f);
		Text(c, pad, y, clock, clockF, kText);
		y += int(clockF * 1.05f);
		char date[64];
		std::snprintf(date, sizeof(date), "%s  %s", Lang::Date(unsigned(year), unsigned(m0), unsigned(day)).c_str(), Lang::WeekdayLong(Weekday(year, m0, day)));
		const float dateF = std::max(13.0f, H * 0.038f);
		Text(c, pad, y, date, dateF, kDim);
		y += int(dateF * 1.8f);
		// month grid
		char month[16];
		std::snprintf(month, sizeof(month), "%s", Lang::Month(unsigned(m0)).c_str());
		const float mf = std::max(13.0f, H * 0.042f);
		Text(c, pad, y, month, mf, kStripe[1]);
		const int mw = TextWidth(month, mf) + int(mf * 0.6f);
		Rect(c, pad + mw, y + int(mf * 0.62f), c.w - 2 * pad - mw, 1, kLine);
		y += int(mf * 1.6f);
		const int   cellW = (c.w - 2 * pad) / 7;
		const float cf = std::max(11.0f, std::min(H * 0.036f, cellW * 0.42f));
		const int   cellH = int(cf * 2.0f);
		for (int i = 0; i < 7; ++i) {
			TextCentered(c, pad + i * cellW + cellW / 2, y, Lang::WeekdayShort(i), cf * 0.9f, i == 0 || i == 6 ? kStripe[1] : kDim);
		}
		y += int(cf * 1.7f);
		const int first = Weekday(year, m0, 1);
		const int days = DaysIn(year, m0);
		for (int d = 1; d <= days; ++d) {
			const int slot = first + d - 1;
			const int x = pad + (slot % 7) * cellW, cy = y + (slot / 7) * cellH;
			char      num[4];
			std::snprintf(num, sizeof(num), "%d", d);
			if (d == day) {
				Rect(c, x + int(cellW * 0.08f), cy - int(cf * 0.3f), cellW - int(cellW * 0.16f), int(cf * 1.6f), kSelBg);
			}
			TextCentered(c, x + cellW / 2, cy, num, cf, d == day ? kSelText : kText);
		}
	}

	void DrawMessages(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   n = int(g_messages.size());
		const int   bottom = n ? Prompts(c, { { "↑↓", Tr("滚动") }, { "Enter", s.msgConfirm ? Tr("确认清除") : Tr("全部清除") }, { Tr("退格"), Tr("返回") } }) :
		                         Prompts(c, { { Tr("退格"), Tr("返回") } });
		char note[16] = "";
		if (n) {
			std::snprintf(note, sizeof(note), Tr("%d 条"), n);
		}
		int         y = Header(c, a_y, Tr("消息"), n ? note : nullptr);
		const float textF = std::max(12.0f, H * 0.038f);
		const float titleF = textF * 0.82f;
		if (!n) {
			TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("没有消息"), std::max(16.0f, H * 0.05f), kText);
			TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("任务目标更新、升级会出现在这里"), textF * 0.9f, kDim);
			return;
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.03f);
		const int gap = int(H * 0.015f);
		int       shown = 0;
		ListArea(y, limit);
		for (int i = std::clamp(s.msgScroll, 0, n - 1); i < n; ++i) {
			const auto& m = g_messages[i];
			RowMark(i, y);
			const auto  lines = Wrap(m.text, textF, c.w - 2 * pad - 2 * inner);
			const int   h = int(titleF * 1.7f) + int(textF * 1.3f) * int(lines.size()) + int(textF * 0.5f);
			if (shown > 0 && y + h > limit) break;
			Rect(c, pad, y, c.w - 2 * pad, std::min(h, limit - y), kPanel, 0.9f);
			Rect(c, pad, y, 3, std::min(h, limit - y), kStripe[1]);
			const int sw = TextWidth(m.stamp.c_str(), titleF);
			Text(c, pad + inner, y + int(titleF * 0.4f), Fit(m.title, titleF, c.w - 2 * pad - 3 * inner - sw).c_str(), titleF, kStripe[1]);
			Text(c, c.w - pad - inner - sw, y + int(titleF * 0.4f), m.stamp.c_str(), titleF, kDim);
			int ty = y + int(titleF * 1.7f);
			for (const auto& l : lines) {
				if (ty + int(textF * 1.3f) > limit) break;
				Text(c, pad + inner, ty, l.c_str(), textF, kText);
				ty += int(textF * 1.3f);
			}
			y += h + gap;
			++shown;
			if (y > limit) break;
		}
	}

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
		Text(c, pad + inner, y + int(f * 0.25f), Fit(g_bannerTitle, f * 0.82f, c.w - 2 * pad - 2 * inner).c_str(), f * 0.82f, kStripe[1]);
		Text(c, pad + inner, y + int(f * 1.45f), Fit(g_bannerText, f, c.w - 2 * pad - 2 * inner).c_str(), f, kText);
	}

	// filled anti-aliased disc / ring
	void Disc(Canvas& c, float a_cx, float a_cy, float a_r, Rgb a_col, float a_alpha = 1.0f)
	{
		for (int y = int(a_cy - a_r - 1); y <= int(a_cy + a_r + 1); ++y)
			for (int x = int(a_cx - a_r - 1); x <= int(a_cx + a_r + 1); ++x) {
				const float d = std::hypot(x + 0.5f - a_cx, y + 0.5f - a_cy) - a_r;
				c.Blend(x, y, a_col, std::clamp(0.5f - d, 0.0f, 1.0f) * a_alpha);
			}
	}

	void Ring(Canvas& c, float a_cx, float a_cy, float a_r, float a_t, Rgb a_col, float a_alpha = 1.0f)
	{
		for (int y = int(a_cy - a_r - a_t); y <= int(a_cy + a_r + a_t); ++y)
			for (int x = int(a_cx - a_r - a_t); x <= int(a_cx + a_r + a_t); ++x) {
				const float d = std::fabs(std::hypot(x + 0.5f - a_cx, y + 0.5f - a_cy) - a_r) - a_t / 2;
				c.Blend(x, y, a_col, std::clamp(0.5f - d, 0.0f, 1.0f) * a_alpha);
			}
	}

	std::string FirstChar(const std::string& a_utf8)
	{
		if (a_utf8.empty()) return "?";
		const auto b = static_cast<unsigned char>(a_utf8[0]);
		const int  len = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : 4;
		return a_utf8.substr(0, std::min<std::size_t>(len, a_utf8.size()));
	}

	void DrawContacts(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const int   n = int(g_contacts.size());
		const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("呼叫") }, { Tr("退格"), Tr("返回") } }) : Prompts(c, { { Tr("退格"), Tr("返回") } });
		char        note[16] = "";
		if (n) std::snprintf(note, sizeof(note), Tr("%d 人"), n);
		int         y = Header(c, a_y, Tr("联系人"), n ? note : nullptr);
		const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
		if (!g_contactsLoaded) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), f, kDim);
			return;
		}
		if (!n) {
			TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("没有船员"), std::max(16.0f, H * 0.05f), kText);
			TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("分配到家园飞船的船员会出现在这里"), sf, kDim);
			return;
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.03f);
		const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
		const int av = int(rowH * 0.7f);  // avatar size
		const int sel = std::clamp(s.contactSel, 0, n - 1);
		const int visible = std::max(1, (limit - y) / rowH);
		const int first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
		ListArea(y, limit + 2);
		const FRect box = SelBox(kContactsPage, { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
		for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
			if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
		}
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
			const auto& ct = g_contacts[i];
			const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
			RowMark(i, y);
			const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
			const int ax = pad + inner, ay = y + (rowH - 4 - av) / 2;
			Disc(c, ax + av / 2.0f, ay + av / 2.0f, av / 2.0f, ct.dead ? kDim : (ct.distance >= 0 ? kStripe[3] : kPanel));
			const auto ini = FirstChar(ct.name);
			TextCentered(c, ax + av / 2, ay + int(av * 0.18f), ini.c_str(), av * 0.55f, kText);
			const int tx = ax + av + inner;
			Text(c, tx, y + int(H * 0.008f), Fit(ct.name, f, c.w - pad - inner - tx).c_str(), f, fg);
			const std::string where = ct.dead ? Tr("已阵亡") : ct.where;
			Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(where, sf, c.w - pad - inner - tx).c_str(), sf,
				ct.distance >= 0 && !on ? kStripe[3] : dim);
			y += rowH;
		}
	}

	void DrawCall(Canvas& c, const State&, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const auto& ct = g_callee;
		Prompts(c, { { "Enter", ct.dead ? "—" : Tr("叫过来") }, { Tr("退格"), Tr("挂断") } });
		const float big = std::max(18.0f, H * 0.065f), f = std::max(13.0f, H * 0.04f);
		const int   av = int(std::min(W * 0.4f, H * 0.2f));
		const int   cy = a_y + int(H * 0.1f) + av / 2;
		Ring(c, c.w / 2.0f, float(cy), av / 2.0f + av * 0.12f, 3, kStripe[1], 0.8f);
		Disc(c, c.w / 2.0f, float(cy), av / 2.0f, ct.dead ? kDim : kStripe[3]);
		const auto ini = FirstChar(ct.name);
		TextCentered(c, c.w / 2, cy - int(av * 0.3f), ini.c_str(), av * 0.55f, kText);
		int y = cy + av / 2 + int(av * 0.25f);
		TextCentered(c, c.w / 2, y, Fit(ct.name, big, c.w - 2 * Pad(c)).c_str(), big, kText);
		y += int(big * 1.5f);
		TextCentered(c, c.w / 2, y, Fit(ct.dead ? Tr("已阵亡") : ct.where, f, c.w - 2 * Pad(c)).c_str(), f, kDim);
		y += int(f * 2.2f);
		const std::string status = ct.dead ? Tr("无法接通") : (g_callResult.empty() ? Tr("通话中…") : g_callResult);
		TextCentered(c, c.w / 2, y, status.c_str(), f, ct.dead ? kWarn : kGold);
		// connected, not yet summoned: a button that says what Enter does (the prompt bar alone was missed)
		if (!ct.dead && g_callResult.empty()) {
			y += int(f * 2.4f);
			const std::string label = std::string(PromptKey("Enter")) + "   " + Tr("叫过来");
			const float       bf = f * 1.1f;
			const int         bw = std::max(int(W * 0.6f), TextWidth(label.c_str(), bf) + int(bf * 2.0f)), bh = int(bf * 2.2f);
			Rect(c, c.w / 2 - bw / 2, y, bw, bh, kSelBg);
			TextCentered(c, c.w / 2, y + (bh - int(bf * 1.3f)) / 2, label.c_str(), bf, kSelText);
			y += bh + int(f * 0.7f);
			TextCentered(c, c.w / 2, y, Tr("让对方传送到你身边"), f * 0.85f, kDim);
		}
	}

	const char* Direction(float a_right, float a_forward)
	{
		constexpr const char* dirs[] = { "前方", "右前", "右侧", "右后", "后方", "左后", "左侧", "左前" };
		float deg = std::atan2(a_right, a_forward) * 57.2957795f;  // 0 = ahead, clockwise
		if (deg < 0) deg += 360.0f;
		return Tr(dirs[int((deg + 22.5f) / 45.0f) % 8]);
	}

	void DrawRadar(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const float range = kRadarRanges[std::clamp(s.radarRange, 0, int(std::size(kRadarRanges)) - 1)];
		char        rangeLabel[32];
		std::snprintf(rangeLabel, sizeof(rangeLabel), Tr("范围 %.0f m"), range);
		const int bottom = Prompts(c, { { "←→", rangeLabel }, { Tr("退格"), Tr("返回") } });
		int       hostile = 0;
		for (const auto& b : g_blips) hostile += b.kind == 1;
		char note[32] = "";
		if (hostile) std::snprintf(note, sizeof(note), Tr("敌对 %d"), hostile);
		int         y = Header(c, a_y, Tr("扫描仪"), hostile ? note : nullptr);
		const float f = std::max(12.0f, H * 0.036f);
		// radar disc
		const float R = std::min((c.w - 2 * pad) * 0.48f, (bottom - y) * 0.3f);
		const float cx = c.w / 2.0f, cy = y + R + H * 0.01f;
		Disc(c, cx, cy, R, kPanel, 0.85f);
		for (int k = 1; k <= 3; ++k) Ring(c, cx, cy, R * k / 3.0f, 1.2f, kLine);
		Rect(c, int(cx - R), int(cy), int(2 * R), 1, kLine, 0.7f);
		Rect(c, int(cx), int(cy - R), 1, int(2 * R), kLine, 0.7f);
		auto colorOf = [](int a_kind) { return a_kind == 1 ? kWarn : a_kind == 2 ? kStripe[3] : a_kind == 3 ? kDim : kText; };
		for (auto it = g_blips.rbegin(); it != g_blips.rend(); ++it) {  // nearest drawn last (on top)
			const float bx = cx + std::clamp(it->right / range, -1.0f, 1.0f) * R;
			const float by = cy - std::clamp(it->forward / range, -1.0f, 1.0f) * R;
			Disc(c, bx, by, std::max(3.0f, R * 0.035f), colorOf(it->kind));
		}
		// the player: a small arrow pointing up (forward)
		const float a = std::max(5.0f, R * 0.06f);
		for (int yy = 0; yy < int(a * 1.6f); ++yy) {
			const float half = a * 0.6f * yy / (a * 1.6f);
			Rect(c, int(cx - half), int(cy - a + yy), std::max(1, int(2 * half)), 1, kGold);
		}
		char rl[16];
		std::snprintf(rl, sizeof(rl), "%.0f m", range);
		Text(c, int(cx + R * 0.72f), int(cy - R), rl, f * 0.75f, kDim);
		y = int(cy + R + H * 0.02f);
		if (!g_radarLoaded) {
			TextCentered(c, c.w / 2, y, Tr("扫描中…"), f, kDim);
			return;
		}
		if (g_blips.empty()) {
			TextCentered(c, c.w / 2, y, Tr("附近没有发现生命体"), f, kDim);
			return;
		}
		// nearest contacts
		const int limit = bottom - int(H * 0.01f);
		const int rowH = int(f * 1.55f);
		for (const auto& b : g_blips) {
			if (y + rowH > limit) break;
			Disc(c, pad + f * 0.4f, y + f * 0.65f, f * 0.3f, colorOf(b.kind));
			char dist[48];
			std::snprintf(dist, sizeof(dist), "%s %.0f m", Direction(b.right, b.forward), b.distance);
			const int dw = TextWidth(dist, f);
			Text(c, pad + int(f * 1.2f), y, Fit(b.name, f, c.w - 2 * pad - int(f * 1.6f) - dw).c_str(), f, b.kind == 3 ? kDim : kText);
			Text(c, c.w - pad - dw, y, dist, f, b.kind == 1 ? kWarn : kDim);
			y += rowH;
		}
	}

	std::string MinSec(int a_ms)
	{
		char      buf[16];
		const int s = std::max(0, a_ms) / 1000;
		std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
		return buf;
	}

	// Music app: cover, title, progress, transport controls, volume, the next tracks
	void DrawMusic(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const auto  m = Music::Get();
		const int   n = int(m.titles.size());
		const bool  playing = m.playing && m.index >= 0;
		const int   bottom = n ? Prompts(c, { { "←→", Tr("切歌") }, { "Enter", playing ? Tr("暂停") : Tr("播放") }, { "↑↓", Tr("音量") }, { Tr("退格"), Tr("返回") } }) :
		                         Prompts(c, { { Tr("退格"), Tr("返回") } });
		char        note[32] = "";
		if (n) std::snprintf(note, sizeof(note), "%d / %d", std::max(0, m.index) + 1, n);
		int         y = Header(c, a_y, Tr("音乐"), n ? note : nullptr);
		const float f = std::max(13.0f, H * 0.042f), sf = f * 0.8f;
		if (!n) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有音乐"), std::max(16.0f, H * 0.05f), kText);
			int ty = y + int(H * 0.1f) + int(H * 0.08f);
			for (const auto& l : Wrap(Tr("把 mp3 / wav / wma 文件放进这个文件夹，再打开音乐："), sf, c.w - 2 * pad)) {
				TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
				ty += int(sf * 1.4f);
			}
			ty += int(sf * 0.4f);
			for (const auto& l : Wrap(m.folder.empty() ? Tr("文档\\My Games\\Starfield\\PhoneMusic") : m.folder, sf * 0.9f, c.w - 2 * pad)) {
				TextCentered(c, c.w / 2, ty, l.c_str(), sf * 0.9f, kStripe[1]);
				ty += int(sf * 1.3f);
			}
			return;
		}
		// cover: dark panel, frame, big note, the stripe badge in a corner
		const int side = int(std::min(W * 0.56f, (bottom - y) * 0.42f));
		const int cx0 = (c.w - side) / 2, cy0 = y + int(H * 0.005f);
		Rect(c, cx0, cy0, side, side, kPanel, 0.95f);
		Frame(c, cx0, cy0, side, side, 1, kLine);
		if (HasIcon(0xE8D6)) Icon(c, cx0 + side / 2, cy0 + side / 2, 0xE8D6, side * 0.38f, playing ? kText : kDim);
		else TextCentered(c, cx0 + side / 2, cy0 + side / 2 - int(side * 0.2f), Tr("乐"), side * 0.36f, playing ? kText : kDim);
		const int bw = std::max(3, side / 40), gap = std::max(2, bw / 2);
		Stripes(c, cx0 + side / 14, cy0 + side - side / 14 - side / 5, bw, side / 5, gap);
		y = cy0 + side + int(H * 0.025f);
		// title and state
		const std::string title = m.index >= 0 ? m.titles[m.index] : m.titles[0];
		TextCentered(c, c.w / 2, y, Fit(title, f * 1.1f, c.w - 2 * pad).c_str(), f * 1.1f, kText);
		y += int(f * 1.55f);
		const std::string state = !m.error.empty() ? m.error : m.index < 0 ? Tr("未播放") : playing ? Tr("正在播放") : Tr("已暂停");
		TextCentered(c, c.w / 2, y, Fit(state, sf, c.w - 2 * pad).c_str(), sf, !m.error.empty() ? kWarn : playing ? kStripe[1] : kDim);
		y += int(sf * 1.8f);
		// progress
		const int barH = std::max(3, int(H * 0.007f));
		Rect(c, pad, y, c.w - 2 * pad, barH, kPanel);
		if (m.lenMs > 0) {
			Rect(c, pad, y, int((c.w - 2 * pad) * std::clamp(float(m.posMs) / float(m.lenMs), 0.0f, 1.0f)), barH, kText);
		}
		y += barH + int(sf * 0.4f);
		const auto pos = MinSec(m.posMs), len = MinSec(m.lenMs);
		Text(c, pad, y, pos.c_str(), sf, kDim);
		Text(c, c.w - pad - TextWidth(len.c_str(), sf), y, len.c_str(), sf, kDim);
		y += int(sf * 1.6f);
		// transport: previous, play / pause (white block like a selection), next
		const int bs = int(std::min(W * 0.18f, H * 0.075f));
		const int mid = c.w / 2;
		const int by = y;
		Rect(c, mid - bs / 2, by, bs, bs, kSelBg);
		const int playIcon = playing ? 0xE769 : 0xE768;
		if (HasIcon(playIcon)) Icon(c, mid, by + bs / 2, playIcon, bs * 0.5f, kSelText);
		else TextCentered(c, mid, by + int(bs * 0.2f), playing ? Tr("停") : Tr("播"), bs * 0.5f, kSelText);
		const int side2 = int(bs * 1.6f);
		for (int k = 0; k < 2; ++k) {
			const int ccx = k == 0 ? mid - side2 : mid + side2;
			Frame(c, ccx - bs / 2, by, bs, bs, 1, kLine);
			const int ic = k == 0 ? 0xE892 : 0xE893;
			if (HasIcon(ic)) Icon(c, ccx, by + bs / 2, ic, bs * 0.42f, kText);
			else TextCentered(c, ccx, by + int(bs * 0.2f), k == 0 ? "‹" : "›", bs * 0.5f, kText);
		}
		y = by + bs + int(H * 0.025f);
		// volume
		char vol[16];
		std::snprintf(vol, sizeof(vol), Tr("音量 %d%%"), m.volume);
		Text(c, pad, y, vol, sf, kDim);
		const int vx = pad + TextWidth(Tr("音量 100%"), sf) + int(sf);
		const int vy = y + int(sf * 0.55f);
		Rect(c, vx, vy, c.w - pad - vx, barH, kPanel);
		Rect(c, vx, vy, int((c.w - pad - vx) * m.volume / 100.0f), barH, kText);
		y += int(sf * 1.9f);
		// up next
		const int limit = bottom - int(H * 0.01f);
		if (n > 1 && y + int(sf * 1.6f) * 2 <= limit) {
			Text(c, pad, y, Tr("接下来"), sf * 0.92f, kStripe[1]);
			const int gw = TextWidth(Tr("接下来"), sf * 0.92f) + int(sf * 0.6f);
			Rect(c, pad + gw, y + int(sf * 0.6f), c.w - 2 * pad - gw, 1, kLine);
			y += int(sf * 1.6f);
			for (int k = 1; k < n && y + int(sf * 1.45f) <= limit; ++k) {
				const auto& t = m.titles[(std::max(0, m.index) + k) % n];
				Text(c, pad, y, Fit(t, sf, c.w - 2 * pad).c_str(), sf, kDim);
				y += int(sf * 1.45f);
			}
		}
		(void)s;
	}

	// Music app's first page: every track in the folder; Enter plays one, the loaded track is marked
	void DrawMusicList(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const auto  m = Music::Get();
		const int   n = int(m.titles.size());
		const bool  loaded = m.index >= 0 && m.index < n;
		const int   bottom = !n     ? Prompts(c, { { Tr("退格"), Tr("返回") } }) :
		                     loaded ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("播放") }, { "→", Tr("正在播放") }, { Tr("退格"), Tr("返回") } }) :
		                              Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("播放") }, { Tr("退格"), Tr("返回") } });
		char        note[32] = "";
		if (n) std::snprintf(note, sizeof(note), Tr("%d 首"), n);
		int         y = Header(c, a_y, Tr("音乐"), n ? note : nullptr);
		const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
		if (!n) {
			TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有音乐"), std::max(16.0f, H * 0.05f), kText);
			int ty = y + int(H * 0.1f) + int(H * 0.08f);
			for (const auto& l : Wrap(Tr("把 mp3 / m4a / flac / wav / wma 文件放进这个文件夹，再打开音乐："), sf, c.w - 2 * pad)) {
				TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
				ty += int(sf * 1.4f);
			}
			ty += int(sf * 0.4f);
			for (const auto& l : Wrap(m.folder.empty() ? Tr("文档\\My Games\\Starfield\\PhoneMusic") : m.folder, sf * 0.9f, c.w - 2 * pad)) {
				TextCentered(c, c.w / 2, ty, l.c_str(), sf * 0.9f, kStripe[1]);
				ty += int(sf * 1.3f);
			}
			return;
		}
		if (!m.error.empty()) {
			TextCentered(c, c.w / 2, y, Fit(m.error, sf, c.w - 2 * pad).c_str(), sf, kWarn);
			y += int(sf * 1.6f);
		}
		const int limit = bottom - int(H * 0.01f);
		const int inner = int(W * 0.03f);
		const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
		const int sel = std::clamp(s.musicSel, 0, n - 1);
		const int visible = std::max(1, (limit - y) / rowH);
		const int first = std::clamp(sel - visible / 2, 0, std::max(0, n - visible));
		ListArea(y, limit + 2);
		const FRect box = SelBox(kMusicListPage, { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
		for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
			if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
		}
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		const int numW = TextWidth("000", sf) + inner;
		for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
			const bool on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
			const bool cur = i == m.index;
			RowMark(i, y);
			const Rgb fg = on ? kSelText : cur ? kStripe[1] : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
			const int nx = pad + inner, ty = y + int(H * 0.008f);
			// number, or a note for the loaded track
			if (cur && HasIcon(0xE8D6)) {
				Icon(c, nx + int(sf * 0.5f), ty + int(f * 0.6f), 0xE8D6, sf, fg);
			} else {
				const auto num = std::to_string(i + 1);
				Text(c, nx, ty + int(f * 0.12f), num.c_str(), sf, dim);
			}
			const int tx = nx + numW;
			Text(c, tx, ty, Fit(m.titles[std::size_t(i)], f, c.w - pad - inner - tx).c_str(), f, fg);
			const std::string sub = cur ? (m.playing ? Tr("正在播放") : Tr("已暂停")) + (m.lenMs > 0 ? " · " + MinSec(m.posMs) + " / " + MinSec(m.lenMs) : std::string{}) :
			                              std::string{};
			if (!sub.empty()) Text(c, tx, ty + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, on ? dim : kStripe[1]);
			y += rowH;
		}
	}

	// ---- SolNet browser ----
	std::string WebKey(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		return a_loc.site < 0 || a_loc.site >= int(sites.size()) ? std::string{} : sites[a_loc.site].id + "/" + a_loc.page;
	}

	bool Online() { return g_signal > 0; }  // -1 (not measured since the phone came out) is not online

	const Web::Page* WebPageOf(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		if (a_loc.site < 0 || a_loc.site >= int(sites.size()) || a_loc.page.empty() || a_loc.page[0] == '@') return nullptr;
		const auto& pages = sites[a_loc.site].pages;
		const auto  it = pages.find(a_loc.page);
		return it == pages.end() ? nullptr : &it->second;
	}

	// link target -> location: "page", "site:page", "site:" (home), "@live[:arg]" (same site)
	bool WebResolve(const WebLoc& a_from, const std::string& a_target, WebLoc& a_to)
	{
		a_to = {};
		if (a_target.empty()) return false;
		const auto colon = a_target.find(':');
		if (a_target[0] == '@' || colon == std::string::npos) {
			a_to.site = a_from.site;
			a_to.page = a_target;
			return a_to.site >= 0;
		}
		const int site = Web::Find(a_target.substr(0, colon));
		if (site < 0) return false;
		a_to.site = site;
		a_to.page = a_target.substr(colon + 1);
		if (a_to.page.empty()) a_to.page = Web::Sites()[std::size_t(site)].home;
		return true;
	}

	// the live pages a location shows or includes
	std::vector<std::string> WebLiveIds(const WebLoc& a_loc)
	{
		std::vector<std::string> ids;
		if (a_loc.site < 0) return ids;
		if (!a_loc.page.empty() && a_loc.page[0] == '@') {
			ids.push_back(a_loc.page);
		} else if (const auto* p = WebPageOf(a_loc)) {
			for (const auto& b : p->blocks) {
				if (b.kind == Web::Kind::kInclude && std::find(ids.begin(), ids.end(), b.target) == ids.end()) ids.push_back(b.target);
			}
		}
		return ids;
	}

	std::string WebTitle(const WebLoc& a_loc)
	{
		if (!a_loc.title.empty()) return a_loc.title;
		if (const auto* p = WebPageOf(a_loc); p && !p->title.Empty()) return Web::Expand(p->title.Get(), g_webVars);
		const auto& sites = Web::Sites();
		return a_loc.site >= 0 && a_loc.site < int(sites.size()) ? sites[std::size_t(a_loc.site)].title.Get() : std::string(Tr("星网"));
	}

	// address line under the page header (the signal shows in the status bar); returns the y under it. a_fav: the page
	// is in the favourites (a star at the right end)
	int AddressBar(Canvas& c, int a_y, const std::string& a_address, bool a_fav = false)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float f = std::max(11.0f, H * 0.03f);
		const int   y = a_y - int(H * 0.012f);
		const int   bh = int(f * 1.6f);
		Rect(c, pad, y, c.w - 2 * pad, bh, kPanel, 0.8f);
		const int star = a_fav ? int(f * 1.6f) : 0;
		Text(c, pad + int(f * 0.5f), y + int(f * 0.25f), Fit(a_address, f, c.w - 2 * pad - int(f) - star).c_str(), f, kDim);
		if (a_fav) {
			if (HasIcon(0xE735)) Icon(c, c.w - pad - star / 2 - int(f * 0.2f), y + bh / 2, 0xE735, f * 0.95f, kGold);
			else Text(c, c.w - pad - star, y + int(f * 0.25f), "*", f, kGold);
		}
		return y + bh + int(H * 0.018f);
	}

	// scroll bar in the right margin of a list: a_view of a_content pixels shown from a_offset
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

	bool WebIsFav(const std::string& a_key)
	{
		return std::any_of(g_webFavs.begin(), g_webFavs.end(), [&](const WebFav& a_f) { return WebKey(a_f.loc) == a_key; });
	}

	void SaveFavs()
	{
		if (g_webFavFile.empty()) return;
		std::ofstream out(std::filesystem::path(std::u8string(g_webFavFile.begin(), g_webFavFile.end())), std::ios::binary | std::ios::trunc);
		const auto&   sites = Web::Sites();
		for (const auto& f : g_webFavs) {
			if (f.loc.site < 0 || f.loc.site >= int(sites.size())) continue;
			out << sites[std::size_t(f.loc.site)].id << '\t' << f.loc.page << '\t' << f.title << '\n';
		}
	}

	void LoadFavs()
	{
		g_webFavs.clear();
		if (g_webFavFile.empty()) return;
		std::ifstream in(std::filesystem::path(std::u8string(g_webFavFile.begin(), g_webFavFile.end())), std::ios::binary);
		std::string   line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const auto t1 = line.find('\t');
			const auto t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
			if (t2 == std::string::npos) continue;
			WebFav f;
			f.loc.site = Web::Find(line.substr(0, t1));
			f.loc.page = line.substr(t1 + 1, t2 - t1 - 1);
			f.title = line.substr(t2 + 1);
			if (f.loc.site < 0 || f.loc.page.empty()) continue;
			if (f.loc.page[0] == '@') f.loc.title = f.title;
			g_webFavs.push_back(std::move(f));
		}
	}

	// The start page is a portal (like an in-game web portal): the search box, the sites as icon tiles grouped by
	// category, then favourites and recent pages. Rows are drawn top to bottom; a tile row holds up to four sites.
	struct StartCell
	{
		std::string title, sub;
		int         icon = 0;
		WebLoc      loc;
		int         index = -1;  // favourite index (kind 1)
	};
	struct StartRow
	{
		int                    kind = 0;  // 0 search box, 1 favourite, 2 recent, 4 heading, 5 tiles
		std::string            title;     // heading text
		std::vector<StartCell> cells;     // one cell, or up to four tiles
	};
	constexpr int kPortalCols = 4;

	struct PortalCategory
	{
		const char* name;
		const char* ids[4];
	};
	const PortalCategory kPortal[] = {
		{ "资讯", { "news", "weather", "forum", "wiki" } },
		{ "生活", { "shop", "market", "homes", "bank" } },
		{ "社交与工作", { "mail", "social", "bounty", nullptr } },
	};

	std::vector<StartRow> StartRows()
	{
		std::vector<StartRow> rows;
		const auto&           sites = Web::Sites();
		rows.push_back({ 0, {}, { { Tr("搜索星网…"), {}, 0xE721 } } });
		auto cellOf = [&](int a_site) {
			StartCell c;
			c.title = sites[std::size_t(a_site)].title.Get();
			c.sub = sites[std::size_t(a_site)].sub.Get();
			c.icon = sites[std::size_t(a_site)].icon;
			c.loc.site = a_site;
			c.loc.page = sites[std::size_t(a_site)].home;
			return c;
		};
		auto addTiles = [&](const char* a_heading, const std::vector<int>& a_sites) {
			if (a_sites.empty()) return;
			rows.push_back({ 4, Tr(a_heading) });
			for (std::size_t i = 0; i < a_sites.size(); i += kPortalCols) {
				StartRow r{ 5 };
				for (std::size_t k = i; k < a_sites.size() && k < i + kPortalCols; ++k) r.cells.push_back(cellOf(a_sites[k]));
				rows.push_back(std::move(r));
			}
		};
		std::vector<bool> placed(sites.size(), false);
		if (const int s = Web::Find("search"); s >= 0) placed[std::size_t(s)] = true;  // the search box is its entry
		for (const auto& cat : kPortal) {
			std::vector<int> list;
			for (const char* id : cat.ids) {
				if (!id) continue;
				if (const int s = Web::Find(id); s >= 0 && !placed[std::size_t(s)]) {
					list.push_back(s);
					placed[std::size_t(s)] = true;
				}
			}
			addTiles(cat.name, list);
		}
		std::vector<int> more;  // sites added by other mods
		for (std::size_t i = 0; i < sites.size(); ++i) {
			if (!placed[i] && !sites[i].hidden) more.push_back(int(i));
		}
		addTiles("更多网站", more);
		auto siteName = [&](const WebLoc& a_l) {
			return a_l.site >= 0 && a_l.site < int(sites.size()) ? sites[std::size_t(a_l.site)].title.Get() : std::string{};
		};
		if (!g_webFavs.empty()) {
			rows.push_back({ 4, Tr("收藏夹") });
			for (std::size_t i = 0; i < g_webFavs.size(); ++i) {
				const auto& f = g_webFavs[i];
				rows.push_back({ 1, {}, { { f.title, siteName(f.loc), 0xE734, f.loc, int(i) } } });
			}
		}
		if (!g_webRecent.empty()) {
			rows.push_back({ 4, Tr("最近访问") });
			for (std::size_t i = 0; i < g_webRecent.size() && i < 5; ++i) {
				const auto& r = g_webRecent[i];
				rows.push_back({ 2, {}, { { r.title, siteName(r.loc), 0xE81C, r.loc } } });
			}
		}
		return rows;
	}

	// next selectable row from a_from in direction a_dir (no wrap); a_from itself if none
	int StartStep(const std::vector<StartRow>& a_rows, int a_from, int a_dir)
	{
		for (int i = a_from + a_dir; i >= 0 && i < int(a_rows.size()); i += a_dir) {
			if (a_rows[std::size_t(i)].kind != 4) return i;
		}
		return a_from;
	}

	int g_webStartCol = 0;  // selected tile in a tile row

	void DrawWebBookmarks(Canvas& c, const State&, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const auto  rows = StartRows();
		const int   n = int(rows.size());
		int         sel = std::clamp(g_webBookmark, 0, n - 1);
		if (rows[std::size_t(sel)].kind == 4) sel = StartStep(rows, sel, 1);
		g_webBookmark = sel;
		const auto& selRow = rows[std::size_t(sel)];
		const int   col = std::clamp(g_webStartCol, 0, int(selRow.cells.size()) - 1);
		const bool  favSel = selRow.kind == 1;
		const int   bottom = favSel ? Prompts(c, { { "↑↓", Tr("选择") }, { "→", Tr("移除") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
		                     selRow.kind == 5 ? Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
		                                        Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
		int         y = Header(c, a_y, Tr("星网"));
		y = AddressBar(c, y, "sn://");
		const float f = std::max(13.0f, H * 0.042f);
		const int   rowH = int(H * 0.095f), headH = int(f * 1.7f), tileH = int(H * 0.17f), searchH = int(H * 0.08f);
		auto        height = [&](int a_i) {
            const int k = rows[std::size_t(a_i)].kind;
            return k == 4 ? headH : k == 5 ? tileH : k == 0 ? searchH + int(H * 0.01f) : rowH;
		};
		const int limit = bottom - int(H * 0.01f);
		const int view = limit - y;
		// first row: the selected row (with the heading above it) must be visible
		int first = sel;
		if (first > 0 && rows[std::size_t(first - 1)].kind == 4) --first;
		for (int used = 0, i = sel; i >= 0; --i) {
			used += height(i);
			if (used > view) break;
			first = i;
		}
		if (first <= 1) first = 0;
		int content = 0, before = 0;
		for (int i = 0; i < n; ++i) {
			if (i < first) before += height(i);
			content += height(i);
		}
		ListArea(y, limit);
		ScrollBar(c, y, view, content, before);
		const int tileW = (c.w - 2 * pad) / kPortalCols;
		// the selection box: a tile, or a whole row
		int sy = y;
		for (int i = first; i < sel; ++i) sy += height(i);
		const IRect target = selRow.kind == 5 ? IRect{ pad + col * tileW + 2, sy, tileW - 4, tileH - 6 } :
		                     selRow.kind == 0 ? IRect{ pad, sy, c.w - 2 * pad, searchH } :
		                                        IRect{ pad, sy, c.w - 2 * pad, rowH - 4 };
		const FRect box = SelBox(kWebPage, target);
		Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		int ry = y;
		for (int i = first; i < n; ++i) {
			const auto& r = rows[std::size_t(i)];
			const int   h = height(i);
			if (ry + h > limit) break;
			RowMark(i, ry);
			if (r.kind == 4) {
				const float hf = f * 0.75f;
				const int   ty = ry + int(f * 0.55f);
				Text(c, pad, ty, r.title.c_str(), hf, kStripe[1]);
				const int gw = TextWidth(r.title.c_str(), hf) + int(hf * 0.6f);
				Rect(c, pad + gw, ty + int(hf * 0.62f), c.w - 2 * pad - gw, 1, kLine);
			} else if (r.kind == 0) {  // search box
				const bool on = Covered(box, pad, ry, c.w - 2 * pad, searchH);
				if (!on) {
					Rect(c, pad, ry, c.w - 2 * pad, searchH, kPanel, 0.9f);
					Frame(c, pad, ry, c.w - 2 * pad, searchH, 1, kLine);
				}
				const int ix = pad + int(W * 0.06f);
				if (HasIcon(0xE721)) Icon(c, ix, ry + searchH / 2, 0xE721, f, on ? kSelText : kDim);
				Text(c, ix + int(f * 1.1f), ry + searchH / 2 - int(f * 0.62f), r.cells[0].title.c_str(), f, on ? kSelText : kDim);
			} else if (r.kind == 5) {  // tiles: icon box and name under it
				const float nf = f * 0.62f;
				for (int k = 0; k < int(r.cells.size()); ++k) {
					const auto& cell = r.cells[std::size_t(k)];
					const int   tx = pad + k * tileW;
					const bool  on = Covered(box, tx + 2, ry, tileW - 4, tileH - 6);
					const int   icon = int(tileH * 0.5f);
					const int   ix = tx + (tileW - icon) / 2, iy = ry + int(tileH * 0.08f);
					Rect(c, ix, iy, icon, icon, on ? kSelText : kPanel, on ? 1.0f : 0.9f);
					Frame(c, ix, iy, icon, icon, 1, kLine);
					if (HasIcon(cell.icon)) {
						Icon(c, ix + icon / 2, iy + icon / 2, cell.icon, icon * 0.5f, on ? kSelBg : kText);
					} else {
						TextCentered(c, ix + icon / 2, iy + icon / 2 - int(icon * 0.26f), FirstChar(cell.title).c_str(), icon * 0.45f, on ? kSelBg : kText);
					}
					auto lines = Wrap(cell.title, nf, tileW - 8);  // the name in up to two lines
					if (lines.size() > 2) {
						lines[1] = Fit(lines[1] + lines[2], nf, tileW - 8);
						lines.resize(2);
					}
					int ly = iy + icon + int(tileH * 0.05f);
					for (const auto& l : lines) {
						TextCentered(c, tx + tileW / 2, ly, l.c_str(), nf, on ? kSelText : kText);
						ly += int(nf * 1.2f);
					}
				}
			} else {  // favourite / recent page
				const auto& cell = r.cells[0];
				const bool  on = Covered(box, pad, ry, c.w - 2 * pad, rowH - 4);
				const int   tile = rowH - int(H * 0.025f);
				const int   tx = pad + int(W * 0.02f), ty = ry + (rowH - 4 - tile) / 2;
				Rect(c, tx, ty, tile, tile, on ? kSelText : kPanel, on ? 1.0f : 0.9f);
				Frame(c, tx, ty, tile, tile, 1, kLine);
				if (HasIcon(cell.icon)) Icon(c, tx + tile / 2, ty + tile / 2, cell.icon, tile * 0.5f, on ? kSelBg : r.kind == 1 ? kGold : kText);
				const int   lx = tx + tile + int(W * 0.04f);
				const int   lw = c.w - pad - lx - int(W * 0.03f);
				const float sf = f * 0.75f;
				Text(c, lx, ry + int(rowH * 0.1f), Fit(cell.title, f, lw).c_str(), f, on ? kSelText : kText);
				Text(c, lx, ry + int(rowH * 0.1f) + int(f * 1.3f), Fit(cell.sub, sf, lw).c_str(), sf, on ? kSelText : kDim);
			}
			ry += h;
		}
	}

	// ---- on-screen keyboard (SolSearch) ----
	struct KbdKey
	{
		const char* label;  // shown ("" = the value)
		char        value;  // typed character; '\b' delete, ' ' space, '\n' search
		int         span;   // width in key units (10 per row)
	};
	const std::vector<std::vector<KbdKey>>& KbdRows()
	{
		static const std::vector<std::vector<KbdKey>> rows = {
			{ { "", '1', 1 }, { "", '2', 1 }, { "", '3', 1 }, { "", '4', 1 }, { "", '5', 1 }, { "", '6', 1 }, { "", '7', 1 }, { "", '8', 1 }, { "", '9', 1 }, { "", '0', 1 } },
			{ { "", 'Q', 1 }, { "", 'W', 1 }, { "", 'E', 1 }, { "", 'R', 1 }, { "", 'T', 1 }, { "", 'Y', 1 }, { "", 'U', 1 }, { "", 'I', 1 }, { "", 'O', 1 }, { "", 'P', 1 } },
			{ { "", 'A', 1 }, { "", 'S', 1 }, { "", 'D', 1 }, { "", 'F', 1 }, { "", 'G', 1 }, { "", 'H', 1 }, { "", 'J', 1 }, { "", 'K', 1 }, { "", 'L', 1 }, { "DEL", '\b', 1 } },
			{ { "", 'Z', 1 }, { "", 'X', 1 }, { "", 'C', 1 }, { "", 'V', 1 }, { "", 'B', 1 }, { "", 'N', 1 }, { "", 'M', 1 }, { "搜索", '\n', 3 } },
			{ { "空格", ' ', 10 } },
		};
		return rows;
	}

	int KbdUnit(const std::vector<KbdKey>& a_row, int a_key)
	{
		int u = 0;
		for (int i = 0; i < a_key && i < int(a_row.size()); ++i) u += a_row[std::size_t(i)].span;
		return u;
	}

	int KbdKeyAt(const std::vector<KbdKey>& a_row, int a_unit)
	{
		int u = 0;
		for (int i = 0; i < int(a_row.size()); ++i) {
			u += a_row[std::size_t(i)].span;
			if (a_unit < u) return i;
		}
		return int(a_row.size()) - 1;
	}

	void DrawKeyboard(Canvas& c)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const auto& rows = KbdRows();
		const float f = std::max(12.0f, H * 0.036f);
		const int   keyH = int(H * 0.068f), gap = std::max(3, int(H * 0.008f));
		const int   fieldH = int(f * 2.0f);
		const int   promptH = int(H * 0.08f);
		const int   kbH = fieldH + gap * 3 + int(rows.size()) * (keyH + gap);
		const int   top = c.h - promptH - int(H * 0.015f) - kbH - gap;
		Rect(c, 0, top - gap, c.w, c.h - top + gap, kBgBottom, 0.97f);
		Rect(c, 0, top - gap, c.w, 1, kLine);
		// the query field
		const int fx = pad, fw = c.w - 2 * pad;
		Rect(c, fx, top, fw, fieldH, kPanel);
		Frame(c, fx, top, fw, fieldH, 1, kGold);
		const std::string shown = g_kbd.text.empty() ? std::string(Tr("输入关键词或拼音首字母")) : g_kbd.text;
		const int         tw = TextWidth(shown.c_str(), f);
		Text(c, fx + int(f * 0.5f), top + (fieldH - int(f * 1.25f)) / 2, Fit(shown, f, fw - int(f * 1.5f)).c_str(), f, g_kbd.text.empty() ? kDim : kText);
		if (!g_kbd.text.empty() && tw < fw - int(f * 1.5f)) {
			Rect(c, fx + int(f * 0.55f) + tw, top + int(fieldH * 0.2f), 2, int(fieldH * 0.6f), kText);  // cursor
		}
		// keys
		const int   unitW = (c.w - 2 * pad - 9 * gap) / 10;
		int         ky = top + fieldH + gap * 2;
		const float kf = f * 0.9f;
		for (int r = 0; r < int(rows.size()); ++r) {
			const auto& row = rows[std::size_t(r)];
			int         kx = pad;
			for (int k = 0; k < int(row.size()); ++k) {
				const auto& key = row[std::size_t(k)];
				const int   kw = unitW * key.span + gap * (key.span - 1);
				const bool  on = r == g_kbd.row && k == g_kbd.col;
				Rect(c, kx, ky, kw, keyH, on ? kSelBg : kPanel, on ? 1.0f : 0.95f);
				if (!on) Frame(c, kx, ky, kw, keyH, 1, kLine, 0.6f);
				char        one[2] = { key.value, 0 };
				const char* label = *key.label ? Tr(key.label) : one;
				float       lf = *key.label ? kf * 0.8f : kf;
				while (lf > 7.0f && TextWidth(label, lf) > kw - 6) lf *= 0.9f;
				TextCentered(c, kx + kw / 2, ky + (keyH - int(lf * 1.25f)) / 2, label, lf, on ? kSelText : key.value == '\n' ? kGold : kText);
				kx += kw + gap;
			}
			ky += keyH + gap;
		}
		Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("输入") }, { Tr("退格"), Tr("删除") } });
	}

	// ---- sponsored content ----
	// pages without ads: money, mail and the browser's own pages
	bool ShowsAds(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		if (a_loc.site < 0 || a_loc.site >= int(sites.size()) || Web::Ads().empty()) return false;
		const auto& id = sites[std::size_t(a_loc.site)].id;
		if (id == "bank" || id == "mail" || id == "ads") return false;
		for (const char* p : { "@pay:", "@buy:", "@sellitem:", "@list:", "@unlist:", "@paybounty:", "@accept:", "@refresh:" }) {
			if (a_loc.page.rfind(p, 0) == 0) return false;
		}
		return true;
	}

	std::size_t AdFor(const std::string& a_key)
	{
		std::uint64_t h = 1469598103934665603ull;
		for (const unsigned char ch : a_key) h = (h ^ ch) * 1099511628211ull;
		return std::size_t(h % Web::Ads().size());
	}

	void DrawPopup(Canvas& c)
	{
		const auto& ads = Web::Ads();
		if (g_webPopup < 0 || g_webPopup >= int(ads.size())) return;
		const auto& ad = ads[std::size_t(g_webPopup)];
		const float H = float(c.h);
		const int   pad = Pad(c);
		Rect(c, 0, 0, c.w, c.h, { 0, 0, 0 }, 0.6f);
		const float f = std::max(14.0f, H * 0.045f);
		const int   cw = c.w - 4 * pad;
		const auto  title = Wrap(ad.title.Get(), f * 1.1f, cw - 2 * pad);
		const auto  sub = Wrap(ad.sub.Get(), f * 0.8f, cw - 2 * pad);
		const int   ch = int(f * 2.2f) + int(title.size()) * int(f * 1.5f) + int(sub.size()) * int(f * 1.15f) + int(f * 3.2f);
		const int   cx = 2 * pad, cy = (c.h - ch) / 2;
		Rect(c, 0, c.h - int(H * 0.1f), c.w, int(H * 0.1f), kBgBottom);  // under the pop-up's own prompts
		RoundRect(c, cx, cy, cw, ch, int(f * 0.4f), kPanel, kBgBottom);
		Frame(c, cx, cy, cw, ch, 2, kGold);
		Rect(c, cx, cy, cw, int(f * 0.25f), kGold);
		int y = cy + int(f * 0.8f);
		Text(c, cx + pad, y, Tr("广告"), f * 0.65f, kGold);
		Text(c, cx + cw - pad - TextWidth("×", f), y - int(f * 0.2f), "×", f, kDim);
		y += int(f * 1.3f);
		for (const auto& l : title) {
			Text(c, cx + pad, y, l.c_str(), f * 1.1f, kText);
			y += int(f * 1.5f);
		}
		for (const auto& l : sub) {
			Text(c, cx + pad, y, l.c_str(), f * 0.8f, kDim);
			y += int(f * 1.15f);
		}
		y += int(f * 0.6f);
		const int bw = (cw - 3 * pad) / 2, bh = int(f * 1.6f);
		const char* labels[2] = { Tr("查看广告"), Tr("关闭") };
		for (int i = 0; i < 2; ++i) {
			const int  bx = cx + pad + i * (bw + pad);
			const bool on = g_webPopupSel == i;
			if (on) Rect(c, bx, y, bw, bh, kSelBg);
			else Frame(c, bx, y, bw, bh, 1, kLine);
			TextCentered(c, bx + bw / 2, y + (bh - int(f * 0.9f)) / 2, labels[i], f * 0.75f, on ? kSelText : kText);
		}
		Prompts(c, { { "←→", Tr("选择") }, { "Enter", Tr("确定") }, { Tr("退格"), Tr("关闭") } });
	}

	// one laid-out block of a site page (content coordinates: y = 0 at the top of the scrolled area)
	struct WebItem
	{
		const Web::Block*        block = nullptr;
		int                      y = 0, h = 0;
		std::vector<std::string> lines, sub;  // wrapped text; link sub line / pair value lines
		std::string              a, b;        // pair label / value
		const Thumb*             image = nullptr;
		int                      link = -1;
		float                    series = 0.0f;  // slider: the knob position 0..1
	};

	// the decoded picture (px empty: it could not be loaded), or nullptr while a worker thread decodes it (g_lock held)
	const Thumb* WebImage(const std::string& a_dir, const std::string& a_file, int a_maxW, int a_maxH)
	{
		const bool         absolute = a_file.size() > 2 && (a_file[1] == ':' || (a_file[0] == '\\' && a_file[1] == '\\'));
		const std::string  u8 = a_dir.empty() || absolute ? a_file : a_dir + "\\" + a_file;
		const std::wstring path = std::filesystem::path(std::u8string(u8.begin(), u8.end())).wstring();
		const auto         it = g_webImages.find(path);
		if (it != g_webImages.end() && (it->second.px.empty() || it->second.w <= a_maxW)) {
			// used now: to the back of the eviction order
			if (g_webImageOrder.empty() || g_webImageOrder.back() != path) {
				std::erase(g_webImageOrder, path);
				g_webImageOrder.push_back(path);
			}
			return &it->second;
		}
		if (g_webImagePending.insert(path).second) {
			std::thread([path, u8, a_maxW, a_maxH]() {
				Thumb      t;
				const bool ok = Gallery::Load(path, a_maxW, a_maxH, t.px, t.w, t.h);
				std::lock_guard lk(g_lock);
				if (!ok) {
					t = {};
					Log("web: image '%s' could not be loaded", u8.c_str());
				}
				g_webImages.insert_or_assign(path, std::move(t));
				g_webImagePending.erase(path);
				// keep the newest kWebImageCache pictures (apps write a changed picture under a new name)
				std::erase(g_webImageOrder, path);
				g_webImageOrder.push_back(path);
				while (g_webImageOrder.size() > kWebImageCache) {
					g_webImages.erase(g_webImageOrder.front());
					g_webImageOrder.pop_front();
				}
				++g_version;
			}).detach();
		}
		return nullptr;
	}

	// a label / value value "{bars:3}" or "{bars:3-1}" (a range) is drawn as signal bars like the status bar's
	struct BarsSpec
	{
		int hi = -1, lo = -1;  // lo < 0: one icon
	};
	BarsSpec ParseBars(const std::string& a_value)
	{
		BarsSpec s;
		if (a_value.size() < 8 || a_value.rfind("{bars:", 0) != 0 || a_value.back() != '}') return s;
		const char* p = a_value.c_str() + 6;
		if (*p < '0' || *p > '4') return s;
		s.hi = *p++ - '0';
		if (*p == '-' && p[1] >= '0' && p[1] <= '4') {
			s.lo = p[1] - '0';
			p += 2;
		}
		if (*p != '}') s = {};
		return s;
	}

	int BarsIconWidth(float a_f) { return 3 * int(a_f * 0.3f) + std::max(2, int(a_f * 0.17f)); }

	int BarsWidth(const BarsSpec& a_s, float a_f)
	{
		if (a_s.hi < 0) return 0;
		if (a_s.hi == 0) return TextWidth(Tr("无服务"), a_f * 0.85f) + int(a_f * 0.45f) + BarsIconWidth(a_f);
		return a_s.lo < 0 ? BarsIconWidth(a_f) : 2 * BarsIconWidth(a_f) + TextWidth(" – ", a_f);
	}

	// one signal icon with its left edge at a_x, on a text line starting at a_y
	void BarsIcon(Canvas& c, int a_x, int a_y, float a_f, int a_bars)
	{
		const int bh = int(a_f * 0.8f), by = a_y + int(a_f * 1.05f) - bh;
		for (int i = 0; i < 4; ++i) {
			const int h = int(bh * (0.3f + 0.233f * i));
			Rect(c, a_x + i * int(a_f * 0.3f), by + bh - h, std::max(2, int(a_f * 0.17f)), h, i < a_bars ? kText : kLine);
		}
	}

	// right-aligned at a_right
	void DrawBars(Canvas& c, int a_right, int a_y, float a_f, const BarsSpec& a_s)
	{
		int x = a_right - BarsWidth(a_s, a_f);
		if (a_s.hi == 0) {
			Text(c, x, a_y + int(a_f * 0.1f), Tr("无服务"), a_f * 0.85f, kDim);
			x += TextWidth(Tr("无服务"), a_f * 0.85f) + int(a_f * 0.45f);
		}
		BarsIcon(c, x, a_y, a_f, a_s.hi);
		if (a_s.lo >= 0) {
			x += BarsIconWidth(a_f);
			Text(c, x, a_y, " – ", a_f, kDim);
			BarsIcon(c, x + TextWidth(" – ", a_f), a_y, a_f, a_s.lo);
		}
	}

	// a page of blocks between a_top and a_limit (site pages and external apps): lays them out into g_webLinks /
	// g_webContentH / g_webViewH for Input, a_key names the page (g_webDrawnKey; slider values), a_dir resolves
	// relative pictures, a_selPage animates the selection box
	void DrawBlocks(Canvas& c, int top, int limit, const std::vector<Web::Block>& blocks, const std::string& a_dir,
		const std::string& key, int& a_sel, int& a_scroll, int a_selPage, bool a_expand);

	void DrawWebSite(Canvas& c, const State&, int a_y)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		auto&       cur = g_webCur;
		const auto& site = Web::Sites()[std::size_t(cur.site)];
		const auto  key = WebKey(cur);
		const bool  fav = WebIsFav(key);
		// the selection from the last layout of this page: a slider takes Left / Right
		const bool  onSlider = g_webDrawnKey == key && cur.sel >= 0 && cur.sel < int(g_webLinks.size()) && g_webLinks[std::size_t(cur.sel)].slider;
		const int   bottom = onSlider ? Prompts(c, { { "←→", Tr("调整数量") }, { "Enter", Tr("确认") }, { Tr("退格"), Tr("返回") } }) :
		                                Prompts(c, { { "→", fav ? Tr("取消收藏") : Tr("收藏") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
		const float tf = std::max(18.0f, H * 0.062f);
		int         y = Header(c, a_y, Fit(WebTitle(cur), tf, c.w - 2 * pad - int(tf * 1.2f)).c_str());
		std::string path = cur.page;
		if (!path.empty() && path[0] == '@') {
			path.erase(0, 1);
			for (auto& ch : path) {
				if (ch == ':') ch = '/';
			}
		}
		y = AddressBar(c, y, "sn://" + site.id + "/" + path, fav);
		const int   top = y, limit = bottom - int(H * 0.01f);
		const float f = std::max(13.0f, H * 0.04f);
		g_webDrawnKey = key;
		g_webLinks.clear();
		g_webViewH = std::max(1, limit - top);
		g_webContentH = 0;
		if (g_signal < 0 && !g_webVisited.count(key)) {
			TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("正在搜索信号…"), f, kDim);
			return;
		}
		if (!Online() && !g_webVisited.count(key)) {
			if (HasIcon(0xE871)) Icon(c, c.w / 2, top + int(H * 0.12f), 0xE871, H * 0.08f, kDim);
			TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("无法连接到星网"), std::max(16.0f, H * 0.05f), kText);
			int ly = top + int(H * 0.28f);
			for (const auto& l : Wrap(Tr("当前没有信号。回到飞船附近，或去人多的定居点再试。"), f * 0.85f, c.w - 4 * pad)) {
				TextCentered(c, c.w / 2, ly, l.c_str(), f * 0.85f, kDim);
				ly += int(f * 1.25f);
			}
			return;
		}
		// the page's blocks, live pages filled in
		std::vector<Web::Block> blocks;
		auto addLive = [&](const std::string& a_id) {
			const auto it = g_webLive.find(a_id);
			if (it == g_webLive.end()) {
				blocks.push_back(Web::Note(Tr(Online() ? "正在连接…" : "离线，暂无内容")));
				return;
			}
			if (!Online()) blocks.push_back(Web::Note(Tr("离线 · 显示的是缓存内容")));
			blocks.insert(blocks.end(), it->second.begin(), it->second.end());
		};
		if (!cur.page.empty() && cur.page[0] == '@') {
			addLive(cur.page);
		} else if (const auto* page = WebPageOf(cur)) {
			for (const auto& b : page->blocks) {
				if (b.kind == Web::Kind::kInclude) addLive(b.target);
				else blocks.push_back(b);
			}
		} else {
			blocks.push_back(Web::Heading("404"));
			blocks.push_back(Web::Paragraph(Tr("页面不存在。")));
		}
		// one sponsored link per page, at the end
		if (ShowsAds(cur) && blocks.size() >= 2) {
			const auto& ad = Web::Ads()[AdFor(key)];
			blocks.push_back(Web::Block{ Web::Kind::kAd, ad.title, ad.sub, ad.target });
		}
		DrawBlocks(c, top, limit, blocks, site.dir, key, cur.sel, cur.scroll, kWebPage, true);
	}

	void DrawBlocks(Canvas& c, int top, int limit, const std::vector<Web::Block>& blocks, const std::string& a_dir,
		const std::string& key, int& a_sel, int& a_scroll, int a_selPage, bool a_expand)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const float f = std::max(13.0f, H * 0.04f);
		g_webDrawnKey = key;
		g_webLinks.clear();
		g_webViewH = std::max(1, limit - top);
		g_webContentH = 0;
		// SolNet {name}-style variables: site pages only (an external app's text is shown as it is)
		auto ex = [&](const std::string& a_text) { return a_expand ? Web::Expand(a_text, g_webVars) : a_text; };
		// layout
		const int   inner = int(W * 0.025f);
		const int   avail = c.w - 2 * pad - 2 * inner;
		const float lineH = f * 1.38f, subF = f * 0.78f, noteF = f * 0.8f;
		const int   barH = std::max(3, int(H * 0.008f));
		std::vector<WebItem> items;
		items.reserve(blocks.size());
		int cy = 0;
		for (const auto& b : blocks) {
			WebItem it;
			it.block = &b;
			it.y = cy;
			const auto text = ex(b.text.Get());
			switch (b.kind) {
			case Web::Kind::kHeading:
				it.lines = Wrap(text, f * 0.85f, avail);
				it.h = int(f * 0.6f) + int(f * 0.85f * 1.35f) * int(it.lines.size()) + int(f * 0.45f);
				break;
			case Web::Kind::kParagraph:
				it.lines = Wrap(text, f, avail);
				it.h = int(lineH) * int(it.lines.size()) + int(f * 0.45f);
				break;
			case Web::Kind::kPair: {
				it.a = text;
				it.b = ex(b.value.Get());
				const auto bars = ParseBars(it.b);
				const int  vw = bars.hi >= 0 ? BarsWidth(bars, f) : TextWidth(it.b.c_str(), f);
				const bool two = bars.hi < 0 && TextWidth(it.a.c_str(), f) + int(f) + vw > avail;
				if (two) it.sub = Wrap(it.b, f, avail);
				it.h = int(f * 1.5f) + int(f * 1.3f) * int(it.sub.size()) + (b.fraction >= 0 ? barH + int(f * 0.4f) : 0) + int(f * 0.35f);
				break;
			}
			case Web::Kind::kLink:
			case Web::Kind::kAd: {
				it.link = int(g_webLinks.size());
				it.lines = Wrap(text, f, avail - int(f * 1.4f));
				const auto sub = (b.kind == Web::Kind::kAd ? std::string(Tr("广告")) + " · " : std::string{}) + ex(b.value.Get());
				if (!sub.empty()) it.sub = Wrap(sub, subF, avail - int(f * 1.4f));
				const int rowH = int(f * 0.55f) * 2 + int(lineH) * int(it.lines.size()) + int(subF * 1.35f) * int(it.sub.size());
				g_webLinks.push_back({ cy, rowH, b.target, text });
				it.h = rowH + int(f * 0.3f);  // gap under the row
				break;
			}
			case Web::Kind::kSlider: {
				it.link = int(g_webLinks.size());
				const int lo = b.series.size() >= 4 ? int(b.series[0]) : 1;
				const int hi = b.series.size() >= 4 ? int(b.series[1]) : 1;
				const int unit = b.series.size() >= 4 ? int(b.series[3]) : 0;
				const auto vk = key + "#" + std::to_string(it.link);
				const auto found = g_webSliders.find(vk);
				const int  v = std::clamp(found != g_webSliders.end() ? found->second : (b.series.size() >= 4 ? int(b.series[2]) : lo), lo, std::max(lo, hi));
				it.a = text;
				it.b = std::to_string(v) + " / " + std::to_string(hi);
				it.sub = Wrap(Web::SliderText(ex(b.value.Get()), v, unit), subF, avail - int(f * 1.4f));
				it.series = float(hi > lo ? float(v - lo) / float(hi - lo) : 1.0f);
				const int rowH = int(f * 0.55f) * 2 + int(lineH) + int(f * 1.1f) + int(subF * 1.35f) * int(it.sub.size());
				WebLinkPos lp{ cy, rowH, Web::SliderText(b.target, v, unit), Web::SliderText(text, v, unit) };
				lp.slider = true;
				lp.lo = lo;
				lp.hi = std::max(lo, hi);
				lp.value = v;
				g_webLinks.push_back(std::move(lp));
				it.h = rowH + int(f * 0.3f);
				break;
			}
			case Web::Kind::kRule: it.h = int(f * 0.9f); break;
			case Web::Kind::kChart:
				if (!text.empty()) it.lines = Wrap(text, noteF, avail);
				it.h = int(noteF * 1.4f) * int(it.lines.size()) + int(H * 0.17f) + int(f * 0.6f);
				break;
			case Web::Kind::kNote:
				it.lines = Wrap(text, noteF, avail);
				it.h = int(noteF * 1.4f) * int(it.lines.size()) + int(f * 0.35f);
				break;
			case Web::Kind::kImage:
				it.image = WebImage(a_dir, b.target, avail, int(H * 0.45f));
				it.h = (it.image && !it.image->px.empty() ? it.image->h : int(f * 2.4f)) + int(f * 0.5f);
				break;
			default: it.h = 0; break;
			}
			cy += it.h;
			items.push_back(std::move(it));
		}
		g_webContentH = cy;
		const int maxScroll = std::max(0, cy - g_webViewH);
		a_scroll = std::clamp(a_scroll, 0, maxScroll);
		if (a_sel >= int(g_webLinks.size())) a_sel = -1;
		// selection box over the selected link
		FRect box{ -1, -1, 0, 0 };
		if (a_sel >= 0) {
			const auto& l = g_webLinks[std::size_t(a_sel)];
			box = SelBox(a_selPage, { pad, top + l.y - a_scroll, c.w - 2 * pad, l.h });
		} else {
			g_sel.page = -1;  // the next selection appears in place
		}
		ListArea(top, limit);
		RowMark(-1 - a_scroll, top);  // differs per scroll position: a scroll step animates (see Render)
		const int saveY0 = c.clipY0, saveY1 = c.clipY1;
		c.clipY0 = top;
		c.clipY1 = limit;
		if (a_sel >= 0) {
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
		}
		for (std::size_t i = 0; i < items.size(); ++i) {
			const auto& it = items[i];
			const int   iy = top + it.y - a_scroll;
			if (iy + it.h < top || iy > limit) continue;
			RowMark(int(i), iy);
			const auto& b = *it.block;
			switch (b.kind) {
			case Web::Kind::kHeading: {
				const float hf = f * 0.85f;
				int         ty = iy + int(f * 0.6f);
				for (const auto& l : it.lines) {
					Text(c, pad, ty, l.c_str(), hf, kStripe[1]);
					ty += int(hf * 1.35f);
				}
				if (it.lines.size() == 1) {
					const int gw = TextWidth(it.lines[0].c_str(), hf) + int(hf * 0.6f);
					if (gw < c.w - 2 * pad) Rect(c, pad + gw, iy + int(f * 0.6f) + int(hf * 0.62f), c.w - 2 * pad - gw, 1, kLine);
				}
				break;
			}
			case Web::Kind::kParagraph: {
				int ty = iy;
				for (const auto& l : it.lines) {
					Text(c, pad + inner, ty, l.c_str(), f, kText);
					ty += int(lineH);
				}
				break;
			}
			case Web::Kind::kPair: {
				const auto bars = ParseBars(it.b);
				Text(c, pad + inner, iy, Fit(it.a, f, bars.hi >= 0 ? avail - BarsWidth(bars, f) - int(f * 0.6f) : avail).c_str(), f, kDim);
				int yy = iy;
				if (bars.hi >= 0) {
					DrawBars(c, c.w - pad - inner, iy, f, bars);
				} else if (it.sub.empty()) {
					Text(c, c.w - pad - inner - TextWidth(it.b.c_str(), f), iy, it.b.c_str(), f, kText);
				} else {
					for (const auto& l : it.sub) {
						yy += int(f * 1.3f);
						Text(c, pad + inner, yy, l.c_str(), f, kText);
					}
				}
				if (b.fraction >= 0) {
					const int by = yy + int(f * 1.4f);
					Rect(c, pad + inner, by, avail, barH, kPanel);
					Rect(c, pad + inner, by, int(avail * b.fraction), barH, b.fraction < 0.25f ? kWarn : kText);
				}
				Rect(c, pad, iy + it.h - int(f * 0.2f), c.w - 2 * pad, 1, kLine, 0.5f);
				break;
			}
			case Web::Kind::kLink:
			case Web::Kind::kAd: {
				const auto& l = g_webLinks[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) {
					Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);
					Rect(c, pad, iy, 3, l.h, b.kind == Web::Kind::kAd ? kGold : kStripe[3]);
				}
				int ty = iy + int(f * 0.55f);
				for (const auto& t : it.lines) {
					Text(c, pad + inner, ty, t.c_str(), f, on ? kSelText : kText);
					ty += int(lineH);
				}
				for (const auto& t : it.sub) {
					Text(c, pad + inner, ty, t.c_str(), subF, on ? kSelText : kDim);
					ty += int(subF * 1.35f);
				}
				Text(c, c.w - pad - inner - TextWidth("›", f * 1.2f), iy + l.h / 2 - int(f * 0.75f), "›", f * 1.2f, on ? kSelText : kDim);
				break;
			}
			case Web::Kind::kSlider: {
				const auto& l = g_webLinks[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) {
					Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);
					Rect(c, pad, iy, 3, l.h, kStripe[3]);
				}
				int ty = iy + int(f * 0.55f);
				Text(c, pad + inner, ty, Fit(it.a, f, avail / 2).c_str(), f, on ? kSelText : kText);
				const std::string shown = on ? "‹ " + it.b + " ›" : it.b;
				Text(c, c.w - pad - inner - TextWidth(shown.c_str(), f), ty, shown.c_str(), f, on ? kSelText : kText);
				ty += int(lineH);
				const int bx = pad + inner, bw = avail, by = ty + int(f * 0.35f), bh = std::max(4, barH);
				Rect(c, bx, by, bw, bh, on ? kSelText : kLine, on ? 0.35f : 1.0f);
				Rect(c, bx, by, int(bw * it.series), bh, on ? kSelText : kStripe[3]);
				const int knob = int(f * 0.7f);
				Rect(c, bx + int((bw - knob) * it.series), by + bh / 2 - knob / 2, knob, knob, on ? kSelText : kText);
				ty += int(f * 1.1f);
				for (const auto& t : it.sub) {
					Text(c, pad + inner, ty, t.c_str(), subF, on ? kSelText : kDim);
					ty += int(subF * 1.35f);
				}
				break;
			}
			case Web::Kind::kRule: Rect(c, pad, iy + it.h / 2, c.w - 2 * pad, 1, kLine); break;
			case Web::Kind::kChart: {
				int ty = iy;
				for (const auto& l : it.lines) {
					Text(c, pad + inner, ty, l.c_str(), noteF, kDim);
					ty += int(noteF * 1.4f);
				}
				const int gx = pad + inner, gw = avail, gh = int(H * 0.17f), gy = ty + int(f * 0.15f);
				Rect(c, gx, gy, gw, gh, kPanel, 0.75f);
				const auto& v = b.series;
				if (v.size() < 2) {
					TextCentered(c, gx + gw / 2, gy + gh / 2 - int(noteF * 0.6f), Tr("数据不足"), noteF, kDim);
					break;
				}
				float lo = *std::min_element(v.begin(), v.end()), hi = *std::max_element(v.begin(), v.end());
				if (hi - lo < 1e-3f) hi = lo + 1.0f;
				const float ctop = float(gy) + gh * 0.12f, span = gh * 0.76f;
				auto px = [&](std::size_t a_i) { return float(gx) + float(gw - 1) * float(a_i) / float(v.size() - 1); };
				auto py = [&](float a_v) { return ctop + span * (1.0f - (a_v - lo) / (hi - lo)); };
				for (int x = gx; x < gx + gw; ++x) {  // area under the line
					const float t = float(x - gx) / float(gw - 1) * float(v.size() - 1);
					const std::size_t i0 = std::min(v.size() - 2, std::size_t(t));
					const float yv = py(v[i0] + (v[i0 + 1] - v[i0]) * (t - float(i0)));
					for (int y = int(yv); y < gy + gh; ++y) c.Blend(x, y, kStripe[3], 0.18f);
				}
				for (std::size_t i = 0; i + 1 < v.size(); ++i) {  // the line, 2 px
					const float x0 = px(i), y0 = py(v[i]), x1 = px(i + 1), y1 = py(v[i + 1]);
					const int   steps = int(std::max(std::abs(x1 - x0), std::abs(y1 - y0)) * 2.0f) + 1;
					for (int k = 0; k <= steps; ++k) {
						const float t = float(k) / float(steps);
						const int   x = int(x0 + (x1 - x0) * t), y = int(y0 + (y1 - y0) * t);
						c.Blend(x, y, kText, 1.0f), c.Blend(x, y + 1, kText, 1.0f);
					}
				}
				Rect(c, int(px(v.size() - 1)) - 3, int(py(v.back())) - 3, 7, 7, kGold);
				char buf[32];
				std::snprintf(buf, sizeof(buf), "%.0f", hi);
				Text(c, gx + gw - int(noteF * 0.3f) - TextWidth(buf, noteF * 0.85f), gy + int(noteF * 0.1f), buf, noteF * 0.85f, kDim);
				std::snprintf(buf, sizeof(buf), "%.0f", lo);
				Text(c, gx + gw - int(noteF * 0.3f) - TextWidth(buf, noteF * 0.85f), gy + gh - int(noteF * 1.2f), buf, noteF * 0.85f, kDim);
				break;
			}
			case Web::Kind::kNote: {
				int ty = iy;
				for (const auto& l : it.lines) {
					Text(c, pad + inner, ty, l.c_str(), noteF, kDim);
					ty += int(noteF * 1.4f);
				}
				break;
			}
			case Web::Kind::kImage: {
				if (it.image && !it.image->px.empty()) {
					const auto& im = *it.image;
					const int   ox = pad + inner + (avail - im.w) / 2;
					for (int yy = 0; yy < im.h; ++yy) {
						for (int xx = 0; xx < im.w; ++xx) {
							const auto* p = &im.px[(std::size_t(yy) * im.w + xx) * 4];
							c.Blend(ox + xx, iy + yy, { p[0], p[1], p[2] }, p[3] / 255.0f);
						}
					}
				} else {
					const int bh = int(f * 2.4f);
					Frame(c, pad + inner, iy, avail, bh, 1, kLine);
					TextCentered(c, c.w / 2, iy + bh / 2 - int(f * 0.45f), it.image ? Tr("图片无法加载") : Tr("图片加载中…"), f * 0.75f, kDim);
				}
				break;
			}
			default: break;
			}
		}
		c.clipY0 = saveY0;
		c.clipY1 = saveY1;
		if (maxScroll > 0) ScrollBar(c, top, g_webViewH, cy, a_scroll);
	}

	// the page key of an external app's page (g_webDrawnKey, slider values)
	std::string ExtKey(int a_slot)
	{
		const auto& e = g_ext[std::size_t(a_slot)];
		return "ext:" + e.desc.id + "/" + e.extra.id;
	}

	// the selected link of the last layout is a slider (g_lock held)
	bool OnSlider(const std::string& a_key, int a_sel)
	{
		return g_webDrawnKey == a_key && a_sel >= 0 && a_sel < int(g_webLinks.size()) && g_webLinks[std::size_t(a_sel)].slider;
	}

	// an external app's page (StarPhoneAPI.h): the blocks it last gave, drawn like a SolNet page
	void DrawExt(Canvas& c, const State& s, int a_y)
	{
		const int slot = s.openedApp - kBuiltinApps;
		if (slot < 0 || slot >= int(g_ext.size())) return;
		auto&       e = g_ext[std::size_t(slot)];
		const float H = float(c.h);
		const int   pad = Pad(c);
		const auto  key = ExtKey(slot);
		const auto  backLabel = Tr("返回");
		const int   bottom = OnSlider(key, e.sel) ? Prompts(c, { { "←→", Tr("调整数量") }, { "Enter", Tr("确认") }, { Tr("退格"), backLabel } }) :
		                                            Prompts(c, { { "Enter", Tr("打开") }, { Tr("退格"), backLabel } });
		const float tf = std::max(18.0f, H * 0.062f);
		const auto  title = e.page.title.Empty() ? (Lang::English() ? e.desc.nameEn : e.desc.nameZh) : e.page.title.Get();
		const int   top = Header(c, a_y, Fit(title, tf, c.w - 2 * pad).c_str());
		if (!e.hasPage) {
			g_webDrawnKey.clear();
			g_webLinks.clear();
			TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("加载中…"), std::max(13.0f, H * 0.04f), kDim);
			return;
		}
		DrawBlocks(c, top, bottom - int(H * 0.01f), e.page.blocks, e.desc.dir, key, e.sel, e.scroll, kExtPage, false);
	}

	void DrawWeb(Canvas& c, const State& s, int a_y)
	{
		if (g_webCur.site < 0 || g_webCur.site >= int(Web::Sites().size())) {
			g_webCur.site = -1;
			DrawWebBookmarks(c, s, a_y);
		} else {
			DrawWebSite(c, s, a_y);
		}
		if (g_kbd.open) DrawKeyboard(c);
		else if (g_webPopup >= 0) DrawPopup(c);
	}

	void DrawPlaceholder(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h);
		Prompts(c, { { Tr("退格"), Tr("返回") } });
		const int y = Header(c, a_y, Tr(kApps[s.openedApp].label));
		TextCentered(c, c.w / 2, y + int(H * 0.14f), Tr("即将推出"), std::max(16.0f, H * 0.055f), kDim);
	}

	int Depth(int a_page)
	{
		switch (a_page) {
		case kHome: return 0;
		case kQuestDetailPage:
		case kGridPage:
		case kCallPage: return 2;
		case kPhotoPage: return 3;
		default: return 1;
		}
	}

	// Charge app: the battery, whether a charger is here, Enter to connect. Empty battery or charging: a black screen
	// (the game is faded out while charging, so only the empty-battery screen is really seen)
	void DrawCharge(Canvas& c, const State& s, int a_y)
	{
		const float H = float(c.h);
		const float f = std::max(13.0f, H * 0.044f);
		const bool  dark = g_battery <= 0 || s.chargeStep == 1;
		if (dark) {
			Rect(c, 0, 0, c.w, c.h, { 0, 0, 0 });
			if (s.chargeStep == 1) {
				TextCentered(c, c.w / 2, c.h / 2 - int(f), Tr("充电中…按任意键"), f, kDim);
				return;
			}
		}
		const char* back = dark ? Tr("收起") : Tr("返回");
		const int bottom = g_canCharge ? Prompts(c, { { "Enter", Tr("连接充电器") }, { Tr("退格"), back } }) : Prompts(c, { { Tr("退格"), back } });
		int y = dark ? int(H * 0.2f) : Header(c, a_y, Tr("充电"));
		// battery outline with the level (smaller when the usage list is shown)
		const float scale = dark ? 1.0f : 0.72f;
		const int   bw = int(c.w * 0.36f * scale), bh = int(bw * 0.5f), bx = c.w / 2 - bw / 2, by = y + int(H * (dark ? 0.06f : 0.03f));
		const Rgb   col = g_battery <= 20 ? kWarn : kText;
		Frame(c, bx, by, bw, bh, 3, dark ? kDim : kText);
		Rect(c, bx + bw, by + bh / 3, std::max(4, bw / 20), bh / 3, dark ? kDim : kText);
		Rect(c, bx + 7, by + 7, int((bw - 14) * std::clamp(g_battery, 0, 100) / 100.0f), bh - 14, col);
		char pct[16];
		std::snprintf(pct, sizeof(pct), "%d%%", std::clamp(g_battery, 0, 100));
		y = by + bh + int(H * (dark ? 0.04f : 0.02f));
		TextCentered(c, c.w / 2, y, dark ? Tr("电量耗尽") : pct, f * (dark ? 1.6f : 1.3f), dark ? kWarn : kText);
		y += int(f * (dark ? 2.6f : 1.75f));
		if (g_canCharge) {
			TextCentered(c, c.w / 2, y, Tr("已找到充电器"), f, kText);
			y += int(f * 1.1f);
		} else {
			TextCentered(c, c.w / 2, y, Tr("附近没有充电器"), f, kDim);
			TextCentered(c, c.w / 2, y + int(f * 1.6f), Tr("仅限前哨站、家园飞船和房产"), f * 0.85f, kDim);
			y += int(f * 2.8f);
		}
		if (dark) return;
		// usage since the last full charge, biggest first: name, bar, percent on one row
		const int   pad = Pad(c);
		const float sf = f * 0.82f;
		y += int(f * 0.6f);
		const int limit = bottom - int(H * 0.01f);
		// heading, a line, and the screen-on time on the right
		char buf[48];
		const int mins = int(g_screenSeconds / 60.0);
		if (mins >= 60) std::snprintf(buf, sizeof(buf), "%d h %d min", mins / 60, mins % 60);
		else std::snprintf(buf, sizeof(buf), "%d min", mins);
		const std::string screenOn = std::string(Tr("亮屏")) + " " + buf;
		const float       hf = sf * 0.92f;
		Text(c, pad, y, Tr("自上次充满"), hf, kStripe[1]);
		const int gw = TextWidth(Tr("自上次充满"), hf) + int(sf * 0.6f);
		const int sw = g_drainOff ? 0 : TextWidth(screenOn.c_str(), hf);
		const bool below = sw && gw + sw + int(sf * 0.6f) > c.w - 2 * pad;  // no room beside the heading
		if (sw && !below) Text(c, c.w - pad - sw, y, screenOn.c_str(), hf, kDim);
		Rect(c, pad + gw, y + int(sf * 0.6f), std::max(0, c.w - 2 * pad - gw - (sw && !below ? sw + int(sf * 0.6f) : 0)), 1, kLine);
		y += int(sf * 1.6f);
		if (below) {
			Text(c, pad, y, screenOn.c_str(), hf, kDim);
			y += int(sf * 1.4f);
		}
		if (g_drainOff) {
			Text(c, pad, y, Tr("电池消耗已关闭（设置）"), sf, kDim);
			return;
		}
		auto   uses = g_batteryUses;
		double total = 0;
		for (const auto& u : uses) total += u.second;
		std::erase_if(uses, [](const auto& u) { return u.second < 0.05; });
		std::sort(uses.begin(), uses.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
		if (uses.empty()) {
			Text(c, pad, y, Tr("还没有用过电"), sf, kDim);
			return;
		}
		const int rowH = int(sf * 1.38f);
		// more users than rows: the last row adds up the rest as "其他"
		const int rows = std::max(1, (limit - y - int(sf * 1.2f)) / rowH + 1);
		if (int(uses.size()) > rows) {
			double rest = 0;
			for (std::size_t i = std::size_t(rows - 1); i < uses.size(); ++i) rest += uses[i].second;
			uses.resize(std::size_t(rows - 1));
			uses.emplace_back("其他", rest);
		}
		int nameW = 0;
		for (const auto& u : uses) nameW = std::max(nameW, TextWidth(Tr(u.first.c_str()), sf));
		const int pctW = TextWidth("100.0%", sf);
		const int x0 = pad + nameW + int(sf * 0.7f), x1 = c.w - pad - pctW - int(sf * 0.7f);
		const int barH = std::max(4, int(sf * 0.32f));
		for (const auto& [name, used] : uses) {
			if (y + int(sf * 1.2f) > limit) break;
			std::snprintf(buf, sizeof(buf), "%.1f%%", used);
			Text(c, pad, y, Tr(name.c_str()), sf, kText);
			Text(c, c.w - pad - TextWidth(buf, sf), y, buf, sf, kDim);
			const int bary = y + int(sf * 0.62f) - barH / 2;
			Rect(c, x0, bary, std::max(0, x1 - x0), barH, kPanel);
			Rect(c, x0, bary, std::max(2, int((x1 - x0) * used / std::max(total, 0.001))), barH, kText);
			y += rowH;
		}
	}

	void DrawPage(Canvas& c, const State& s)
	{
		g_rows.page = s.page;
		g_rows.items.clear();
		g_rows.top = g_rows.bottom = 0;
		if (s.page == kChargePage && (g_battery <= 0 || s.chargeStep == 1)) {
			g_statusBottom = 0;
			DrawCharge(c, s, 0);
			return;
		}
		const int y = StatusBar(c, s);
		g_statusBottom = y;
		switch (s.page) {
		case kHome: DrawHome(c, s, y); break;
		case kSettingsPage: DrawSettings(c, s, y); break;
		case kCameraPage: DrawCamera(c, s, y); break;
		case kGalleryPage: DrawAlbums(c, s, y); break;
		case kPhotoPage: DrawPhoto(c, s, y); break;
		case kGridPage: DrawGrid(c, s, y); break;
		case kContactsPage: DrawContacts(c, s, y); break;
		case kCallPage: DrawCall(c, s, y); break;
		case kRadarPage: DrawRadar(c, s, y); break;
		case kQuestsPage: DrawQuests(c, s, y); break;
		case kQuestDetailPage: DrawQuestDetail(c, s, y); break;
		case kInfoPage: DrawInfo(c, s, y); break;
		case kCalendarPage: DrawCalendar(c, s, y); break;
		case kMessagesPage: DrawMessages(c, s, y); break;
		case kMusicPage: DrawMusic(c, s, y); break;
		case kMusicListPage: DrawMusicList(c, s, y); break;
		case kWebPage: DrawWeb(c, s, y); break;
		case kChargePage: DrawCharge(c, s, y); break;
		case kExtPage: DrawExt(c, s, y); break;
		default: DrawPlaceholder(c, s, y); break;
		}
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
		if (a_now >= g_bannerUntil) return -1.0f;
		const float left = std::chrono::duration<float>(g_bannerUntil - a_now).count();
		const float age = 4.0f - left;  // PushMessage shows a banner for 4 s
		if (left < kBannerOut) return Spring(left / kBannerOut);
		return SpringBouncy(age / kBannerIn);
	}
}

namespace Ui
{
	bool Init(LogFn a_log)
	{
		g_log = a_log;
		g_fontOk = LoadFont();
		return g_fontOk;
	}

	void SetGameTime(std::uint32_t a_year, std::uint32_t a_month, std::uint32_t a_day, float a_hour)
	{
		std::lock_guard lk(g_lock);
		// the GameYear global holds 330 for the year the game shows as 2330 (seen in game)
		g_state.year = a_year < 1000 ? a_year + 2000 : a_year;
		g_state.month = a_month;
		g_state.day = a_day;
		g_state.hour = a_hour;
	}

	void SetOrientation(int a_rotateDeg, bool a_mirror, float a_aspect)
	{
		std::lock_guard lk(g_lock);
		g_state.rotate = ((a_rotateDeg % 360) + 360) % 360 / 90 * 90;
		g_state.mirror = a_mirror;
		g_state.aspect = std::clamp(a_aspect, 0.2f, 5.0f);
	}

	// Up / Down over the links of the last laid-out block page (g_webLinks, g_lock held): the next link in view, else
	// a scroll step; false when nothing moved
	static bool BlockNav(Key a_key, bool a_laid, int& a_sel, int& a_scroll)
	{
		const int nl = a_laid ? int(g_webLinks.size()) : 0;
		const int view = g_webViewH;
		const int step = std::max(1, view * 2 / 5);
		const int maxScroll = a_laid ? std::max(0, g_webContentH - view) : 0;
		if (a_key == Key::kDown) {
			int next = a_sel + 1;
			if (a_sel < 0) {
				next = 0;
				while (next < nl && g_webLinks[std::size_t(next)].y < a_scroll) ++next;
			}
			if (next < nl && g_webLinks[std::size_t(next)].y < a_scroll + view + view / 2) {
				a_sel = next;
				const auto& l = g_webLinks[std::size_t(next)];
				if (l.y + l.h > a_scroll + view) a_scroll = std::min(maxScroll, l.y + l.h - view);
				if (l.y < a_scroll) a_scroll = l.y;
			} else {
				if (a_scroll >= maxScroll) return false;
				a_scroll = std::min(maxScroll, a_scroll + step);
				if (a_sel >= 0 && a_sel < nl && g_webLinks[std::size_t(a_sel)].y < a_scroll) a_sel = -1;
			}
			return true;
		}
		int prev = a_sel - 1;
		if (a_sel < 0) {
			prev = nl - 1;
			while (prev >= 0 && g_webLinks[std::size_t(prev)].y + g_webLinks[std::size_t(prev)].h > a_scroll + view) --prev;
		}
		if (prev >= 0 && prev < nl && g_webLinks[std::size_t(prev)].y + g_webLinks[std::size_t(prev)].h > a_scroll - view / 2) {
			a_sel = prev;
			const auto& l = g_webLinks[std::size_t(prev)];
			if (l.y < a_scroll) a_scroll = std::max(0, l.y);
			if (l.y + l.h > a_scroll + view) a_scroll = std::min(maxScroll, l.y + l.h - view);
		} else if (a_scroll > 0) {
			a_scroll = std::max(0, a_scroll - step);
			if (a_sel >= 0 && a_sel < nl && g_webLinks[std::size_t(a_sel)].y + g_webLinks[std::size_t(a_sel)].h > a_scroll + view) a_sel = -1;
		} else if (a_sel >= 0) {
			a_sel = -1;
		} else {
			return false;
		}
		return true;
	}

	// Left / Right on the selected slider of the last laid-out page (g_lock held): its number; false when the
	// selection is no slider or the number is at its end
	static bool SliderStep(const std::string& a_pageKey, int a_sel, bool a_right)
	{
		if (!OnSlider(a_pageKey, a_sel)) return false;
		const auto& l = g_webLinks[std::size_t(a_sel)];
		const auto  now = std::chrono::steady_clock::now();
		g_sliderStreak = now - g_sliderLast < std::chrono::milliseconds(250) ? g_sliderStreak + 1 : 0;
		g_sliderLast = now;
		// held down: steps grow (1, then a fiftieth, then a tenth of the range)
		const int range = l.hi - l.lo;
		const int step = g_sliderStreak < 8 ? 1 : g_sliderStreak < 24 ? std::max(1, range / 50) : std::max(1, range / 10);
		const int next = std::clamp(l.value + (a_right ? step : -step), l.lo, l.hi);
		if (next == l.value) return false;
		g_webSliders[a_pageKey + "#" + std::to_string(a_sel)] = next;
		if (g_webSliders.size() > 200) g_webSliders.erase(g_webSliders.begin());
		return true;
	}

	Action Input(Key a_key, Feedback* a_feedback)
	{
		if (a_feedback) *a_feedback = Feedback::kNone;
		std::lock_guard lk(g_lock);
		auto&           st = g_state;
		const int       before = st.page;
		const int       n = AppCount();
		const int       cols = g_homeCols;  // as last drawn (8 in landscape)
		Action          act = Action::kNone;
		int             webMove = 0;  // browser page change inside the app: 1 forward, -1 back
		if (g_battery <= 0 && st.page != kChargePage) {  // empty: only the Charge page
			st.page = kChargePage;
			st.openedApp = kAppCharge;
			st.chargeStep = 0;
		}
		if (a_key == Key::kBackHold) {  // back to the open app's first page: open it again from the home screen
			if (st.page == kHome || st.page == kChargePage) return Action::kNone;
			const bool deepWeb = st.page == kWebPage && (g_webCur.site >= 0 || g_kbd.open || g_webPopup >= 0);
			if (st.page == PageFor(st.openedApp) && !deepWeb) return Action::kNone;
			st.homeSel = st.openedApp;
			st.page = kHome;
			a_key = Key::kEnter;
		}
		switch (st.page) {
		case kHome:
			switch (a_key) {
			case Key::kLeft: st.homeSel = (st.homeSel + n - 1) % n; break;
			case Key::kRight: st.homeSel = (st.homeSel + 1) % n; break;
			case Key::kUp:
				if (st.homeSel >= cols) st.homeSel -= cols;
				break;
			case Key::kDown:
				if (st.homeSel + cols < n) st.homeSel += cols;
				else if (st.homeSel / cols < (n - 1) / cols) st.homeSel = n - 1;  // short last row
				break;
			case Key::kEnter:
				st.openedApp = st.homeSel;
				st.page = PageFor(st.homeSel);
				st.setSel = 0;
				st.questScroll = 0;
				st.detailScroll = 0;
				st.infoScroll = 0;
				st.msgScroll = 0;
				st.msgConfirm = false;
				if (st.page == kQuestsPage) {
					g_questsLoaded = false;
					g_questFirst = 0;
				}
				if (st.page == kInfoPage) {
					g_infoPage = Ui::Info::kNone;  // "loading" until the game thread fills it
					g_infoRows.clear();
				}
				if (st.page == kMessagesPage) {
					g_unread = 0;
				}
				if (st.page == kGalleryPage) {
					ReloadPhotos(st.galFilter);
					st.albumSel = 0;
					st.galIndex = 0;
					st.galConfirm = false;
				}
				if (st.page == kContactsPage) {
					g_contactsLoaded = false;
					st.contactSel = 0;
				}
				if (st.page == kRadarPage) {
					g_radarLoaded = false;
				}
				if (st.page == kMusicListPage) {
					Music::Rescan();
					st.musicSel = std::max(0, Music::Get().index);  // the loaded track
				}
				if (st.page == kWebPage) {
					g_webCur = {};
					g_webBack.clear();
					g_kbd = {};
					g_webPopup = -1;
					g_webBookmark = 0;
					g_webStartCol = 0;
				}
				break;
			default: return Action::kNone;
			}
			break;
		case kSettingsPage:
			switch (a_key) {
			case Key::kUp: st.setSel = (st.setSel + kSettingsRows - 1) % kSettingsRows; break;
			case Key::kDown: st.setSel = (st.setSel + 1) % kSettingsRows; break;
			case Key::kLeft:
			case Key::kRight: {
				const int dir = a_key == Key::kRight ? 1 : -1;
				if (st.setSel == 0) {
					st.brightness = std::clamp(st.brightness + dir * 10, 30, 100);
				} else if (st.setSel == 1) {
					const int k = int(std::size(kOpenKeys));
					st.openKey = (st.openKey + dir + k) % k;
				} else if (st.setSel == 2) {
					st.sound = !st.sound;
				} else if (st.setSel == 3) {
					st.vibration = !st.vibration;
				} else if (st.setSel == 4) {
					st.language = (st.language + dir + 3) % 3;  // auto / 中文 / English
					Lang::SetMode(st.language);
				} else if (st.setSel == 5) {
					const int k = int(Gamepad::Open::kCount);
					st.padOpen = (st.padOpen + dir + k) % k;
				} else {
					st.battery = (st.battery + dir + 3) % 3;  // off / light / real
				}
				act = Action::kSettingsChanged;
				break;
			}
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		case kQuestsPage:
			switch (a_key) {
			case Key::kUp: st.questScroll = std::max(0, st.questScroll - 1); break;
			case Key::kDown: st.questScroll = std::min(std::max(0, int(g_quests.size()) - 1), st.questScroll + 1); break;
			case Key::kEnter:
				if (g_quests.empty()) {
					return Action::kNone;
				}
				st.page = kQuestDetailPage;
				st.detailScroll = 0;
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		case kQuestDetailPage: {
			const int nd = g_quests.empty() ? 0 : int(g_quests[std::clamp(st.questScroll, 0, int(g_quests.size()) - 1)].details.size());
			switch (a_key) {
			case Key::kUp: st.detailScroll = std::max(0, st.detailScroll - 1); break;
			case Key::kDown: st.detailScroll = std::min(std::max(0, nd - 1), st.detailScroll + 1); break;
			case Key::kEnter:
				if (g_quests.empty()) {
					return Action::kNone;
				}
				act = Action::kToggleTrack;
				break;
			case Key::kBack: st.page = kQuestsPage; break;
			default: return Action::kNone;
			}
			break;
		}
		case kInfoPage:
			switch (a_key) {
			case Key::kUp: st.infoScroll = std::max(0, st.infoScroll - 1); break;
			case Key::kDown: st.infoScroll = std::min(std::max(0, int(g_infoRows.size()) - 1), st.infoScroll + 1); break;
			case Key::kLeft:
			case Key::kRight:
				if (st.openedApp != kAppProfile) return Action::kNone;
				st.infoTab = (st.infoTab + (a_key == Key::kRight ? 1 : kProfileTabCount - 1)) % kProfileTabCount;
				st.infoScroll = 0;
				g_infoPage = Ui::Info::kNone;  // "loading" until the game thread fills the new tab
				g_infoRows.clear();
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		case kMessagesPage: {
			const bool confirm = st.msgConfirm;
			st.msgConfirm = false;
			switch (a_key) {
			case Key::kUp: st.msgScroll = std::max(0, st.msgScroll - 1); break;
			case Key::kDown: st.msgScroll = std::min(std::max(0, int(g_messages.size()) - 1), st.msgScroll + 1); break;
			case Key::kEnter:
				if (g_messages.empty()) {
					return Action::kNone;
				}
				if (!confirm) {
					st.msgConfirm = true;
				} else {
					g_messages.clear();
					SaveMessages();
					st.msgScroll = 0;
				}
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		}
		case kCameraPage:
			if (a_key == Key::kEnter) {
				act = Action::kTakePhoto;
				std::lock_guard ck(g_camLock);
				g_camFlashUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
			} else if (a_key == Key::kUp) {
				act = Action::kOpenPhotoMode;
			} else if (a_key == Key::kLeft || a_key == Key::kRight) {
				const float z = std::clamp(g_camZoom.load() + (a_key == Key::kRight ? kZoomStep : -kZoomStep), kZoomMin, kZoomMax);
				g_camZoom = z;
				char buf[16];
				std::snprintf(buf, sizeof(buf), "%.1fx", z);
				std::lock_guard ck(g_camLock);
				g_camStatus = buf;
				g_camStatusUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
				++g_camSeq;
			} else if (a_key == Key::kDown) {
				const int i = (g_camFilter.load() + 1) % Camera::kFilterCount;
				g_camFilter = i;
				std::lock_guard ck(g_camLock);
				g_camStatus = Tr(Camera::kFilterNames[i]);
				g_camStatusUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1200);
				++g_camSeq;
			} else if (a_key == Key::kBack) {
				st.page = kHome;
			} else {
				return Action::kNone;
			}
			break;
		case kGalleryPage: {  // album list
			const int n = int(g_albums.size());
			switch (a_key) {
			case Key::kUp:
				if (n) st.albumSel = (st.albumSel + n - 1) % n;
				break;
			case Key::kDown:
				if (n) st.albumSel = (st.albumSel + 1) % n;
				break;
			case Key::kLeft:
			case Key::kRight:
				st.galFilter = (st.galFilter + (a_key == Key::kRight ? 1 : 2)) % 3;
				BuildAlbums(st.galFilter);
				st.albumSel = 0;
				break;
			case Key::kEnter:
				if (!n) {
					return Action::kNone;
				}
				OpenAlbum(st);
				st.galIndex = 0;
				st.galConfirm = false;
				g_gridReset = true;
				st.page = kGridPage;
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		}
		case kGridPage: {  // masonry grid of one album; galIndex is the selected photo
			const int  n = int(g_galFiles.size());
			const bool laid = int(g_gridItems.size()) == n;
			auto       centre = [](const GridItem& a) { return a.y + a.h / 2; };
			switch (a_key) {
			case Key::kUp:
			case Key::kDown: {
				if (!n) break;
				if (!laid) {
					st.galIndex = std::clamp(st.galIndex + (a_key == Key::kDown ? 1 : -1), 0, n - 1);
					break;
				}
				// the nearest photo above / below in the same column
				const auto& cur = g_gridItems[std::clamp(st.galIndex, 0, n - 1)];
				int         best = -1;
				for (int i = 0; i < n; ++i) {
					const auto& it = g_gridItems[i];
					if (it.x != cur.x) continue;
					const bool ok = a_key == Key::kDown ? it.y > cur.y : it.y < cur.y;
					if (ok && (best < 0 || std::abs(it.y - cur.y) < std::abs(g_gridItems[best].y - cur.y))) best = i;
				}
				if (best >= 0) st.galIndex = best;
				break;
			}
			case Key::kLeft:
			case Key::kRight: {
				if (!n) break;
				const int step = a_key == Key::kRight ? 1 : -1;
				if (!laid) {
					st.galIndex = std::clamp(st.galIndex + step, 0, n - 1);
					break;
				}
				// the next column over, nearest in height; past the outer column: the previous / next photo in time
				const auto& cur = g_gridItems[std::clamp(st.galIndex, 0, n - 1)];
				int         nextX = -1;
				for (const auto& it : g_gridItems) {
					if (step > 0 ? it.x > cur.x && (nextX < 0 || it.x < nextX) : it.x < cur.x && (nextX < 0 || it.x > nextX)) nextX = it.x;
				}
				int best = -1;
				for (int i = 0; nextX >= 0 && i < n; ++i) {
					if (g_gridItems[i].x != nextX) continue;
					if (best < 0 || std::abs(centre(g_gridItems[i]) - centre(cur)) < std::abs(centre(g_gridItems[best]) - centre(cur))) best = i;
				}
				st.galIndex = best >= 0 ? best : std::clamp(st.galIndex + step, 0, n - 1);
				break;
			}
			case Key::kEnter:
				if (!n) {
					return Action::kNone;
				}
				st.galConfirm = false;
				st.page = kPhotoPage;
				break;
			case Key::kBack: st.page = kGalleryPage; break;
			default: return Action::kNone;
			}
			break;
		}
		case kPhotoPage: {
			const int n = int(g_galFiles.size());
			const bool confirm = st.galConfirm;
			st.galConfirm = false;  // any other key cancels a pending delete
			switch (a_key) {
			case Key::kLeft:
			case Key::kUp:
				if (n) st.galIndex = (st.galIndex + n - 1) % n;
				break;
			case Key::kRight:
			case Key::kDown:
				if (n) st.galIndex = (st.galIndex + 1) % n;
				break;
			case Key::kEnter: {
				if (!n || g_albums.empty()) {
					return Action::kNone;
				}
				if (!confirm) {
					st.galConfirm = true;
					break;
				}
				const auto& album = g_albums[std::clamp(st.albumSel, 0, int(g_albums.size()) - 1)];
				const auto  idx = album.photos[std::clamp(st.galIndex, 0, int(album.photos.size()) - 1)];
				const auto  title = album.title;
				const bool  ok = Gallery::Delete(g_photos[idx]);
				Log("gallery: %s", ok ? "photo moved to the Recycle Bin" : "delete FAILED");
				ReloadPhotos(st.galFilter);
				// stay in the same album if it still has photos
				const auto it = std::find_if(g_albums.begin(), g_albums.end(), [&](const Album& a) { return a.title == title; });
				if (it == g_albums.end()) {
					st.albumSel = 0;
					st.page = kGalleryPage;
				} else {
					st.albumSel = int(it - g_albums.begin());
					OpenAlbum(st);
					st.galIndex = std::clamp(st.galIndex, 0, std::max(0, int(g_galFiles.size()) - 1));
				}
				break;
			}
			case Key::kBack: st.page = kGridPage; break;
			default: return Action::kNone;
			}
			break;
		}
		case kContactsPage: {
			const int n = int(g_contacts.size());
			switch (a_key) {
			case Key::kUp:
				if (n) st.contactSel = (st.contactSel + n - 1) % n;
				break;
			case Key::kDown:
				if (n) st.contactSel = (st.contactSel + 1) % n;
				break;
			case Key::kEnter:
				if (!n) {
					return Action::kNone;
				}
				g_callee = g_contacts[std::clamp(st.contactSel, 0, n - 1)];
				g_callResult.clear();
				st.page = kCallPage;
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		}
		case kCallPage:
			if (a_key == Key::kEnter) {
				if (g_callee.dead || !g_callee.formID) {
					return Action::kNone;
				}
				act = Action::kSummonContact;
				g_callResult = Tr("正在请求…");
			} else if (a_key == Key::kBack) {
				st.page = kContactsPage;
			} else {
				return Action::kNone;
			}
			break;
		case kMusicPage:
			switch (a_key) {
			case Key::kLeft: Music::Prev(); break;
			case Key::kRight: Music::Next(); break;
			case Key::kEnter: Music::Toggle(); break;
			case Key::kUp:
			case Key::kDown:
				st.musicVolume = std::clamp(st.musicVolume + (a_key == Key::kUp ? 10 : -10), 0, 100);
				Music::SetVolume(st.musicVolume);
				act = Action::kSettingsChanged;
				break;
			case Key::kBack:
				st.page = kMusicListPage;
				st.musicSel = std::max(0, Music::Get().index);
				break;
			default: return Action::kNone;
			}
			break;
		case kMusicListPage: {
			const auto m = Music::Get();
			const int  n = int(m.titles.size());
			switch (a_key) {
			case Key::kUp:
				if (!n) return Action::kNone;
				st.musicSel = (std::clamp(st.musicSel, 0, n - 1) + n - 1) % n;
				break;
			case Key::kDown:
				if (!n) return Action::kNone;
				st.musicSel = (std::clamp(st.musicSel, 0, n - 1) + 1) % n;
				break;
			case Key::kEnter:  // play the selected track (the loaded one plays on) and show the player
				if (!n) return Action::kNone;
				st.musicSel = std::clamp(st.musicSel, 0, n - 1);
				Music::Play(st.musicSel);
				st.page = kMusicPage;
				break;
			case Key::kRight:  // the player, for the loaded track
				if (m.index < 0) return Action::kNone;
				st.page = kMusicPage;
				break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		}
		case kWebPage: {
			auto&       w = g_webCur;
			const auto& sites = Web::Sites();
			auto        go = [&](WebLoc a_to) {
				g_webBack.push_back(w);
				if (g_webBack.size() > 40) g_webBack.erase(g_webBack.begin());
				w = std::move(a_to);
				if (Online()) g_webVisited.insert(WebKey(w));
				g_sel.page = -1;
				webMove = 1;
				// recent pages (newest first, one entry per page)
				const auto key = WebKey(w);
				std::erase_if(g_webRecent, [&](const WebFav& a_f) { return WebKey(a_f.loc) == key; });
				WebFav r;
				r.loc = w;
				r.loc.sel = -1;
				r.loc.scroll = 0;
				r.title = WebTitle(w);
				g_webRecent.insert(g_webRecent.begin(), std::move(r));
				if (g_webRecent.size() > 20) g_webRecent.pop_back();
				// a pop-up ad by chance (kPopupChance), only on forum pages and never on two forum pages in a row
				static std::minstd_rand rng(std::uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
				if (w.site >= 0 && w.site < int(sites.size()) && sites[std::size_t(w.site)].id == "forum") {
					++g_webOpens;
					if (g_webOpens >= 2 && ShowsAds(w) && std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < kPopupChance) {
						g_webPopup = int(std::uniform_int_distribution<std::size_t>(0, Web::Ads().size() - 1)(rng));
						g_webPopupSel = 0;
						g_webOpens = 0;
					}
				}
			};
			// the keyboard's query: its results page
			auto search = [&](const std::string& a_query) {
				const int site = Web::Find(g_kbd.site);
				if (site < 0) return;
				WebLoc to;
				to.site = site;
				to.page = g_kbd.prefix + a_query;
				to.title = std::string(Tr(g_kbd.title)) + a_query;
				go(std::move(to));
			};
			// a link that opens the keyboard: "#search" (SolSearch) or "#kbd:<site>:<page prefix>"
			auto keyboard = [&](const std::string& a_target) {
				if (a_target == "#search") {
					g_kbd = {};
				} else if (a_target.rfind("#kbd:", 0) == 0) {
					const auto colon = a_target.find(':', 5);
					if (colon == std::string::npos) return false;
					g_kbd = {};
					g_kbd.site = a_target.substr(5, colon - 5);
					g_kbd.prefix = a_target.substr(colon + 1);
					g_kbd.title = g_kbd.site == "market" ? "搜索物品：" : "搜索：";
				} else {
					return false;
				}
				g_kbd.open = true;
				return true;
			};
			if (g_kbd.open) {  // on-screen keyboard
				const auto& rows = KbdRows();
				auto&       k = g_kbd;
				switch (a_key) {
				case Key::kLeft: k.col = (k.col + int(rows[std::size_t(k.row)].size()) - 1) % int(rows[std::size_t(k.row)].size()); break;
				case Key::kRight: k.col = (k.col + 1) % int(rows[std::size_t(k.row)].size()); break;
				case Key::kUp:
				case Key::kDown: {
					const int unit = KbdUnit(rows[std::size_t(k.row)], k.col);
					k.row = (k.row + (a_key == Key::kDown ? 1 : int(rows.size()) - 1)) % int(rows.size());
					k.col = KbdKeyAt(rows[std::size_t(k.row)], unit);
					break;
				}
				case Key::kEnter: {
					const char v = rows[std::size_t(k.row)][std::size_t(k.col)].value;
					if (v == '\b') {
						if (!k.text.empty()) k.text.pop_back();
					} else if (v == '\n') {
						std::string q = k.text;
						while (!q.empty() && q.back() == ' ') q.pop_back();
						while (!q.empty() && q.front() == ' ') q.erase(0, 1);
						if (q.empty()) return Action::kNone;
						for (auto& ch : q) {
							if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
						}
						k.open = false;
						search(q);
						if (a_feedback) *a_feedback = Feedback::kOpen;
						break;
					} else if (k.text.size() < 24 && !(v == ' ' && (k.text.empty() || k.text.back() == ' '))) {
						k.text += v;
					}
					if (a_feedback) *a_feedback = Feedback::kAction;
					break;
				}
				case Key::kBack:
					if (!k.text.empty()) {
						k.text.pop_back();
					} else {
						k.open = false;
						if (a_feedback) *a_feedback = Feedback::kBack;
					}
					break;
				default: return Action::kNone;
				}
				break;
			}
			if (g_webPopup >= 0) {  // pop-up ad: pick "view" or "close"; Back closes it
				const auto& ads = Web::Ads();
				const int   ad = g_webPopup;
				switch (a_key) {
				case Key::kLeft:
				case Key::kRight:
				case Key::kUp:
				case Key::kDown: g_webPopupSel = 1 - g_webPopupSel; break;
				case Key::kEnter:
					g_webPopup = -1;
					if (g_webPopupSel == 0 && ad < int(ads.size())) {
						WebLoc to;
						WebLoc from = w;
						if (from.site < 0) from.site = 0;
						if (WebResolve(from, ads[std::size_t(ad)].target, to)) {
							go(std::move(to));
							g_webPopup = -1;  // never two in a row
							if (a_feedback) *a_feedback = Feedback::kOpen;
							break;
						}
					}
					if (a_feedback) *a_feedback = Feedback::kBack;
					break;
				case Key::kBack:
					g_webPopup = -1;
					if (a_feedback) *a_feedback = Feedback::kBack;
					break;
				default: return Action::kNone;
				}
				break;
			}
			if (w.site < 0) {  // start page (portal)
				const auto rows = StartRows();
				const int  nr = int(rows.size());
				int        sel = std::clamp(g_webBookmark, 0, nr - 1);
				if (rows[std::size_t(sel)].kind == 4) sel = StartStep(rows, sel, 1);
				const auto& row = rows[std::size_t(sel)];
				const int   col = std::clamp(g_webStartCol, 0, int(row.cells.size()) - 1);
				// Up / Down keep the column in tile rows (nearest tile when the row is shorter)
				auto vertical = [&](int a_dir) {
					const int next = StartStep(rows, sel, a_dir);
					if (next == sel) return false;
					const int from = row.kind == 5 ? col : 0;
					g_webBookmark = next;
					g_webStartCol = std::min(from, int(rows[std::size_t(next)].cells.size()) - 1);
					return true;
				};
				switch (a_key) {
				case Key::kUp:
					if (!vertical(-1)) return Action::kNone;
					break;
				case Key::kDown:
					if (!vertical(1)) return Action::kNone;
					break;
				case Key::kLeft:
					if (row.kind != 5 || col <= 0) return Action::kNone;
					g_webStartCol = col - 1;
					break;
				case Key::kRight: {
					if (row.kind == 5) {
						if (col + 1 >= int(row.cells.size())) return Action::kNone;
						g_webStartCol = col + 1;
						break;
					}
					const auto& cell = row.cells[0];
					if (row.kind != 1 || cell.index < 0 || cell.index >= int(g_webFavs.size())) return Action::kNone;
					g_webFavs.erase(g_webFavs.begin() + cell.index);
					SaveFavs();
					{  // stay on the favourites: the next one moves up into this row, else the row above
						const auto after = StartRows();
						int        next = std::clamp(sel, 0, int(after.size()) - 1);
						if (after[std::size_t(next)].kind != 1) next = StartStep(after, next, -1);
						g_webBookmark = next;
						g_webStartCol = 0;
					}
					break;
				}
				case Key::kEnter: {
					if (row.kind == 0) {
						g_kbd = {};
						g_kbd.open = true;
						break;
					}
					const auto& cell = row.cells[std::size_t(col)];
					if (cell.loc.site < 0 || cell.loc.site >= int(sites.size())) return Action::kNone;
					WebLoc to = cell.loc;
					to.sel = -1;
					to.scroll = 0;
					go(std::move(to));
					break;
				}
				case Key::kBack:  // the start page is the top of the browser
					g_webBack.clear();
					st.page = kHome;
					break;
				default: return Action::kNone;
				}
				break;
			}
			const bool laid = g_webDrawnKey == WebKey(w);
			const int  nl = laid ? int(g_webLinks.size()) : 0;
			switch (a_key) {
			case Key::kDown:
			case Key::kUp:
				if (!BlockNav(a_key, laid, w.sel, w.scroll)) return Action::kNone;
				break;
			case Key::kEnter: {
				if (w.sel < 0 || w.sel >= nl) return Action::kNone;
				const auto& link = g_webLinks[std::size_t(w.sel)];
				if (keyboard(link.target)) {  // a search box: the on-screen keyboard
					if (a_feedback) *a_feedback = Feedback::kOpen;
					break;
				}
				WebLoc to;
				if (!WebResolve(w, link.target, to)) {
					Log("web: link target '%s' not found", link.target.c_str());
					return Action::kNone;
				}
				if (!to.page.empty() && to.page[0] == '@') to.title = link.label;
				go(std::move(to));
				break;
			}
			case Key::kLeft:
			case Key::kRight: {
				if (OnSlider(WebKey(w), w.sel)) {  // a number picker
					if (!SliderStep(WebKey(w), w.sel, a_key == Key::kRight)) return Action::kNone;
					break;
				}
				if (a_key == Key::kLeft) return Action::kNone;  // Back goes back
				// Right: add to / remove from the favourites
				const auto key = WebKey(w);
				const auto it = std::find_if(g_webFavs.begin(), g_webFavs.end(), [&](const WebFav& a_f) { return WebKey(a_f.loc) == key; });
				if (it != g_webFavs.end()) {
					g_webFavs.erase(it);
				} else {
					WebFav f;
					f.loc = w;
					f.loc.sel = -1;
					f.loc.scroll = 0;
					f.title = WebTitle(w);
					g_webFavs.push_back(std::move(f));
				}
				SaveFavs();
				if (a_feedback) *a_feedback = Feedback::kAction;
				break;
			}
			case Key::kBack: {
				// like a phone browser: the previous page (where it was scrolled to), the start page when there is none
				if (!g_webBack.empty()) {
					w = g_webBack.back();
					g_webBack.pop_back();
				} else {
					w = {};
				}
				g_sel.page = -1;
				webMove = -1;
				break;
			}
			default: return Action::kNone;
			}
			break;
		}
		case kExtPage: {  // an external app: links and Back go to the app as events (Ui::ExtPump)
			const int slot = st.openedApp - kBuiltinApps;
			if (slot < 0 || slot >= int(g_ext.size())) {
				st.page = kHome;
				break;
			}
			auto&      e = g_ext[std::size_t(slot)];
			const auto key = ExtKey(slot);
			const bool laid = g_webDrawnKey == key;
			switch (a_key) {
			case Key::kDown:
			case Key::kUp:
				if (!BlockNav(a_key, laid, e.sel, e.scroll)) return Action::kNone;
				break;
			case Key::kLeft:
			case Key::kRight:
				if (!SliderStep(key, e.sel, a_key == Key::kRight)) return Action::kNone;
				break;
			case Key::kEnter:
				if (!laid || e.sel < 0 || e.sel >= int(g_webLinks.size())) return Action::kNone;
				g_extQueue.push_back({ kExtLink, slot, g_webLinks[std::size_t(e.sel)].target });
				break;
			case Key::kBack:
				if (!e.extra.back.empty()) {
					g_extQueue.push_back({ kExtLink, slot, e.extra.back });
					if (a_feedback) *a_feedback = Feedback::kBack;
					++g_version;
					return act;
				}
				st.page = kHome;
				break;
			default: return Action::kNone;
			}
			break;
		}
		case kChargePage:
			if (st.chargeStep == 1) {  // faded out: any key fills the battery
				st.chargeStep = 0;
				st.page = kHome;
				act = Action::kFinishCharge;
				break;
			}
			switch (a_key) {
			case Key::kEnter:
				if (!g_canCharge) return Action::kNone;
				st.chargeStep = 1;
				act = Action::kStartCharge;
				break;
			case Key::kBack:
				if (g_battery <= 0) {
					act = Action::kPutAway;
					break;
				}
				st.page = kHome;
				break;
			default: return Action::kNone;
			}
			break;
		case kRadarPage:
			switch (a_key) {
			case Key::kLeft: st.radarRange = std::max(0, st.radarRange - 1); break;
			case Key::kRight: st.radarRange = std::min(int(std::size(kRadarRanges)) - 1, st.radarRange + 1); break;
			case Key::kBack: st.page = kHome; break;
			default: return Action::kNone;
			}
			break;
		default:
			if (a_key != Key::kBack) {
				return Action::kNone;
			}
			st.page = kHome;
			break;
		}
		if (a_feedback) {
			*a_feedback = st.page != before ? (Depth(st.page) > Depth(before) ? Feedback::kOpen : Feedback::kBack) :
			              a_key == Key::kEnter ? Feedback::kAction :
			              a_key == Key::kBack  ? Feedback::kBack :
			                                     Feedback::kMove;
		}
		if (webMove && st.page == before) {
			if (a_feedback) *a_feedback = webMove > 0 ? Feedback::kOpen : Feedback::kBack;
			g_pending = webMove > 0 ? Anim::kPush : Anim::kPop;
			g_animating = true;
		}
		if (st.page != before) {
			g_pending = before == kHome ? Anim::kLaunch :
			            st.page == kHome ? Anim::kClose :
			            Depth(st.page) > Depth(before) ? Anim::kPush :
			                                              Anim::kPop;
			g_pendingTile = st.openedApp;
			g_animating = true;  // raise the screen writer's frame rate before the next Render
		}
		g_camOpen = st.page == kCameraPage;
		++g_version;
		return act;
	}

	void OnOpen()
	{
		std::lock_guard lk(g_lock);
		g_state.page = g_battery <= 0 ? kChargePage : kHome;
		g_state.openedApp = g_battery <= 0 ? int(kAppCharge) : g_state.openedApp;
		g_state.chargeStep = 0;
		g_camOpen = false;
		g_signal = -1;  // measured again by the game thread (the player may have moved since)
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
		const int app = g_state.openedApp;
		if (g_state.page == kHome || app < 0 || app >= AppCount()) {
			a_name = "主屏幕";
			a_drain = 0.0f;
			return;
		}
		const App a = AppAt(app);
		// battery usage is kept by Chinese name (the Charge page shows Tr(name)); external names are registered there
		a_name = app >= kBuiltinApps ? g_ext[std::size_t(app - kBuiltinApps)].desc.nameZh : std::string(a.label);
		a_drain = a.drain;
	}

	// ---- external apps ----
	int ExtRegister(const ExtAppDesc& a_desc)
	{
		if (a_desc.id.empty() || a_desc.nameZh.empty()) {
			Log("app api: an app needs an id and a Chinese name");
			return -1;
		}
		ExtAppDesc d = a_desc;
		d.drain = d.drain > 0.0f ? std::clamp(d.drain, 0.05f, 1.0f) : 0.1f;
		if (d.nameEn.empty()) d.nameEn = d.nameZh;
		Lang::AddRuntime(d.nameZh, d.nameEn);
		// the first UTF-8 character of the name, the tile's letter when there is no icon
		std::size_t len = 1;
		const auto  lead = static_cast<unsigned char>(d.nameZh[0]);
		if (lead >= 0xF0) len = 4;
		else if (lead >= 0xE0) len = 3;
		else if (lead >= 0xC0) len = 2;
		std::string glyph = d.nameZh.substr(0, len);
		std::lock_guard lk(g_lock);
		int slot = -1;
		for (std::size_t i = 0; i < g_ext.size(); ++i) {
			if (g_ext[i].desc.id == d.id) slot = int(i);
		}
		if (slot < 0) {
			if (int(g_ext.size()) >= kMaxExtApps) {
				Log("app api: '%s' not added, the phone has room for %d apps", d.id.c_str(), kMaxExtApps);
				return -1;
			}
			slot = int(g_ext.size());
			g_ext.emplace_back();
		}
		auto& e = g_ext[std::size_t(slot)];
		e.desc = std::move(d);
		e.glyph = std::move(glyph);
		Log("app api: app %d '%s' (%s) registered", slot, e.desc.id.c_str(), e.desc.nameEn.c_str());
		++g_version;
		return slot;
	}

	bool ExtSetPage(int a_app, const std::string& a_json)
	{
		Web::Page      page;
		Web::PageExtra extra;
		std::string    error;
		const bool     ok = Web::ParsePage(a_json, page, extra, error);  // outside the lock: pages can be long
		std::lock_guard lk(g_lock);
		if (a_app < 0 || a_app >= int(g_ext.size())) return false;
		auto& e = g_ext[std::size_t(a_app)];
		if (!ok) {
			Log("app api: '%s' page not shown: %s", e.desc.id.c_str(), error.c_str());
			return false;
		}
		// a slider whose "start" the app changed (or on a new page) shows the app's number, not the player's last pick;
		// slider values are kept by link index (links and sliders, in page order), see DrawBlocks
		auto starts = [](const Web::Page& a_page) {
			std::vector<float> v;
			for (const auto& b : a_page.blocks) {
				if (b.kind == Web::Kind::kLink) v.push_back(-1e30f);
				else if (b.kind == Web::Kind::kSlider) v.push_back(b.series.size() >= 4 ? b.series[2] : 0.0f);
			}
			return v;
		};
		const auto before = e.hasPage && extra.id == e.extra.id ? starts(e.page) : std::vector<float>{};
		const auto now = starts(page);
		const auto prefix = "ext:" + e.desc.id + "/" + extra.id + "#";
		for (std::size_t i = 0; i < now.size(); ++i) {
			if (now[i] > -1e29f && (i >= before.size() || before[i] != now[i])) g_webSliders.erase(prefix + std::to_string(i));
		}
		if (!e.hasPage || extra.id != e.extra.id) {  // another page: from the top
			e.sel = -1;
			e.scroll = 0;
		}
		// "anim": slide like the built-in pages, only while this app is on screen
		if (extra.anim != 0 && g_state.page == kExtPage && g_state.openedApp == kBuiltinApps + a_app) {
			g_sel.page = -1;  // the selection box appears in place on the new page
			g_pending = extra.anim > 0 ? Anim::kPush : Anim::kPop;
			g_animating = true;
		}
		e.page = std::move(page);
		e.extra = std::move(extra);
		e.hasPage = true;
		++g_version;
		return true;
	}

	void ExtSetBadge(int a_app, int a_count)
	{
		std::lock_guard lk(g_lock);
		if (a_app < 0 || a_app >= int(g_ext.size())) return;
		auto& b = g_ext[std::size_t(a_app)].badge;
		if (b == std::max(0, a_count)) return;
		b = std::max(0, a_count);
		++g_version;
	}

	ExtState ExtGetState()
	{
		std::lock_guard lk(g_lock);
		ExtState s;
		s.battery = std::clamp(g_battery, 0, 100);
		s.canCharge = g_canCharge;
		s.signal = g_signal;
		s.language = Lang::English() ? 2 : 1;
		s.phoneOut = g_extPhoneOut;
		s.shownApp = g_extShown;
		return s;
	}

	bool ExtKeyFirst(Key a_key)
	{
		static constexpr int kCodes[] = { 1, 2, 3, 4, 5, 6 };  // Key::kUp .. kBack -> STARPHONE_KEY_*
		if (a_key == Key::kBackHold) return false;  // always back to the app's first page
		std::function<int(const ExtEvent&)> fn;
		ExtEvent                            ev;
		{
			std::lock_guard lk(g_lock);
			const int slot = g_state.openedApp - kBuiltinApps;
			if (g_state.page != kExtPage || g_battery <= 0 || slot < 0 || slot >= int(g_ext.size())) return false;
			const auto& e = g_ext[std::size_t(slot)];
			fn = e.desc.onEvent;
			ev.type = kExtKey;
			ev.app = slot;
			ev.key = kCodes[int(a_key)];
			if (g_webDrawnKey == ExtKey(slot) && e.sel >= 0 && e.sel < int(g_webLinks.size())) ev.target = g_webLinks[std::size_t(e.sel)].target;
		}
		// outside the lock: the handler may call ExtSetPage
		return fn && fn(ev) != 0;
	}

	void ExtLog(const char* a_text) { Log("%s", a_text); }

	bool ExtShown(int a_app)
	{
		std::lock_guard lk(g_lock);
		return a_app >= 0 && a_app == g_extShown;
	}

	void ExtNotify(int a_app, std::string a_title, std::string a_text)
	{
		{
			std::lock_guard lk(g_lock);
			if (a_app < 0 || a_app >= int(g_ext.size())) return;
			const auto& d = g_ext[std::size_t(a_app)].desc;
			if (a_title.empty()) a_title = Lang::English() ? d.nameEn : d.nameZh;
		}
		PushMessage(std::move(a_title), std::move(a_text));
	}

	void ExtPump(bool a_phoneOut)
	{
		std::vector<ExtEvent>                            events;
		std::vector<std::function<int(const ExtEvent&)>> handlers;
		{
			std::lock_guard lk(g_lock);
			// to every app: phone taken out / put away, language changed (the first pump only notes the language)
			auto everyone = [&](int a_type, int a_value) {
				for (int i = 0; i < int(g_ext.size()); ++i) g_extQueue.push_back({ a_type, i, {}, 0, a_value });
			};
			const int lang = Lang::English() ? 2 : 1;
			if (g_extLanguage != 0 && lang != g_extLanguage) everyone(kExtLanguage, lang);
			g_extLanguage = lang;
			// close before "put away", "taken out" before open
			const int shown = a_phoneOut && g_state.page == kExtPage ? g_state.openedApp - kBuiltinApps : -1;
			if (shown != g_extShown && g_extShown >= 0) g_extQueue.push_back({ kExtClose, g_extShown });
			if (a_phoneOut != g_extPhoneOut) everyone(kExtPhone, a_phoneOut ? 1 : 0);
			if (shown != g_extShown && shown >= 0) g_extQueue.push_back({ kExtOpen, shown });
			g_extShown = shown;
			g_extPhoneOut = a_phoneOut;
			if (g_extQueue.empty()) return;
			events.swap(g_extQueue);
			for (const auto& ev : events) {
				handlers.push_back(ev.app >= 0 && ev.app < int(g_ext.size()) ? g_ext[std::size_t(ev.app)].desc.onEvent : nullptr);
			}
		}
		// outside the lock: a handler may call ExtSetPage
		for (std::size_t i = 0; i < events.size(); ++i) {
			if (handlers[i]) handlers[i](events[i]);
		}
	}

	bool CameraTarget(int& a_w, int& a_h)
	{
		a_w = g_camW.load();
		a_h = g_camH.load();
		return g_camOpen.load() && a_w > 0 && a_h > 0;
	}

	void SetCameraFrame(std::vector<std::uint8_t> a_rgba, int a_w, int a_h)
	{
		{
			std::lock_guard lk(g_camLock);
			g_camFrame = std::move(a_rgba);
			g_camFrameW = a_w;
			g_camFrameH = a_h;
		}
		++g_camSeq;
	}

	float CameraZoom()
	{
		return g_camZoom.load();
	}

	int CameraFilter()
	{
		return g_camFilter.load();
	}

	void SetCameraStatus(std::string a_text)
	{
		{
			std::lock_guard lk(g_camLock);
			g_camStatus = std::move(a_text);
			g_camStatusUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
		}
		++g_camSeq;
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

	bool WantsQuests()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kQuestsPage || g_state.page == kQuestDetailPage;
	}

	bool WantsContacts()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kContactsPage;
	}

	void SetContacts(std::vector<Contact> a_list)
	{
		std::lock_guard lk(g_lock);
		g_contacts = std::move(a_list);
		g_contactsLoaded = true;
		g_state.contactSel = std::clamp(g_state.contactSel, 0, std::max(0, int(g_contacts.size()) - 1));
		++g_version;
	}

	Contact SelectedContact()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kCallPage ? g_callee : Contact{};
	}

	void SetCallResult(std::string a_text)
	{
		std::lock_guard lk(g_lock);
		g_callResult = std::move(a_text);
		++g_version;
	}

	bool WantsRadar(float& a_range)
	{
		std::lock_guard lk(g_lock);
		a_range = kRadarRanges[std::clamp(g_state.radarRange, 0, int(std::size(kRadarRanges)) - 1)];
		return g_state.page == kRadarPage;
	}

	void SetRadar(std::vector<Blip> a_blips)
	{
		std::lock_guard lk(g_lock);
		g_blips = std::move(a_blips);
		g_radarLoaded = true;
		++g_version;
	}

	Info WantsInfo()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kInfoPage ? InfoFor(g_state.openedApp, g_state.infoTab) : Info::kNone;
	}

	void SetInfo(Info a_page, std::vector<InfoRow> a_rows)
	{
		std::lock_guard lk(g_lock);
		if (g_state.page != kInfoPage || InfoFor(g_state.openedApp, g_state.infoTab) != a_page) {
			return;  // the page changed meanwhile
		}
		g_infoPage = a_page;
		g_infoRows = std::move(a_rows);
		g_state.infoScroll = std::clamp(g_state.infoScroll, 0, std::max(0, int(g_infoRows.size()) - 1));
		++g_version;
	}

	void LoadWeb(const char* a_folder)
	{
		std::lock_guard lk(g_lock);
		Web::Load(a_folder, g_log);
		Log("web: %d sites", int(Web::Sites().size()));
		if (a_folder && *a_folder) {
			const std::string folder = a_folder;
			const auto        file = std::filesystem::path(std::u8string(folder.begin(), folder.end())).parent_path() / "favorites.tsv";
			const auto        u8 = file.u8string();
			g_webFavFile.assign(u8.begin(), u8.end());
			LoadFavs();
		}
	}

	void SetSignal(int a_bars, std::string a_source)
	{
		std::lock_guard lk(g_lock);
		a_bars = std::clamp(a_bars, 0, 4);
		if (a_bars == g_signal && a_source == g_signalSource) return;
		g_signal = a_bars;
		g_signalSource = std::move(a_source);
		if (g_state.page == kWebPage && a_bars > 0 && g_webCur.site >= 0) g_webVisited.insert(WebKey(g_webCur));
		++g_version;
	}

	std::vector<std::string> WantsWeb()
	{
		std::lock_guard lk(g_lock);
		return g_state.page == kWebPage && Online() ? WebLiveIds(g_webCur) : std::vector<std::string>{};
	}

	void SetWeb(const std::string& a_id, std::vector<Web::Block> a_blocks)
	{
		std::lock_guard lk(g_lock);
		g_webLive[a_id] = std::move(a_blocks);
		const auto shown = WebLiveIds(g_webCur);
		if (g_state.page == kWebPage && std::find(shown.begin(), shown.end(), a_id) != shown.end()) ++g_version;
		// 7. keep only live pages the current page or the history can show again
		if (g_webLive.size() > 32) {
			std::set<std::string> keep(shown.begin(), shown.end());
			for (const auto& loc : g_webBack) {
				for (auto& id : WebLiveIds(loc)) keep.insert(std::move(id));
			}
			for (auto it = g_webLive.begin(); it != g_webLive.end();) {
				it = keep.count(it->first) ? std::next(it) : g_webLive.erase(it);
			}
		}
	}

	void SetWebVars(std::map<std::string, std::string> a_vars)
	{
		std::lock_guard lk(g_lock);
		if (a_vars == g_webVars) return;
		g_webVars = std::move(a_vars);
		if (g_state.page == kWebPage) ++g_version;
	}

	void PushMessage(std::string a_title, std::string a_text)
	{
		std::lock_guard lk(g_lock);
		char            stamp[48];
		char            clock[16];
		ClockText(g_state, clock);
		std::snprintf(stamp, sizeof(stamp), "%s %s", Lang::MonthDay(g_state.month, g_state.day).c_str(), clock);
		g_bannerTitle = a_title;
		g_bannerText = a_text;
		g_bannerUntil = std::chrono::steady_clock::now() + std::chrono::seconds(4);
		g_messages.insert(g_messages.begin(), Message{ std::move(a_title), std::move(a_text), stamp });
		if (g_messages.size() > kMaxMessages) {
			g_messages.resize(kMaxMessages);
		}
		SaveMessages();
		if (g_state.page == kMessagesPage) {
			g_state.msgScroll = 0;
		} else {
			++g_unread;
		}
		++g_version;
	}

	void ShowAdPopup(int a_ad)
	{
		std::lock_guard lk(g_lock);
		g_webPopup = a_ad >= 0 && a_ad < int(Web::Ads().size()) ? a_ad : -1;
		g_webPopupSel = 0;
		++g_version;
	}

	void SetMessageFile(const std::string& a_file)
	{
		std::lock_guard lk(g_lock);
		if (a_file == g_messageFile) return;
		g_messageFile = a_file;
		LoadMessages();
		g_unread = 0;
		g_state.msgScroll = 0;
		++g_version;
	}

	int UnreadMessages()
	{
		std::lock_guard lk(g_lock);
		return g_unread;
	}

	QuestEntry SelectedQuest()
	{
		std::lock_guard lk(g_lock);
		if ((g_state.page != kQuestsPage && g_state.page != kQuestDetailPage) || g_quests.empty()) {
			return {};
		}
		return g_quests[std::clamp(g_state.questScroll, 0, int(g_quests.size()) - 1)];
	}

	void SetQuests(std::vector<QuestEntry> a_quests)
	{
		std::lock_guard lk(g_lock);
		const std::uint32_t selected = (!g_quests.empty() && g_state.questScroll < int(g_quests.size())) ?
		                                   g_quests[g_state.questScroll].formID :
		                                   0;
		g_quests = std::move(a_quests);
		for (int i = 0; selected && i < int(g_quests.size()); ++i) {
			if (g_quests[i].formID == selected) {
				g_state.questScroll = i;
				break;
			}
		}
		g_questsLoaded = true;
		if (g_state.questScroll >= int(g_quests.size())) {
			g_state.questScroll = std::max(0, int(g_quests.size()) - 1);
		}
		++g_version;
	}

	Settings GetSettings()
	{
		std::lock_guard lk(g_lock);
		return { g_state.brightness, g_state.openKey, g_state.sound, g_state.vibration, g_state.musicVolume, g_state.language, g_state.padOpen,
			g_state.battery };
	}

	void SetSettings(const Settings& a_settings)
	{
		std::lock_guard lk(g_lock);
		g_state.brightness = std::clamp(a_settings.brightness, 30, 100);
		g_state.openKey = std::clamp(a_settings.openKey, 0, int(std::size(kOpenKeys)) - 1);
		g_state.sound = a_settings.sound;
		g_state.vibration = a_settings.vibration;
		g_state.musicVolume = std::clamp(a_settings.musicVolume, 0, 100);
		g_state.language = std::clamp(a_settings.language, 0, 2);
		Lang::SetMode(g_state.language);
		g_state.padOpen = std::clamp(a_settings.padOpen, 0, int(Gamepad::Open::kCount) - 1);
		g_state.battery = std::clamp(a_settings.battery, 0, 2);
		Music::SetVolume(g_state.musicVolume);
		++g_version;
	}

	void SetBattery(int a_percent, bool a_canCharge)
	{
		std::lock_guard lk(g_lock);
		a_percent = std::clamp(a_percent, 0, 100);
		if (a_percent == g_battery && a_canCharge == g_canCharge) return;
		if (a_percent <= 0 && g_battery > 0) {  // just ran out: only the Charge page
			g_state.page = kChargePage;
			g_state.openedApp = kAppCharge;
			g_state.chargeStep = 0;
			g_camOpen = false;
		}
		g_battery = a_percent;
		g_canCharge = a_canCharge;
		++g_version;
	}

	void SetBatteryUsage(std::vector<std::pair<std::string, double>> a_uses, double a_screenSeconds, bool a_drainOff)
	{
		std::lock_guard lk(g_lock);
		// redraw only for a change that shows (a tenth of a percent, a minute of screen time)
		bool same = a_uses.size() == g_batteryUses.size() && a_drainOff == g_drainOff && int(a_screenSeconds / 60) == int(g_screenSeconds / 60);
		for (std::size_t i = 0; same && i < a_uses.size(); ++i) {
			same = a_uses[i].first == g_batteryUses[i].first && std::lround(a_uses[i].second * 10) == std::lround(g_batteryUses[i].second * 10);
		}
		g_batteryUses = std::move(a_uses);
		g_screenSeconds = a_screenSeconds;
		g_drainOff = a_drainOff;
		if (!same && g_state.page == kChargePage) ++g_version;
	}

	int OpenKeyCount() { return int(std::size(kOpenKeys)); }

	int OpenKeyVk(int a_index)
	{
		return kOpenKeys[std::clamp(a_index, 0, int(std::size(kOpenKeys)) - 1)].vk;
	}

	const char* OpenKeyName(int a_index)
	{
		return kOpenKeys[std::clamp(a_index, 0, int(std::size(kOpenKeys)) - 1)].name;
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
		const int   minute = int(s.hour * 60.0f);
		const auto  now = std::chrono::steady_clock::now();
		const int   ix = std::clamp(int(cw * s.insetL), 0, cw - 16), iy = std::clamp(int(ch * s.insetT), 0, ch - 16);
		const int   iw = std::max(16, cw - ix - int(cw * s.insetR)), ih = std::max(16, ch - iy - int(ch * s.insetB));
		bool        compose = false;
		if (g_bg.w != cw || g_bg.h != ch) {
			g_bg.Resize(cw, ch);
			FillBackground(g_bg);
		}
		static unsigned musicSeq = 0;
		static bool     musicPlaying = false;
		const bool      nowPlaying = Music::Get().playing;
		if (g_canvas.w != cw || g_canvas.h != ch || g_inner.w != iw || g_inner.h != ih || minute != g_drawnMinute ||
			s.day != g_drawn.day || g_version != g_drawnVersion || g_selMoving || nowPlaying != musicPlaying ||
			((s.page == kMusicPage || s.page == kMusicListPage) && Music::Seq() != musicSeq) ||
			((s.page == kCameraPage || s.page == kPhotoPage || s.page == kGridPage) && g_camSeq.load() != g_drawnCamSeq)) {
			g_drawnCamSeq = g_camSeq.load();
			musicSeq = Music::Seq();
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
		const float bannerPos = s.page == kMessagesPage ? -1.0f : BannerPos(now);
		const bool  bannerOn = bannerPos >= 0.0f;
		if (g_anim.kind != Anim::kNone || g_scroll.active || bannerOn || bannerOn != g_bannerWasOn || g_canvas.w != cw ||
			g_canvas.h != ch) {
			compose = true;
		}
		if (compose) {
			Compose(now);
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
		}
		// fast frames while something moves: a transition, or the banner sliding in / out
		const float bannerAge = std::chrono::duration<float>(now - (g_bannerUntil - std::chrono::seconds(4))).count();
		const bool  bannerMoving = bannerOn && (bannerAge < kBannerIn || bannerAge > 4.0f - kBannerOut - 0.1f);
		g_animating = g_anim.kind != Anim::kNone || g_pending != Anim::kNone || bannerMoving || g_selMoving || g_scroll.active;
		const float bright = s.brightness / 100.0f * g_fade;
		g_drawn = s;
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
