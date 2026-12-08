#pragma once

#include "os/gfx.h"

#include <initializer_list>
#include <string>

// ConstellationOS UI kit: the widgets every page is built from, in the game's menu style. Draw calls only, made while
// the OS draws a page (OS lock held). The selection box and smooth list scrolling keep their animation state in the
// window manager: a page reports what it shows (SelBox, ListArea, RowMark) and the system animates it.
// This file does not use CommonLibSF.
namespace Kit
{
	using Gfx::Canvas;

	struct IRect
	{
		int x = 0, y = 0, w = 0, h = 0;
	};
	struct FRect
	{
		float x = 0, y = 0, w = 0, h = 0;
	};

	int Pad(const Canvas& c);  // side margin

	// page title with the stripe badge and a rule, optional right-aligned note; returns where content starts
	int Header(Canvas& c, int a_y, const char* a_title, const char* a_note = nullptr);

	// button prompts, right-aligned like the game's ([Enter] Select). a_top < 0: bar along the bottom, returns its top y;
	// a_top >= 0: bar starting there (rule below it), returns the y under it. Keys show as controller buttons (A / B)
	// while the controller is in use.
	struct Prompt
	{
		const char* key;
		const char* label;
	};
	int         Prompts(Canvas& c, std::initializer_list<Prompt> a_list, int a_top = -1);
	const char* PromptKey(const char* a_key);  // a key label as shown now ("Enter" -> "A" with the controller)
	// PromptKey, or with the mouse in use its button: Enter left, Back right, the wheel for ↑↓ (a_sideways: ←→)
	const char* ShownKey(const char* a_key, bool a_sideways);
	void        KeyCap(Canvas& c, int a_x, int a_y, int a_w, int a_h, const char* a_key, float a_px, int a_dx, int a_dy);

	std::string Fit(const std::string& a_text, float a_px, int a_maxW);  // first wrapped line, "…" when cut
	void        ScrollBar(Canvas& c, int a_top, int a_view, int a_content, int a_offset);

	// the white selection box: slides from the last target of the same a_page id to a_target; draw it before the items
	// and colour each item by Covered (dark text where the box is)
	FRect SelBox(int a_page, const IRect& a_target);
	bool  Covered(const FRect& a_box, int x, int y, int w, int h);
	void  SelReset();  // the next SelBox appears in place (a new page) instead of sliding from the last one

	// smooth list scrolling: the list's area, then the top y of every item drawn (index, y); when the first item
	// changes between two frames of the same page the system slides between them
	void ListArea(int a_top, int a_bottom);
	void RowMark(int a_index, int a_y);

	// mouse targets (Settings > Mouse: cursor): what the cursor can point at on the page being drawn, in page
	// coordinates. a_id is the app's own: when the cursor comes over the target the app's OnPoint(a_id) selects it, and
	// a click is Enter on it. Later targets lie over earlier ones. Ids from kHitSystem up are the system's.
	void Hit(int a_id, const IRect& a_rect);
	// in OnPoint: true when a click (not the cursor passing over) brought it; PointerHandled: the click did all it
	// should there (a tab switched), no Enter follows
	bool PointerClicking();
	void PointerHandled();
	inline constexpr int kHitSystem = 0x7D000000;
	inline constexpr int kHitEnter = kHitSystem + 1;     // the Enter prompt of a prompt bar
	inline constexpr int kHitBack = kHitSystem + 2;      // the Back prompt
	inline constexpr int kHitTile = kHitSystem + 0x100000;   // + home tile (app index)
	inline constexpr int kHitCard = kHitSystem + 0x200000;   // + home widget card
	inline constexpr int kHitPage = kHitSystem + 0x400000;   // + home page dot (a click shows that page)
	inline constexpr int kHitSysUi = kHitSystem + 0x300000;  // + keyboard key (row * 64 + column) / dialog button (+ 0x10000)

	// a page that animates by itself (a list scrolling to its selection): draw it again next frame
	void KeepDrawing();
	float Spring(float a_t);  // critically damped ease 0..1, settles at a_t = 1 (UIKit's default spring)
	inline constexpr float kScrollSeconds = 0.3f;  // smooth list scrolling
}
