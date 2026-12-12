#pragma once

#include "os/gfx.h"
#include "os/input.h"
#include "web.h"

#include <map>
#include <string>
#include <vector>

// ConstellationOS block pages: a page of SolNet blocks (web.h: headings, text, label / value pairs, links, sliders,
// charts, pictures) drawn as a scrolling list whose links take the selection. The SolNet browser and every external
// app (StarPhoneAPI.h) show their pages through it. Draw and key calls with the OS lock held.
// This file does not use CommonLibSF.
namespace Kit
{
	// a link (or slider) of the last layout, content coordinates (y = 0 at the top of the scrolled area)
	struct BlockLink
	{
		int         y = 0, h = 0;
		Web::Kind   kind = Web::Kind::kLink;  // kLink / kAd / kSlider / kToggle / kInput / kChoice
		int         block = -1;               // index in the page's blocks
		std::string target, label;  // a slider: with its number filled in
		bool        slider = false;  // a number picker (Web::Kind::kSlider): Left / Right change it
		int         lo = 0, hi = 0, value = 0;
		int         x = -1, w = 0;  // a tile (Web::Kind::kTile): its column on the canvas; x < 0: a full-width row
	};

	// what a page looked like when it was last drawn: keys move the selection over it
	struct BlockLayout
	{
		std::string            key;  // the page drawn (empty: none yet)
		std::vector<BlockLink> links;
		int                    contentH = 0, viewH = 1;
		int                    caretTop = -1, caretBot = -1;  // the caret of a rich block when last drawn (content pixels)

		bool Laid(const std::string& a_key) const { return !key.empty() && key == a_key; }
		// the selected link of this page's layout, or nullptr
		const BlockLink* Link(const std::string& a_key, int a_sel) const
		{
			return Laid(a_key) && a_sel >= 0 && a_sel < int(links.size()) ? &links[std::size_t(a_sel)] : nullptr;
		}
	};

	struct BlockSource
	{
		const std::string*                        dir = nullptr;   // folder for relative picture paths (UTF-8)
		const std::map<std::string, std::string>* vars = nullptr;  // {name} variables to expand (SolNet only)
		const std::string*                        mem = nullptr;   // "img": "mem:<name>" -> picture "<*mem><name>"
		bool                                      absolute = false;  // may name absolute local paths (native apps only)
	};

	// a file path from page / app data that may be opened: never a network or device path (\\server\share,
	// //server, \\?\...: opening one makes Windows connect out and send the user's credentials); with
	// a_absolute false also only relative paths that stay in their folder (no drive, no leading slash, no "..")
	bool PathAllowed(const std::string& a_path, bool a_absolute);

	// a picture an app drew itself (StarPhoneAPI SetImage), shown by "img": "mem:<name>"; a_key = BlockSource::mem +
	// name. Empty a_rgba removes it. Kept until replaced (not in the file picture cache). OS lock held.
	void PutImage(const std::string& a_key, std::vector<std::uint8_t> a_rgba, int a_w, int a_h);
	void DropImages(const std::string& a_prefix);  // every picture whose key starts with a_prefix
	// a canvas page (StarPhoneAPI "canvas"): the picture fitted into the area; false while it is not there yet
	bool DrawCanvasPage(Gfx::Canvas& c, const BlockSource& a_src, const std::string& a_file, int a_x, int a_y, int a_w, int a_h);

	// a_blocks between a_top and a_limit; a_key names the page (layout, slider values); a_sel / a_scroll: the selected
	// link (-1 none) and the content pixels scrolled, clamped to the page; a_selId: the selection box id (SelBox)
	void DrawBlocks(Gfx::Canvas& c, int a_top, int a_limit, const std::vector<Web::Block>& a_blocks, const BlockSource& a_src,
		const std::string& a_key, int& a_sel, int& a_scroll, int a_selId, BlockLayout& a_layout);

	// the mouse cursor over link a_id of the page a_key as last drawn (DrawBlocks names its links in view as targets):
	// select it; false when that page has no such link. The buttons of a choice ("one of", tabs) are targets of their
	// own, kHitOption + link * 64 + option: a_option gets the option (-1: the link as a whole)
	inline constexpr int kHitOption = 0x01000000;
	inline bool          BlockPoint(const BlockLayout& a_layout, const std::string& a_key, int a_id, int& a_sel, int* a_option = nullptr)
	{
		if (a_option) *a_option = -1;
		int link = a_id, option = -1;
		if (a_id >= kHitOption) {
			link = (a_id - kHitOption) / 64;
			option = (a_id - kHitOption) % 64;
		}
		if (!a_layout.Laid(a_key) || link < 0 || link >= int(a_layout.links.size())) return false;
		a_sel = link;
		if (a_option) *a_option = option;
		return true;
	}

	// Up / Down: the next link on screen, else scroll; false when nothing moved
	bool BlockNav(const BlockLayout& a_layout, const std::string& a_key, OS::Key a_dir, int& a_sel, int& a_scroll);
	// the mouse wheel: scroll the page a_notches (> 0 = up) by a tenth of the view each, the selection left alone (the
	// cursor picks what comes under it); false when the page is not laid out yet
	bool BlockWheel(const BlockLayout& a_layout, const std::string& a_key, int a_notches, int& a_scroll);
	// Left / Right on a selected tile: the nearest tile in the next column (past the outer column: the previous / next
	// tile); false when the selection is not a tile
	bool TileStep(const BlockLayout& a_layout, const std::string& a_key, int& a_sel, int& a_scroll, bool a_right);
	// Left / Right on a selected slider: its number (held down: bigger steps); false when it did not change
	bool SliderStep(const BlockLayout& a_layout, const std::string& a_key, int a_sel, bool a_right);
	// the stored number of slider a_index on page a_key goes back to the page's start value
	void ForgetSlider(const std::string& a_key, int a_index);
}
