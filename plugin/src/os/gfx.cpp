// ConstellationOS graphics (os/gfx.h): fonts through stb_truetype, text, shapes.

#include "os/gfx.h"
#include "lang.h"
#include "os/log.h"

#define STB_TRUETYPE_IMPLEMENTATION
#if __has_include(<stb_truetype.h>)
#	include <stb_truetype.h>
#else
#	include <stb/stb_truetype.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace Gfx
{
	// ---- fonts ----
	// Latin text and digits use Bahnschrift (DIN-like, close to the game's UI font), app icons use the Segoe Fluent /
	// MDL2 icon font, everything else (CJK) uses a Chinese system font. All are loaded from the user's Windows fonts.
	struct Face
	{
		std::vector<unsigned char> data;
		stbtt_fontinfo             info{};
		bool                       ok = false;
	};
	Face g_cjk, g_latin, g_icons, g_extra;
	Face g_ja;  // Japanese UI: kana and kanji in Japanese forms (the Chinese font draws kanji the Chinese way)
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
				OS::Log("ui: %s font %s (%zu bytes)", a_what, path, a_face.data.size());
				return true;
			}
		}
		OS::Log("ui: no %s font found", a_what);
		return false;
	}

	bool LoadFont()
	{
		// .ttc files hold several faces, face 0 is the regular one
		LoadFace(g_latin, { "C:\\Windows\\Fonts\\bahnschrift.ttf", "C:\\Windows\\Fonts\\segoeui.ttf" }, "latin");
		LoadFace(g_icons, { "C:\\Windows\\Fonts\\SegoeIcons.ttf", "C:\\Windows\\Fonts\\segmdl2.ttf" }, "icon");
		// last resort for letters the others lack (Cyrillic, Greek, accented Latin of the language files)
		LoadFace(g_extra, { "C:\\Windows\\Fonts\\segoeui.ttf", "C:\\Windows\\Fonts\\arial.ttf" }, "fallback");
		LoadFace(g_ja, { "C:\\Windows\\Fonts\\YuGothM.ttc", "C:\\Windows\\Fonts\\meiryo.ttc", "C:\\Windows\\Fonts\\msgothic.ttc" },
			"Japanese");
		return LoadFace(g_cjk,
			{ "C:\\Windows\\Fonts\\msyh.ttc", "C:\\Windows\\Fonts\\simhei.ttf", "C:\\Windows\\Fonts\\simsun.ttc",
				"C:\\Windows\\Fonts\\segoeui.ttf" },
			"text");
	}

	// face and glyph for a code point: icons (private use area) -> latin (below U+2000) -> CJK -> fallback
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
		if (a_cp >= 0x2000 && g_ja.ok && Lang::Code() == "ja") {
			if ((a_glyph = stbtt_FindGlyphIndex(&g_ja.info, a_cp)) != 0) {
				return g_ja;
			}
		}
		a_glyph = g_cjk.ok ? stbtt_FindGlyphIndex(&g_cjk.info, a_cp) : 0;
		if (a_glyph == 0 && g_extra.ok) {
			if (const int g = stbtt_FindGlyphIndex(&g_extra.info, a_cp); g != 0) {
				a_glyph = g;
				return g_extra;
			}
		}
		return g_cjk;
	}

	float TextOutline(float a_x, float a_y, const char* a_utf8, float a_px, std::vector<PathOp>* a_out)
	{
		int ascent = 0, descent = 0, gap = 0;
		stbtt_GetFontVMetrics(&g_cjk.info, &ascent, &descent, &gap);
		const float baseline = a_y + float(ascent) * stbtt_ScaleForPixelHeight(&g_cjk.info, a_px);
		const auto  cps = Decode(a_utf8);
		float       x = a_x;
		const Face* prev = nullptr;
		int         prevGlyph = 0;
		for (const int cp : cps) {
			int         glyph = 0;
			const Face* f = &FaceFor(cp, glyph);
			if (f == &g_latin && g_extra.ok) {  // a static face for outlines
				if (const int g = stbtt_FindGlyphIndex(&g_extra.info, cp); g != 0) f = &g_extra, glyph = g;
			}
			const float scale = stbtt_ScaleForPixelHeight(&f->info, a_px);
			if (prev == f) x += scale * stbtt_GetGlyphKernAdvance(&f->info, prevGlyph, glyph);
			if (a_out) {
				stbtt_vertex* v = nullptr;
				const int     n = stbtt_GetGlyphShape(&f->info, glyph, &v);
				float         lx = 0, ly = 0;
				for (int i = 0; i < n; ++i) {
					const float px = x + v[i].x * scale, py = baseline - v[i].y * scale;
					switch (v[i].type) {
					case STBTT_vmove: a_out->push_back({ 0, px, py, 0, 0 }); break;
					case STBTT_vline: a_out->push_back({ 1, px, py, 0, 0 }); break;
					case STBTT_vcurve: a_out->push_back({ 2, px, py, x + v[i].cx * scale, baseline - v[i].cy * scale }); break;
					case STBTT_vcubic: {  // CFF: a few straight pieces
						const float c1x = x + v[i].cx * scale, c1y = baseline - v[i].cy * scale;
						const float c2x = x + v[i].cx1 * scale, c2y = baseline - v[i].cy1 * scale;
						for (int k = 1; k <= 4; ++k) {
							const float t = k / 4.0f, u = 1 - t;
							a_out->push_back({ 1, u * u * u * lx + 3 * u * u * t * c1x + 3 * u * t * t * c2x + t * t * t * px,
								u * u * u * ly + 3 * u * u * t * c1y + 3 * u * t * t * c2y + t * t * t * py, 0, 0 });
						}
						break;
					}
					default: break;
					}
					lx = px, ly = py;
				}
				if (n > 0) a_out->push_back({ 3, 0, 0, 0, 0 });
				stbtt_FreeShape(&f->info, v);
			}
			int adv = 0, lsb = 0;
			stbtt_GetGlyphHMetrics(&f->info, glyph, &adv, &lsb);
			x += adv * scale;
			prev = f, prevGlyph = glyph;
		}
		return x - a_x;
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

	Rgb Mix(Rgb a, Rgb b, float t)
	{
		return { std::uint8_t(a.r + (b.r - a.r) * t), std::uint8_t(a.g + (b.g - a.g) * t), std::uint8_t(a.b + (b.b - a.b) * t) };
	}

	namespace
	{
		struct Palette
		{
			Rgb bgTop, bgBottom, panel, line, text, dim, selBg, selText, selDim, gold;
		};
		constexpr Palette kPalettes[] = {
			// dark (the game's menus)
			{ { 11, 14, 19 }, { 20, 25, 32 }, { 30, 36, 45 }, { 78, 88, 100 }, { 236, 236, 230 }, { 150, 158, 168 },
				{ 236, 236, 230 }, { 14, 17, 22 }, { 70, 76, 84 }, { 243, 198, 62 } },
			// light: off-white paper, near-black text, a dark selection block
			{ { 238, 239, 236 }, { 222, 226, 230 }, { 208, 214, 221 }, { 150, 158, 168 }, { 22, 26, 32 }, { 92, 100, 110 },
				{ 26, 31, 38 }, { 238, 239, 236 }, { 168, 176, 186 }, { 166, 112, 0 } },
		};
		std::atomic<int> g_theme{ 0 };
	}

	void SetTheme(Theme a_theme)
	{
		const int t = std::clamp(int(a_theme), 0, int(Theme::kCount) - 1);
		g_theme = t;
		const Palette& p = kPalettes[t];
		kBgTop = p.bgTop, kBgBottom = p.bgBottom, kPanel = p.panel, kLine = p.line, kText = p.text, kDim = p.dim;
		kSelBg = p.selBg, kSelText = p.selText, kSelDim = p.selDim, kGold = p.gold;
	}

	Theme GetTheme() { return Theme(g_theme.load()); }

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
	void Rect(Canvas& c, int x0, int y0, int w, int h, Rgb col, float alpha)
	{
		for (int y = std::max(0, y0); y < std::min(c.h, y0 + h); ++y)
			for (int x = std::max(0, x0); x < std::min(c.w, x0 + w); ++x)
				c.Blend(x, y, col, alpha);
	}

	// rectangle outline of thickness t
	void Frame(Canvas& c, int x0, int y0, int w, int h, int t, Rgb col, float alpha)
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
	void RoundRect(Canvas& c, int x0, int y0, int w, int h, int r, Rgb top, Rgb bottom, float alpha)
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

	// ---- glyph bitmaps, cached per thread (the UI redraws the same few hundred glyphs at a handful of sizes) ----
	struct Glyph
	{
		int                        x0 = 0, y0 = 0, w = 0, h = 0;  // bitmap box relative to the pen / baseline
		std::vector<unsigned char> bmp;
	};
	const Glyph& CachedGlyph(const Face& a_face, int a_glyph, float a_px, float a_scale)
	{
		thread_local std::unordered_map<std::uint64_t, Glyph> cache;
		const std::uint64_t key = std::uint64_t(std::uint32_t(a_glyph)) | std::uint64_t(std::lround(a_px * 8.0f)) << 32 |
		                          std::uint64_t(&a_face == &g_icons ? 1 : &a_face == &g_latin ? 2 : &a_face == &g_ja ? 3 : &a_face == &g_extra ? 4 : 0) << 60;
		if (const auto it = cache.find(key); it != cache.end()) return it->second;
		if (cache.size() >= 4096) cache.clear();  // many sizes (zoom animations): start over rather than grow
		Glyph g;
		int   bx1 = 0, by1 = 0;
		stbtt_GetGlyphBitmapBox(&a_face.info, a_glyph, a_scale, a_scale, &g.x0, &g.y0, &bx1, &by1);
		g.w = std::max(0, bx1 - g.x0);
		g.h = std::max(0, by1 - g.y0);
		if (g.w > 0 && g.h > 0) {
			g.bmp.resize(std::size_t(g.w) * g.h);
			stbtt_MakeGlyphBitmap(&a_face.info, g.bmp.data(), g.w, g.h, g.w, a_scale, a_scale, a_glyph);
		}
		return cache.emplace(key, std::move(g)).first->second;
	}

	void BlitGlyph(Canvas& c, const Glyph& g, int a_ox, int a_oy, Rgb a_color, float a_alpha)
	{
		const unsigned char* src = g.bmp.data();
		for (int yy = 0; yy < g.h; ++yy, src += g.w) {
			for (int xx = 0; xx < g.w; ++xx) {
				if (src[xx]) c.Blend(a_ox + xx, a_oy + yy, a_color, a_alpha * src[xx] * (1.0f / 255.0f));
			}
		}
	}

	// a_y = top of the text line; the baseline comes from the CJK face so mixed text lines up
	void Text(Canvas& c, int a_x, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha)
	{
		int ascent = 0, descent = 0, gap = 0;
		stbtt_GetFontVMetrics(&g_cjk.info, &ascent, &descent, &gap);
		const int  baseline = a_y + int(std::round(ascent * stbtt_ScaleForPixelHeight(&g_cjk.info, a_px)));
		const auto cps = Decode(a_utf8);
		float      x = float(a_x);
		for (std::size_t i = 0; i < cps.size(); ++i) {
			int         glyph = 0;
			const Face& f = FaceFor(cps[i], glyph);
			const float scale = stbtt_ScaleForPixelHeight(&f.info, a_px);
			int         adv = 0, lsb = 0;
			stbtt_GetGlyphHMetrics(&f.info, glyph, &adv, &lsb);
			const Glyph& g = CachedGlyph(f, glyph, a_px, scale);
			if (!g.bmp.empty()) BlitGlyph(c, g, int(std::round(x)) + g.x0, baseline + g.y0, a_color, a_alpha);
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
		if (!g_icons.ok) return;
		const int glyph = stbtt_FindGlyphIndex(&g_icons.info, a_cp);
		if (!glyph) return;
		const Glyph& g = CachedGlyph(g_icons, glyph, a_px, stbtt_ScaleForPixelHeight(&g_icons.info, a_px));
		if (!g.bmp.empty()) BlitGlyph(c, g, a_cx - g.w / 2, a_cy - g.h / 2, a_color, 1.0f);
	}

	std::vector<std::string> WrapUncached(const std::string& a_utf8, float a_px, int a_maxW);

	// Pages are laid out on every redraw; measuring a long text glyph by glyph each time (an app's book page) costs
	// far more than looking the result up. Short texts are cheap to measure and not kept.
	std::vector<std::string> Wrap(const std::string& a_utf8, float a_px, int a_maxW)
	{
		if (a_utf8.size() < 64) return WrapUncached(a_utf8, a_px, a_maxW);
		struct Entry
		{
			std::string              text;
			int                      px100 = 0, maxW = 0;
			bool                     ja = false;
			std::vector<std::string> lines;
		};
		static std::mutex                                       lock;
		static std::unordered_multimap<std::size_t, Entry>      cache;
		static std::size_t                                      bytes = 0;
		const int                                               px100 = int(a_px * 100.0f);
		const bool                                              ja = g_ja.ok && Lang::Code() == "ja";
		const std::size_t hash = std::hash<std::string_view>{}(a_utf8) ^ (std::size_t(px100) * 0x9E3779B97F4A7C15ull) ^ std::size_t(a_maxW);
		{
			std::lock_guard lk(lock);
			for (auto [it, end] = cache.equal_range(hash); it != end; ++it) {
				if (it->second.px100 == px100 && it->second.maxW == a_maxW && it->second.ja == ja && it->second.text == a_utf8) {
					return it->second.lines;
				}
			}
		}
		auto lines = WrapUncached(a_utf8, a_px, a_maxW);
		std::lock_guard lk(lock);
		if (bytes > (8u << 20)) {  // about 8 MB of text: start over
			cache.clear();
			bytes = 0;
		}
		bytes += a_utf8.size() * 2;
		cache.emplace(hash, Entry{ a_utf8, px100, a_maxW, ja, lines });
		return lines;
	}

	std::vector<std::string> WrapUncached(const std::string& a_utf8, float a_px, int a_maxW)
	{
		std::vector<std::string> lines;
		std::string              line;
		int                      lineW = 0;  // width of line (sum of its characters; kerning checked near the edge)
		const auto*              p = reinterpret_cast<const unsigned char*>(a_utf8.c_str());
		// closing punctuation never starts a line (it may overhang the edge a little instead)
		static constexpr std::string_view kNoStart[] = { "。", "，", "、", "！", "？", "；", "：", "）", "」", "』", "…", ".", ",", "!", "?", ";", ":", ")" };
		const int slack = int(a_px * 0.5f);  // kerning never adds this much: below it the sum is enough
		while (*p) {
			int len = 1;
			if ((*p >> 5) == 0x6) len = 2;
			else if ((*p >> 4) == 0xE) len = 3;
			else if ((*p >> 3) == 0x1E) len = 4;
			std::string ch(reinterpret_cast<const char*>(p), std::min<std::size_t>(len, std::strlen(reinterpret_cast<const char*>(p))));
			p += ch.size();
			const bool closing = std::find(std::begin(kNoStart), std::end(kNoStart), std::string_view(ch)) != std::end(kNoStart);
			const int  chW = TextWidth(ch.c_str(), a_px);
			if (!line.empty() && !closing && lineW + chW > a_maxW - slack && TextWidth((line + ch).c_str(), a_px) > a_maxW) {
				// inside a Latin word: break at the line's last space and carry the word over (CJK breaks anywhere)
				const auto sp = line.rfind(' ');
				const bool latin = ch.size() == 1 && ch != " " && static_cast<unsigned char>(line.back()) < 0x80;
				if (latin && sp != std::string::npos && sp > 0) {
					lines.push_back(line.substr(0, sp));
					line.erase(0, sp + 1);
					lineW = TextWidth(line.c_str(), a_px);
				} else {
					lines.push_back(line);
					line.clear();
					lineW = 0;
					if (ch == " ") continue;
				}
			}
			line += ch;
			lineW += chW;
		}
		if (!line.empty()) lines.push_back(line);
		return lines;
	}

	void TextCentered(Canvas& c, int a_cx, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha)
	{
		Text(c, a_cx - TextWidth(a_utf8, a_px) / 2, a_y, a_utf8, a_px, a_color, a_alpha);
	}

	void Disc(Canvas& c, float a_cx, float a_cy, float a_r, Rgb a_col, float a_alpha)
	{
		for (int y = int(a_cy - a_r - 1); y <= int(a_cy + a_r + 1); ++y)
			for (int x = int(a_cx - a_r - 1); x <= int(a_cx + a_r + 1); ++x) {
				const float d = std::hypot(x + 0.5f - a_cx, y + 0.5f - a_cy) - a_r;
				c.Blend(x, y, a_col, std::clamp(0.5f - d, 0.0f, 1.0f) * a_alpha);
			}
	}

	void Ring(Canvas& c, float a_cx, float a_cy, float a_r, float a_t, Rgb a_col, float a_alpha)
	{
		for (int y = int(a_cy - a_r - a_t); y <= int(a_cy + a_r + a_t); ++y)
			for (int x = int(a_cx - a_r - a_t); x <= int(a_cx + a_r + a_t); ++x) {
				const float d = std::fabs(std::hypot(x + 0.5f - a_cx, y + 0.5f - a_cy) - a_r) - a_t / 2;
				c.Blend(x, y, a_col, std::clamp(0.5f - d, 0.0f, 1.0f) * a_alpha);
			}
	}

	namespace
	{
		// the source of each destination pixel of a cover fit (scale to cover the box, centre crop)
		struct CoverMap
		{
			float scale = 1, ox = 0, oy = 0;  // source = (dest - box origin) / scale + offset
			CoverMap(int w, int h, int a_iw, int a_ih)
			{
				scale = std::max(float(w) / float(a_iw), float(h) / float(a_ih));
				ox = (float(a_iw) - float(w) / scale) * 0.5f;
				oy = (float(a_ih) - float(h) / scale) * 0.5f;
			}
		};
	}

	void Cover(Canvas& c, int x0, int y0, int w, int h, const std::uint8_t* a_rgba, int a_iw, int a_ih)
	{
		if (!a_rgba || a_iw <= 0 || a_ih <= 0 || w <= 0 || h <= 0) return;
		const CoverMap m(w, h, a_iw, a_ih);
		const int      cx0 = std::max(0, x0), cx1 = std::min(c.w, x0 + w);
		const int      cy0 = std::max({ 0, y0, c.clipY0 }), cy1 = std::min({ c.h, y0 + h, c.clipY1 });
		if (cx0 >= cx1) return;
		// source columns once per call, then plain row writes (opaque: the picture covers the box)
		std::vector<int> col(std::size_t(cx1 - cx0));
		for (int x = cx0; x < cx1; ++x) col[std::size_t(x - cx0)] = std::clamp(int(float(x - x0) / m.scale + m.ox), 0, a_iw - 1);
		for (int y = cy0; y < cy1; ++y) {
			const int   sy = std::clamp(int(float(y - y0) / m.scale + m.oy), 0, a_ih - 1);
			const auto* src = a_rgba + std::size_t(sy) * a_iw * 4;
			auto*       dst = &c.px[(std::size_t(y) * c.w + cx0) * 4];
			for (const int sx : col) {
				const auto* p = src + std::size_t(sx) * 4;
				dst[0] = p[0], dst[1] = p[1], dst[2] = p[2], dst[3] = 255;
				dst += 4;
			}
		}
	}

	void CoverDisc(Canvas& c, float a_cx, float a_cy, float a_r, const std::uint8_t* a_rgba, int a_iw, int a_ih)
	{
		if (!a_rgba || a_iw <= 0 || a_ih <= 0 || a_r <= 0) return;
		const int      side = int(std::ceil(a_r * 2));
		const int      x0 = int(std::floor(a_cx - a_r)), y0 = int(std::floor(a_cy - a_r));
		const CoverMap m(side, side, a_iw, a_ih);
		for (int y = y0; y <= y0 + side; ++y) {
			const int   sy = std::clamp(int(float(y - y0) / m.scale + m.oy), 0, a_ih - 1);
			const auto* src = a_rgba + std::size_t(sy) * a_iw * 4;
			for (int x = x0; x <= x0 + side; ++x) {
				const float a = std::clamp(a_r + 0.5f - std::hypot(x + 0.5f - a_cx, y + 0.5f - a_cy), 0.0f, 1.0f);
				if (a <= 0) continue;
				const auto* p = src + std::size_t(std::clamp(int(float(x - x0) / m.scale + m.ox), 0, a_iw - 1)) * 4;
				c.Blend(x, y, { p[0], p[1], p[2] }, a);
			}
		}
	}

	std::string FirstChar(const std::string& a_utf8)
	{
		if (a_utf8.empty()) return "?";
		const auto b = static_cast<unsigned char>(a_utf8[0]);
		const int  len = b < 0x80 ? 1 : (b >> 5) == 0x6 ? 2 : (b >> 4) == 0xE ? 3 : 4;
		return a_utf8.substr(0, std::min<std::size_t>(len, a_utf8.size()));
	}
}
