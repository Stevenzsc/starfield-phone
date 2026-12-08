#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

// ConstellationOS graphics: the CPU canvas, the fonts (loaded from the user's Windows fonts), text and simple shapes
// in the game's menu style. No locking: a canvas belongs to whoever draws into it. Fonts are loaded once by LoadFont
// and only read afterwards.
// This file does not use CommonLibSF.
namespace Gfx
{
	struct Rgb
	{
		std::uint8_t r, g, b;
	};

	// logical (upright) RGBA canvas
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

	// ---- palette (Starfield menus: near-black panels, off-white text, white selection, the four-colour stripe) ----
	// The theme colours are variables: SetTheme swaps them (dark = the defaults below; light = paper background, dark
	// text, dark selection). The render thread may read them while a change is written; a torn colour lasts one frame.
	inline Rgb kBgTop{ 11, 14, 19 };
	inline Rgb kBgBottom{ 20, 25, 32 };
	inline Rgb kPanel{ 30, 36, 45 };
	inline Rgb kLine{ 78, 88, 100 };
	inline Rgb kText{ 236, 236, 230 };
	inline Rgb kDim{ 150, 158, 168 };
	inline Rgb kSelBg{ 236, 236, 230 };
	inline Rgb kSelText{ 14, 17, 22 };
	inline Rgb kSelDim{ 70, 76, 84 };  // secondary text on the selection
	inline Rgb kGold{ 243, 198, 62 };  // highlights (tracked quest, favourites): darker on the light theme
	inline constexpr Rgb kStripe[4] = { { 214, 66, 44 }, { 234, 139, 44 }, { 243, 198, 62 }, { 48, 128, 194 } };
	inline constexpr Rgb kWarn{ 214, 66, 44 };

	enum class Theme
	{
		kDark = 0,
		kLight,
		kCount
	};
	void  SetTheme(Theme a_theme);
	Theme GetTheme();

	bool LoadFont();         // false if no text font was found
	bool HasIcon(int a_cp);  // the icon font has this code point
	std::vector<int> Decode(const char* a_utf8);  // UTF-8 -> code points
	Rgb  Mix(Rgb a, Rgb b, float t);

	void FillBackground(Canvas& c);
	void Rect(Canvas& c, int x0, int y0, int w, int h, Rgb col, float alpha = 1.0f);              // sharp-cornered fill
	void Frame(Canvas& c, int x0, int y0, int w, int h, int t, Rgb col, float alpha = 1.0f);      // outline, thickness t
	void Brackets(Canvas& c, int x0, int y0, int w, int h, int len, int t, Rgb col);              // four corner brackets
	void Stripes(Canvas& c, int x0, int y0, int a_bw, int h, int a_gap);                           // the four-colour badge
	void RoundRect(Canvas& c, int x0, int y0, int w, int h, int r, Rgb top, Rgb bottom, float alpha = 1.0f);

	int  TextWidth(const char* a_utf8, float a_px);
	// a_y = top of the text line; the baseline comes from the CJK face so mixed text lines up
	void Text(Canvas& c, int a_x, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha = 1.0f);
	void TextCentered(Canvas& c, int a_cx, int a_y, const char* a_utf8, float a_px, Rgb a_color, float a_alpha = 1.0f);
	void Icon(Canvas& c, int a_cx, int a_cy, int a_cp, float a_px, Rgb a_color);  // centred by its own bitmap box
	std::vector<std::string> Wrap(const std::string& a_utf8, float a_px, int a_maxW);

	// a text line as glyph outlines (for vector drawing elsewhere, e.g. a Scaleform Graphics): y grows down, a_y is the
	// top of the line as in Text. Latin uses a static face (the variable one's contours overlap, which even-odd fills
	// turn into holes). kind: 0 contour start, 1 line to, 2 quadratic curve (cx, cy) to (x, y); each glyph ends with
	// kind 3 (fill it). Returns the line's width.
	struct PathOp
	{
		std::uint8_t kind;
		float        x, y, cx, cy;
	};
	float TextOutline(float a_x, float a_y, const char* a_utf8, float a_px, std::vector<PathOp>* a_out);

	// anti-aliased filled disc / ring (ring: line width a_t)
	void Disc(Canvas& c, float a_cx, float a_cy, float a_r, Rgb a_col, float a_alpha = 1.0f);
	void Ring(Canvas& c, float a_cx, float a_cy, float a_r, float a_t, Rgb a_col, float a_alpha = 1.0f);
	std::string FirstChar(const std::string& a_utf8);  // first UTF-8 character ("?" for empty), avatars

	// a picture (RGBA8, a_iw x a_ih) filling the box: scaled to cover it, centre cropped (nearest sample)
	void Cover(Canvas& c, int x0, int y0, int w, int h, const std::uint8_t* a_rgba, int a_iw, int a_ih);
	// the same in a circle with an anti-aliased edge (avatars)
	void CoverDisc(Canvas& c, float a_cx, float a_cy, float a_r, const std::uint8_t* a_rgba, int a_iw, int a_ih);
}
