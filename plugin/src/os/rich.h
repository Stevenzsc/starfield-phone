#pragma once

#include "os/gfx.h"

#include <string>
#include <vector>

// Rich text blocks ({ "rich": T }, StarPhoneAPI.h "Rich text"): a small markup laid out into lines and drawn.
// Per line: "# " / "## " heading, "- " bullet, "> " quote, "[ ] " / "[x] " check box. Inline: **bold**,
// __underline__, ~~strike~~, ==highlight==, {#RRGGBB}colour{/}, \x escapes x, {|} caret, {[} .. {]}
// selection (may span lines).
// This file does not use CommonLibSF.
namespace Kit
{
	struct RichPiece
	{
		int         x = 0;  // from the block's left edge
		std::string text;
		float       px = 0;
		Gfx::Rgb    color{};
		bool        bold = false, underline = false, strike = false, highlight = false, select = false;
	};

	struct RichLine
	{
		int                    y = 0, h = 0;  // from the block's top
		float                  px = 0;        // text size of the line
		int                    deco = 0;      // 0 none, 1 bullet, 2 quote, 3 empty box, 4 checked box
		int                    decoX = 0;     // where the bullet / box is drawn
		int                    selNl = -1;    // the selection runs on past the line's end: its mark from here (-1 none)
		std::vector<RichPiece> pieces;
	};

	struct RichLayout
	{
		std::vector<RichLine> lines;
		int                   h = 0;
		int                   caretX = -1, caretY = -1, caretH = 0;  // caret box (-1: no caret)
	};

	RichLayout LayoutRich(const std::string& a_src, float a_px, int a_width);
	void       DrawRich(Gfx::Canvas& c, const RichLayout& a_l, int a_x, int a_y);
	std::string RichPlain(const std::string& a_src);  // the text without markup (previews, search)
}
