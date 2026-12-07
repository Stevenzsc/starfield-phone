// Rich text blocks: markup -> styled runs -> wrapped lines (os/rich.h).

#include "os/rich.h"

#include <algorithm>
#include <cctype>
#include <iterator>
#include <cmath>
#include <cstdlib>

namespace
{
	using namespace Gfx;

	constexpr Rgb kSelect{ 0x2F, 0x6F, 0xC8 };  // the background of selected text ({[} .. {]})

	struct Style
	{
		bool bold = false, underline = false, strike = false, highlight = false, select = false;
		Rgb  color = kText;
	};

	struct Run
	{
		std::string text;
		Style       style;
		bool        caret = false;
	};

	int CharLen(unsigned char a_c) { return a_c < 0x80 ? 1 : (a_c >> 5) == 6 ? 2 : (a_c >> 4) == 14 ? 3 : (a_c >> 3) == 30 ? 4 : 1; }

	bool Hex6(const std::string& a_s, std::size_t a_at, Rgb& a_out)
	{
		if (a_at + 6 > a_s.size()) return false;
		for (std::size_t i = 0; i < 6; ++i) {
			if (!std::isxdigit(static_cast<unsigned char>(a_s[a_at + i]))) return false;
		}
		const auto v = std::strtoul(a_s.substr(a_at, 6).c_str(), nullptr, 16);
		a_out = { std::uint8_t(v >> 16), std::uint8_t(v >> 8), std::uint8_t(v) };
		return true;
	}

	// inline markup of one line -> runs
	// a_sel: a selection ({[} .. {]}) open at the line's start; on return, open at its end
	std::vector<Run> Runs(const std::string& a_s, Rgb a_base, bool a_bold, bool& a_sel)
	{
		std::vector<Run> out;
		Style            st;
		st.color = a_base;
		st.bold = a_bold;
		st.select = a_sel;
		std::vector<Rgb> colors;
		std::string      cur;
		auto             flush = [&] {
            if (!cur.empty()) out.push_back({ std::move(cur), st, false });
            cur.clear();
		};
		for (std::size_t i = 0; i < a_s.size();) {
			const char c = a_s[i];
			auto       two = [&](const char* a_t) { return i + 1 < a_s.size() && a_s[i] == a_t[0] && a_s[i + 1] == a_t[1]; };
			if (c == '\\' && i + 1 < a_s.size()) {
				const int n = CharLen(static_cast<unsigned char>(a_s[i + 1]));
				cur += a_s.substr(i + 1, std::size_t(n));
				i += 1 + std::size_t(n);
			} else if (two("**")) {
				flush();
				st.bold = a_bold ? true : !st.bold;  // headings stay bold
				i += 2;
			} else if (two("__")) {
				flush();
				st.underline = !st.underline;
				i += 2;
			} else if (two("~~")) {
				flush();
				st.strike = !st.strike;
				i += 2;
			} else if (two("==")) {
				flush();
				st.highlight = !st.highlight;
				i += 2;
			} else if (a_s.compare(i, 3, "{|}") == 0) {
				flush();
				out.push_back({ {}, st, true });
				i += 3;
			} else if (a_s.compare(i, 3, "{[}") == 0 || a_s.compare(i, 3, "{]}") == 0) {
				flush();
				st.select = a_s[i + 1] == '[';
				i += 3;
			} else if (a_s.compare(i, 3, "{/}") == 0) {
				flush();
				if (!colors.empty()) {
					st.color = colors.back();
					colors.pop_back();
				}
				i += 3;
			} else if (Rgb col; a_s.compare(i, 2, "{#") == 0 && a_s.size() > i + 8 && a_s[i + 8] == '}' && Hex6(a_s, i + 2, col)) {
				flush();
				colors.push_back(st.color);
				st.color = col;
				i += 9;
			} else {
				const int n = CharLen(static_cast<unsigned char>(c));
				cur += a_s.substr(i, std::size_t(n));
				i += std::size_t(n);
			}
		}
		flush();
		a_sel = st.select;
		return out;
	}

	bool IsLead(const std::string& a_s, std::size_t a_at)  // the caret and selection marks (may stand before a line marker)
	{
		return a_s.compare(a_at, 3, "{|}") == 0 || a_s.compare(a_at, 3, "{[}") == 0 || a_s.compare(a_at, 3, "{]}") == 0;
	}

	bool Wide(const std::string& a_ch)  // CJK and other scripts without spaces: every character may end a line
	{
		const auto cps = Decode(a_ch.c_str());
		return !cps.empty() && cps[0] >= 0x2E80;
	}

	// the text split where a line may end: words with their spaces, single wide characters
	std::vector<std::string> Atoms(const std::string& a_text)
	{
		std::vector<std::string> out;
		std::string              word;
		for (std::size_t i = 0; i < a_text.size();) {
			const int         n = CharLen(static_cast<unsigned char>(a_text[i]));
			const std::string ch = a_text.substr(i, std::size_t(n));
			i += std::size_t(n);
			if (Wide(ch)) {
				if (!word.empty()) out.push_back(std::move(word)), word.clear();
				out.push_back(ch);
			} else if (ch == " ") {
				word += ch;
				out.push_back(std::move(word));
				word.clear();
			} else {
				word += ch;
			}
		}
		if (!word.empty()) out.push_back(std::move(word));
		return out;
	}

	int Width(const std::string& a_s, float a_px, bool a_bold)
	{
		return TextWidth(a_s.c_str(), a_px) + (a_bold ? std::max(1, int(a_px / 18.0f)) : 0);
	}
}

namespace Kit
{
	RichLayout LayoutRich(const std::string& a_src, float a_px, int a_width)
	{
		RichLayout out;
		int        y = 0;
		bool       sel = false;  // inside {[} .. {]}
		std::size_t start = 0;
		while (start <= a_src.size()) {
			std::size_t end = a_src.find('\n', start);
			if (end == std::string::npos) end = a_src.size();
			std::string line = a_src.substr(start, end - start);
			start = end + 1;
			if (!line.empty() && line.back() == '\r') line.pop_back();
			// a caret or selection mark before the line's marker stays at the start of its text
			std::string lead;
			while (IsLead(line, 0)) {
				lead += line.substr(0, 3);
				line.erase(0, 3);
			}
			float px = a_px;
			int   deco = 0, indent = 0;
			Rgb   base = kText;
			bool  bold = false;
			if (line.compare(0, 3, "## ") == 0) px = a_px * 1.15f, bold = true, line.erase(0, 3);
			else if (line.compare(0, 2, "# ") == 0) px = a_px * 1.35f, bold = true, line.erase(0, 2);
			else if (line.compare(0, 2, "- ") == 0) deco = 1, line.erase(0, 2);
			else if (line.compare(0, 2, "> ") == 0) deco = 2, base = kDim, line.erase(0, 2);
			else if (line.compare(0, 4, "[ ] ") == 0) deco = 3, line.erase(0, 4);
			else if (line.compare(0, 4, "[x] ") == 0 || line.compare(0, 4, "[X] ") == 0) deco = 4, base = kDim, line.erase(0, 4);
			if (deco) indent = int(px * 1.3f);
			const int lineH = int(px * 1.42f);
			RichLine  cur;
			cur.y = y;
			cur.h = lineH;
			cur.px = px;
			cur.deco = deco;
			int  x = indent;
			auto newLine = [&] {
				out.lines.push_back(std::move(cur));
				y += lineH;
				cur = {};
				cur.y = y;
				cur.h = lineH;
				cur.px = px;
				cur.deco = deco == 0 || deco == 1 || deco >= 3 ? 0 : deco;  // a quote bar runs on; bullets only once
				x = indent;
			};
			for (const auto& run : Runs(lead + line, base, bold, sel)) {
				if (run.caret) {
					out.caretX = x;
					out.caretY = y;
					out.caretH = lineH;
					continue;
				}
				for (auto atom : Atoms(run.text)) {
					int w = Width(atom, px, run.style.bold);
					// closing punctuation never starts a line (it may hang past the edge)
					static const std::string kNoStart = "，。、！？；：）」』》”’,.!?;:)";
					const bool hang = !atom.empty() && atom.size() <= 3 && atom.size() == std::size_t(CharLen(static_cast<unsigned char>(atom[0]))) &&
					                  kNoStart.find(atom) != std::string::npos && x + w <= a_width + int(px);
					if (x + w > a_width && x > indent && !hang) {
						newLine();
						if (atom == " ") continue;
					}
					// a word wider than the line: by characters
					while (w > a_width - indent && atom.size() > 1) {
						std::size_t cut = 0;
						int         cw = 0;
						while (cut < atom.size()) {
							const int n = CharLen(static_cast<unsigned char>(atom[cut]));
							const int nw = Width(atom.substr(0, cut + std::size_t(n)), px, run.style.bold);
							if (nw > a_width - x && cut > 0) break;
							cut += std::size_t(n);
							cw = nw;
						}
						cur.pieces.push_back({ x, atom.substr(0, cut), px, run.style.color, run.style.bold, run.style.underline, run.style.strike, run.style.highlight, run.style.select });
						atom.erase(0, cut);
						x += cw;
						newLine();
						w = Width(atom, px, run.style.bold);
					}
					if (atom.empty()) continue;
					cur.pieces.push_back({ x, atom, px, run.style.color, run.style.bold, run.style.underline, run.style.strike, run.style.highlight, run.style.select });
					x += w;
				}
			}
			if (sel && end < a_src.size()) cur.selNl = x;  // the selection goes on past the line break: a mark for it
			out.lines.push_back(std::move(cur));
			y += lineH;
			if (end >= a_src.size()) break;
		}
		// merge neighbouring pieces of the same style (fewer Text calls)
		for (auto& l : out.lines) {
			std::vector<RichPiece> merged;
			for (auto& p : l.pieces) {
				if (!merged.empty()) {
					auto& m = merged.back();
					if (m.bold == p.bold && m.underline == p.underline && m.strike == p.strike && m.highlight == p.highlight && m.select == p.select &&
						m.color.r == p.color.r && m.color.g == p.color.g && m.color.b == p.color.b && m.px == p.px) {
						m.text += p.text;
						continue;
					}
				}
				merged.push_back(std::move(p));
			}
			l.pieces = std::move(merged);
		}
		out.h = y;
		return out;
	}

	void DrawRich(Gfx::Canvas& c, const RichLayout& a_l, int a_x, int a_y)
	{
		const int clip0 = c.clipY0, clip1 = c.clipY1 > c.clipY0 ? c.clipY1 : c.h;
		for (const auto& l : a_l.lines) {
			const int ly = a_y + l.y;
			if (ly + l.h < clip0 || ly > clip1) continue;
			const float px = l.px;
			switch (l.deco) {
			case 1: Disc(c, float(a_x) + px * 0.4f, float(ly) + px * 0.72f, std::max(2.0f, px * 0.14f), kText); break;
			case 2: Rect(c, a_x + int(px * 0.2f), ly, std::max(2, int(px * 0.12f)), l.h, kLine); break;
			case 3:
			case 4: {
				const int s = int(px * 0.8f), bx = a_x, by = ly + int(px * 0.3f);
				Frame(c, bx, by, s, s, std::max(1, int(px / 16.0f)), kText);
				if (l.deco == 4) Rect(c, bx + s / 4, by + s / 4, s - s / 2, s - s / 2, kStripe[3]);
				break;
			}
			default: break;
			}
			if (l.selNl >= 0) Rect(c, a_x + l.selNl, ly + int(px * 0.06f), std::max(4, int(px * 0.35f)), int(px * 1.34f), kSelect, 0.55f);
			for (const auto& p : l.pieces) {
				const int w = TextWidth(p.text.c_str(), p.px);
				const int x = a_x + p.x;
				if (p.select) Rect(c, x, ly + int(px * 0.06f), w, int(px * 1.34f), kSelect, 0.55f);
				if (p.highlight) Rect(c, x, ly + int(px * 0.12f), w, int(px * 1.22f), kGold, 0.35f);
				Text(c, x, ly, p.text.c_str(), p.px, p.color);
				if (p.bold) Text(c, x + std::max(1, int(p.px / 18.0f)), ly, p.text.c_str(), p.px, p.color);
				const int t = std::max(1, int(p.px / 16.0f));
				if (p.underline) Rect(c, x, ly + int(p.px * 1.22f), w, t, p.color);
				if (p.strike) Rect(c, x, ly + int(p.px * 0.68f), w, std::max(2, int(p.px / 10.0f)), kWarn);  // thick and red: CJK strokes hide a thin line
			}
		}
		if (a_l.caretY >= 0) Rect(c, a_x + a_l.caretX, a_y + a_l.caretY + a_l.caretH / 10, std::max(2, a_l.caretH / 14), a_l.caretH * 8 / 10, kStripe[3]);
	}

	std::string RichPlain(const std::string& a_src)
	{
		std::string out;
		for (std::size_t i = 0; i < a_src.size();) {
			if (a_src[i] == '\\' && i + 1 < a_src.size()) {
				const int n = CharLen(static_cast<unsigned char>(a_src[i + 1]));
				out += a_src.substr(i + 1, std::size_t(n));
				i += 1 + std::size_t(n);
				continue;
			}
			if (a_src.compare(i, 2, "**") == 0 || a_src.compare(i, 2, "__") == 0 || a_src.compare(i, 2, "~~") == 0 || a_src.compare(i, 2, "==") == 0) {
				i += 2;
				continue;
			}
			if (IsLead(a_src, i) || a_src.compare(i, 3, "{/}") == 0) {
				i += 3;
				continue;
			}
			if (Rgb col; a_src.compare(i, 2, "{#") == 0 && a_src.size() > i + 8 && a_src[i + 8] == '}' && Hex6(a_src, i + 2, col)) {
				i += 9;
				continue;
			}
			out += a_src[i++];
		}
		return out;
	}
}
