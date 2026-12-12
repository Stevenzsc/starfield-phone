#include "os/blocks.h"

#include "gallery.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/images.h"
#include "os/rich.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <thread>
#include <tuple>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	// ---- pictures: files go through the OS picture cache (os/images.h: one worker thread, decoded at the size asked
	// for, kept within a memory budget). Each file used to get its own decode thread and a 32-picture cache: a photo
	// picker with 40 thumbnails started 40 full-size decodes at once and evicted and reloaded them (the game stuttered).
	using Picture = Images::Image;
	// the pictures handed out recently, so a pointer stays valid for the frame that asked (OS lock)
	std::map<std::tuple<std::wstring, int, int>, std::shared_ptr<const Picture>> g_held;
	std::deque<std::tuple<std::wstring, int, int>>                                g_heldOrder;
	constexpr std::size_t                                                         kHeld = 160;

	std::map<std::string, Picture> g_memImages;  // Kit::PutImage, by key

	// the decoded picture (px empty: it could not be loaded), or nullptr while a worker thread decodes it
	const Picture* Image(const BlockSource& a_src, const std::string& a_file, int a_maxW, int a_maxH)
	{
		if (a_file.rfind("mem:", 0) == 0) {
			static const Picture kNone;
			if (!a_src.mem) return &kNone;
			const auto it = g_memImages.find(*a_src.mem + a_file.substr(4));
			return it != g_memImages.end() ? &it->second : nullptr;  // not given yet: "loading"
		}
		if (!PathAllowed(a_file, a_src.absolute)) {
			static const Picture kRefused;
			static std::string   logged;
			if (logged != a_file) {
				logged = a_file;
				OS::Log("web: image path '%s' refused (outside its folder, or a network path)", a_file.c_str());
			}
			return &kRefused;
		}
		const std::string* a_dir = a_src.dir;
		const bool         absolute = a_file.size() > 2 && a_file[1] == ':';
		const std::string  u8 = !a_dir || a_dir->empty() || absolute ? a_file : *a_dir + "\\" + a_file;
		const std::wstring path = std::filesystem::path(std::u8string(u8.begin(), u8.end())).wstring();
		auto pic = Images::Get(path, a_maxW, a_maxH);
		if (!pic) return nullptr;  // decoding: "loading" (ExtApp::Seq follows Images::Seq for the redraw)
		const auto key = std::make_tuple(path, a_maxW, a_maxH);
		auto&      slot = g_held[key];
		if (!slot) {
			g_heldOrder.push_back(key);
			if (pic->px.empty()) OS::Log("web: image '%s' could not be loaded", u8.c_str());
		}
		slot = std::move(pic);
		const Picture* out = slot.get();
		while (g_heldOrder.size() > kHeld) {
			g_held.erase(g_heldOrder.front());
			g_heldOrder.pop_front();
		}
		return out;
	}

	// slider values by "page key#link index"; a slider not in here shows its start value
	std::map<std::string, int>  g_sliders;
	int                         g_sliderStreak = 0;  // Left / Right presses in a row on a slider (faster steps)
	std::chrono::steady_clock::time_point g_sliderLast{};

	// ---- a label / value value "{bars:3}" or "{bars:3-1}" (a range) is drawn as signal bars like the status bar's ----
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

	// one laid-out block (content coordinates: y = 0 at the top of the scrolled area)
	struct Item
	{
		const Web::Block*        block = nullptr;
		int                      y = 0, h = 0;
		std::vector<std::string> lines, sub;  // wrapped text; link sub line / pair value lines
		std::string              a, b;        // pair label / value
		const Picture*           image = nullptr;
		int                      link = -1;
		int                      x = 0, w = 0;   // kTile: its column
		float                    series = 0.0f;  // slider: the knob position 0..1
		std::shared_ptr<RichLayout> rich;        // kRich
	};

	// a picture scaled to fit a_w x a_h (aspect kept, centred), inside the clip rows; opaque pixels are copied, the
	// others blended (canvas pages are redrawn often: no per-pixel blending where it is not needed)
	void DrawPicture(Canvas& c, const Picture& a_im, int a_x, int a_y, int a_w, int a_h)
	{
		if (a_im.px.empty() || a_w <= 0 || a_h <= 0) return;
		const float s = std::min(float(a_w) / float(a_im.w), float(a_h) / float(a_im.h));
		const int   dw = std::max(1, int(float(a_im.w) * s)), dh = std::max(1, int(float(a_im.h) * s));
		const int   ox = a_x + (a_w - dw) / 2, oy = a_y + (a_h - dh) / 2;
		const int   clip1 = c.clipY1 > c.clipY0 ? c.clipY1 : c.h;
		const int   y0 = std::max({ 0, oy, c.clipY0 }), y1 = std::min({ c.h, oy + dh, clip1 });
		const int   x0 = std::max(0, ox), x1 = std::min(c.w, ox + dw);
		if (x1 <= x0 || y1 <= y0) return;
		std::vector<int> sxs(std::size_t(x1 - x0));  // source column per destination column
		for (int x = x0; x < x1; ++x) sxs[std::size_t(x - x0)] = std::min(a_im.w - 1, int(float(x - ox) / s));
		for (int y = y0; y < y1; ++y) {
			const int   sy = std::min(a_im.h - 1, int(float(y - oy) / s));
			const auto* row = &a_im.px[std::size_t(sy) * std::size_t(a_im.w) * 4];
			auto*       dst = &c.px[(std::size_t(y) * std::size_t(c.w) + std::size_t(x0)) * 4];
			for (int x = x0; x < x1; ++x, dst += 4) {
				const auto* p = row + std::size_t(sxs[std::size_t(x - x0)]) * 4;
				if (p[3] == 255) {
					dst[0] = p[0], dst[1] = p[1], dst[2] = p[2];
				} else if (p[3]) {
					c.Blend(x, y, { p[0], p[1], p[2] }, p[3] / 255.0f);
				}
			}
		}
	}
}

namespace Kit
{
	bool DrawCanvasPage(Canvas& c, const BlockSource& a_src, const std::string& a_file, int a_x, int a_y, int a_w, int a_h)
	{
		const Picture* im = Image(a_src, a_file, a_w, a_h);
		if (!im || im->px.empty()) return false;
		DrawPicture(c, *im, a_x, a_y, a_w, a_h);
		return true;
	}

	void DrawBlocks(Canvas& c, int top, int limit, const std::vector<Web::Block>& blocks, const BlockSource& a_src,
		const std::string& key, int& a_sel, int& a_scroll, int a_selId, BlockLayout& L)
	{
		const float H = float(c.h), W = float(c.w);
		const int   pad = Pad(c);
		const float f = std::max(13.0f, H * 0.04f);
		const bool samePage = L.key == key;
		L.key = key;
		L.links.clear();
		L.viewH = std::max(1, limit - top);
		L.contentH = 0;
		// SolNet {name}-style variables: site pages only (an external app's text is shown as it is)
		auto ex = [&](const std::string& a_text) { return a_src.vars ? Web::Expand(a_text, *a_src.vars) : a_text; };
		// layout
		const int   inner = int(W * 0.025f);
		const int   avail = c.w - 2 * pad - 2 * inner;
		const float lineH = f * 1.38f, subF = f * 0.78f, noteF = f * 0.8f;
		const int   barH = std::max(3, int(H * 0.008f));
		std::vector<Item> items;
		items.reserve(blocks.size());
		int cy = 0;
		// tiles: blocks in a row share a masonry grid (2 columns upright, 3 wide), each picture in the shorter column
		const int        tileGap = std::max(4, int(W * 0.02f));
		int              tileW = 0;
		std::vector<int> colY;  // empty: not in a grid
		for (const auto& b : blocks) {
			if (b.kind != Web::Kind::kTile && !colY.empty()) {  // the grid ends below its longest column
				cy = *std::max_element(colY.begin(), colY.end()) + int(f * 0.3f);
				colY.clear();
			}
			Item it;
			it.block = &b;
			it.y = cy;
			const auto text = ex(b.text.Get());
			switch (b.kind) {
			case Web::Kind::kTile: {
				if (colY.empty()) {  // a new grid: its columns from the first tile ("cols")
					const int cols = !b.series.empty() ? std::clamp(int(b.series[0]), 1, 4) : W > H ? 3 : 2;
					tileW = (c.w - 2 * pad - (cols - 1) * tileGap) / cols;
					colY.assign(std::size_t(cols), cy);
				}
				it.link = b.target.empty() ? -1 : int(L.links.size());  // no link: a picture only
				it.image = Image(a_src, b.thumb, tileW, tileW * 2);
				const float aspect = it.image && !it.image->px.empty() ? float(it.image->h) / float(std::max(1, it.image->w)) : 0.75f;
				const int   h = std::clamp(int(float(tileW) * aspect), tileW / 2, tileW * 2);
				const int   col = int(std::min_element(colY.begin(), colY.end()) - colY.begin());
				it.x = pad + col * (tileW + tileGap);
				it.w = tileW;
				it.y = colY[std::size_t(col)];
				it.h = h;
				const auto cap = ex(b.value.Get());
				if (!cap.empty()) it.lines = { Fit(cap, subF, tileW - int(f * 0.6f)) };
				if (it.link >= 0) {
					BlockLink lk{ it.y, h, b.kind, int(items.size()), b.target, text };
					lk.x = it.x;
					lk.w = tileW;
					L.links.push_back(std::move(lk));
				}
				colY[std::size_t(col)] += h + tileGap;
				items.push_back(std::move(it));
				continue;  // the grid, not cy, moves on
			}
			case Web::Kind::kHeading:
				it.lines = Wrap(text, f * 0.85f, avail);
				it.h = int(f * 0.6f) + int(f * 0.85f * 1.35f) * int(it.lines.size()) + int(f * 0.45f);
				break;
			case Web::Kind::kParagraph:
				it.lines = Wrap(text, f * b.scale, avail);
				it.h = int(lineH * b.scale) * int(it.lines.size()) + int(f * 0.45f);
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
				it.link = int(L.links.size());
				const int lead = b.icon || !b.thumb.empty() ? int(f * 1.9f) : 0;  // icon / thumbnail column
				if (!b.thumb.empty()) it.image = Image(a_src, b.thumb, int(f * 3), int(f * 3));
				it.lines = Wrap(text, f, avail - int(f * 1.4f) - lead);
				const auto sub = (b.kind == Web::Kind::kAd ? std::string(Tr("广告")) + " · " : std::string{}) + ex(b.value.Get());
				if (!sub.empty()) it.sub = Wrap(sub, subF, avail - int(f * 1.4f) - lead);
				const int rowH = int(f * 0.55f) * 2 + int(lineH) * int(it.lines.size()) + int(subF * 1.35f) * int(it.sub.size());
				L.links.push_back({ cy, rowH, b.kind, int(items.size()), b.target, text });
				it.h = rowH + int(f * 0.3f);  // gap under the row
				break;
			}
			case Web::Kind::kToggle: {
				it.link = int(L.links.size());
				const int sw = int(f * 2.2f);  // the switch
				it.lines = Wrap(text, f, avail - sw - int(f));
				if (!b.value.Empty()) it.sub = Wrap(b.value.Get(), subF, avail - sw - int(f));
				const int rowH = int(f * 0.55f) * 2 + int(lineH) * int(it.lines.size()) + int(subF * 1.35f) * int(it.sub.size());
				const bool on = b.fraction > 0.5f;
				L.links.push_back({ cy, rowH, b.kind, int(items.size()), Web::Expand(b.target, { { "on", on ? "1" : "0" } }), text });
				it.h = rowH + int(f * 0.3f);
				break;
			}
			case Web::Kind::kInput: {
				it.link = int(L.links.size());
				it.a = text;
				it.b = b.value.zh;
				const int rowH = int(f * 0.5f) + (text.empty() ? 0 : int(subF * 1.4f)) + int(f * 1.9f) + int(f * 0.45f);
				L.links.push_back({ cy, rowH, b.kind, int(items.size()), b.target, b.value.zh });
				it.h = rowH + int(f * 0.3f);
				break;
			}
			case Web::Kind::kChoice: {
				it.link = int(L.links.size());
				it.a = text;
				const int n = int(b.options.size());
				const int v = b.series.empty() ? 0 : std::clamp(int(b.series[0]), 0, std::max(0, n - 1));
				const int rowH = int(f * 0.45f) + (text.empty() ? 0 : int(subF * 1.4f)) + int(f * 1.9f) + int(f * 0.45f);
				BlockLink lc{ cy, rowH, b.kind, int(items.size()), Web::Expand(b.target, { { "i", std::to_string(v) } }), text };
				lc.lo = 0;
				lc.hi = std::max(0, n - 1);
				lc.value = v;
				L.links.push_back(std::move(lc));
				it.h = rowH + int(f * 0.3f);
				break;
			}
			case Web::Kind::kSlider: {
				it.link = int(L.links.size());
				const int  lo = b.series.size() >= 4 ? int(b.series[0]) : 1;
				const int  hi = b.series.size() >= 4 ? int(b.series[1]) : 1;
				const int  unit = b.series.size() >= 4 ? int(b.series[3]) : 0;
				const auto found = g_sliders.find(key + "#" + std::to_string(it.link));
				const int  v = std::clamp(found != g_sliders.end() ? found->second : (b.series.size() >= 4 ? int(b.series[2]) : lo), lo, std::max(lo, hi));
				it.a = text;
				it.b = std::to_string(v) + " / " + std::to_string(hi);
				it.sub = Wrap(Web::SliderText(ex(b.value.Get()), v, unit), subF, avail - int(f * 1.4f));
				it.series = float(hi > lo ? float(v - lo) / float(hi - lo) : 1.0f);
				const int rowH = int(f * 0.55f) * 2 + int(lineH) + int(f * 1.1f) + int(subF * 1.35f) * int(it.sub.size());
				BlockLink lp{ cy, rowH, b.kind, int(items.size()), Web::SliderText(b.target, v, unit), Web::SliderText(text, v, unit) };
				lp.slider = true;
				lp.lo = lo;
				lp.hi = std::max(lo, hi);
				lp.value = v;
				L.links.push_back(std::move(lp));
				it.h = rowH + int(f * 0.3f);
				break;
			}
			case Web::Kind::kRich:
				it.rich = std::make_shared<RichLayout>(LayoutRich(text, f * b.scale, avail));
				it.h = it.rich->h + int(f * 0.45f);
				break;
			case Web::Kind::kRule: it.h = int(f * 0.9f); break;
			case Web::Kind::kChart:
				if (!text.empty()) it.lines = Wrap(text, noteF, avail);
				it.h = int(noteF * 1.4f) * int(it.lines.size()) + int(H * 0.17f) + int(f * 0.6f);
				break;
			case Web::Kind::kNote:
				it.lines = Wrap(text, noteF * b.scale, avail);
				it.h = int(noteF * b.scale * 1.4f) * int(it.lines.size()) + int(f * 0.35f);
				break;
			case Web::Kind::kRing: {
				// the ring left, title and sub line right of it
				const int d = int(f * 3.2f);
				it.lines = Wrap(text, f, avail - d - int(f));
				if (!b.value.Empty()) it.sub = Wrap(ex(b.value.Get()), subF, avail - d - int(f));
				const int th = int(lineH) * int(it.lines.size()) + int(subF * 1.35f) * int(it.sub.size());
				it.h = std::max(d, th) + int(f * 0.6f);
				break;
			}
			case Web::Kind::kMap:
				if (!text.empty()) it.lines = Wrap(text, noteF, avail);
				if (!b.target.empty()) it.image = Image(a_src, b.target, avail, int(H * 0.4f));
				it.h = int(noteF * 1.4f) * int(it.lines.size()) + int(H * 0.3f) + int(f * 0.6f);
				break;
			case Web::Kind::kImage:
				it.image = Image(a_src, b.target, avail, int(H * 0.45f));
				if (it.image && !it.image->px.empty()) {
					// an app's own picture can be bigger than the page: drawn smaller
					it.series = std::min({ 1.0f, float(avail) / float(it.image->w), H * 0.6f / float(it.image->h) });
					it.h = int(float(it.image->h) * it.series) + int(f * 0.5f);
				} else {
					it.h = int(f * 2.4f) + int(f * 0.5f);
				}
				break;
			default: it.h = 0; break;
			}
			cy += it.h;
			items.push_back(std::move(it));
		}
		if (!colY.empty()) cy = *std::max_element(colY.begin(), colY.end());
		L.contentH = cy;
		// a rich block with a caret (an app's editor): bring the caret into view when it moved (typing, arrow keys);
		// while it stays put the page may be scrolled away from it (Up / Down on the controller)
		for (const auto& it : items) {
			if (!it.rich || it.rich->caretY < 0) continue;
			const int cTop = it.y + it.rich->caretY, cBot = cTop + it.rich->caretH, margin = int(f * 1.5f);
			if (!samePage || cTop != L.caretTop || cBot != L.caretBot) {
				if (cTop - margin < a_scroll) a_scroll = cTop - margin;
				if (cBot + margin > a_scroll + L.viewH) a_scroll = cBot + margin - L.viewH;
				// on the text's last line: show what follows it too (an editor's key hints), as far as the caret stays
				// in view
				if (cBot + it.rich->caretH > it.y + it.rich->h) a_scroll = std::max(a_scroll, std::min(cy - L.viewH, cTop - margin));
				// on its first line: show what comes before it (pictures above the text), as far as the caret stays in view
				if (it.rich->caretY < it.rich->caretH) a_scroll = std::min(a_scroll, std::max(0, cBot + margin - L.viewH));
			}
			L.caretTop = cTop, L.caretBot = cBot;
			break;
		}
		const int maxScroll = std::max(0, cy - L.viewH);
		a_scroll = std::clamp(a_scroll, 0, maxScroll);
		if (a_sel >= int(L.links.size())) a_sel = -1;
		// selection box over the selected link
		FRect box{ -1, -1, 0, 0 };
		if (a_sel >= 0) {
			const auto& l = L.links[std::size_t(a_sel)];
			box = l.x >= 0 ? SelBox(a_selId, { l.x, top + l.y - a_scroll, l.w, l.h }) : SelBox(a_selId, { pad, top + l.y - a_scroll, c.w - 2 * pad, l.h });
		} else {
			SelReset();  // the next selection appears in place
		}
		ListArea(top, limit);
		RowMark(-1 - a_scroll, top);  // differs per scroll position: a scroll step animates
		// mouse targets: the links in view (their index; BlockPoint)
		for (std::size_t k = 0; k < L.links.size(); ++k) {
			const auto& l = L.links[k];
			const int   y0 = std::max(top, top + l.y - a_scroll), y1 = std::min(limit, top + l.y - a_scroll + l.h);
			if (y1 > y0) Hit(int(k), l.x >= 0 ? IRect{ l.x, y0, l.w, y1 - y0 } : IRect{ pad, y0, c.w - 2 * pad, y1 - y0 });
		}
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
				int       ty = iy;
				const int lh = int(lineH * b.scale);
				for (const auto& l : it.lines) {
					if (ty + lh >= top && ty <= limit) Text(c, pad + inner, ty, l.c_str(), f * b.scale, kText);  // long texts: visible lines only
					ty += lh;
				}
				break;
			}
			case Web::Kind::kRich:
				if (it.rich) DrawRich(c, *it.rich, pad + inner, iy);
				break;
			case Web::Kind::kRing: {
				const int   d = int(f * 3.2f);
				const float cx = float(pad + inner) + d / 2.0f, cyy = float(iy) + d / 2.0f, r = d / 2.0f - 1.0f, t = std::max(3.0f, f * 0.32f);
				Ring(c, cx, cyy, r - t / 2, t, kLine);
				// the filled arc, clockwise from 12 o'clock
				const float end = b.fraction * 6.2831853f;
				for (int y = int(cyy - r) - 1; y <= int(cyy + r) + 1; ++y) {
					for (int x = int(cx - r) - 1; x <= int(cx + r) + 1; ++x) {
						const float dx = float(x) + 0.5f - cx, dy = float(y) + 0.5f - cyy;
						const float dist = std::sqrt(dx * dx + dy * dy);
						if (dist > r || dist < r - t) continue;
						float a = std::atan2(dx, -dy);
						if (a < 0) a += 6.2831853f;
						if (a <= end) c.Blend(x, y, b.fraction < 0.25f ? kWarn : kStripe[3], 1.0f);
					}
				}
				char pct[8];
				std::snprintf(pct, sizeof(pct), "%d%%", int(std::lround(b.fraction * 100)));
				TextCentered(c, int(cx), int(cyy) - int(subF * 0.62f), pct, subF, kText);
				int ty = iy + std::max(0, (d - int(lineH) * int(it.lines.size()) - int(subF * 1.35f) * int(it.sub.size())) / 2);
				for (const auto& l : it.lines) {
					Text(c, pad + inner + d + int(f), ty, l.c_str(), f, kText);
					ty += int(lineH);
				}
				for (const auto& l : it.sub) {
					Text(c, pad + inner + d + int(f), ty, l.c_str(), subF, kDim);
					ty += int(subF * 1.35f);
				}
				break;
			}
			case Web::Kind::kMap: {
				int ty = iy;
				for (const auto& l : it.lines) {
					Text(c, pad + inner, ty, l.c_str(), noteF, kDim);
					ty += int(noteF * 1.4f);
				}
				const int mx = pad + inner, mw = avail, mh = int(H * 0.3f), my = ty + int(f * 0.15f);
				if (it.image && !it.image->px.empty()) DrawPicture(c, *it.image, mx, my, mw, mh);
				else Rect(c, mx, my, mw, mh, kPanel, 0.75f);
				Frame(c, mx, my, mw, mh, 1, kLine);
				for (std::size_t i = 0; i + 1 < b.series.size() && i / 2 < b.options.size(); i += 2) {
					const int px = mx + int(b.series[i] * float(mw - 1)), py = my + int(b.series[i + 1] * float(mh - 1));
					const int k = std::max(5, int(f * 0.35f));
					Rect(c, px - k / 2, py - k / 2, k, k, i == 0 ? kGold : kText);
					const auto label = b.options[i / 2].Get();
					if (!label.empty()) {
						const int lw = TextWidth(label.c_str(), noteF * 0.85f);
						const int lx = std::clamp(px + k, mx + 2, std::max(mx + 2, mx + mw - lw - 2));
						Text(c, lx, std::clamp(py - int(noteF * 0.55f), my, std::max(my, my + mh - int(noteF * 1.2f))), label.c_str(), noteF * 0.85f, kText);
					}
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
				const auto& l = L.links[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) {
					Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);
					Rect(c, pad, iy, 3, l.h, b.kind == Web::Kind::kAd ? kGold : kStripe[3]);
				}
				int       ty = iy + int(f * 0.55f);
				const int lead = b.icon || !b.thumb.empty() ? int(f * 1.9f) : 0;
				if (it.image && !it.image->px.empty()) {
					const int sz = std::min(int(f * 1.6f), l.h - 4);
					DrawPicture(c, *it.image, pad + inner, iy + (l.h - sz) / 2, sz, sz);
				} else if (b.icon && HasIcon(b.icon)) {
					Icon(c, pad + inner + int(f * 0.75f), iy + l.h / 2, b.icon, f * 1.1f, on ? kSelText : kText);
				}
				for (const auto& t : it.lines) {
					Text(c, pad + inner + lead, ty, t.c_str(), f, on ? kSelText : kText);
					ty += int(lineH);
				}
				for (const auto& t : it.sub) {
					Text(c, pad + inner + lead, ty, t.c_str(), subF, on ? kSelText : kDim);
					ty += int(subF * 1.35f);
				}
				Text(c, c.w - pad - inner - TextWidth("›", f * 1.2f), iy + l.h / 2 - int(f * 0.75f), "›", f * 1.2f, on ? kSelText : kDim);
				break;
			}
			case Web::Kind::kSlider: {
				const auto& l = L.links[std::size_t(it.link)];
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
			case Web::Kind::kToggle: {
				const auto& l = L.links[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) {
					Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);
					Rect(c, pad, iy, 3, l.h, kStripe[3]);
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
				// the switch: a pill with the knob left (off) or right (on)
				const bool sw = b.fraction > 0.5f;
				const int  pw = int(f * 2.2f), ph = int(f * 1.15f);
				const int  px = c.w - pad - inner - pw, py = iy + l.h / 2 - ph / 2;
				RoundRect(c, px, py, pw, ph, ph / 2, sw ? kStripe[3] : kLine, sw ? kStripe[3] : kLine);
				const int k = ph - 4;
				RoundRect(c, sw ? px + pw - k - 2 : px + 2, py + 2, k, k, k / 2, on ? kSelText : kText, on ? kSelText : kText);
				break;
			}
			case Web::Kind::kInput: {
				const auto& l = L.links[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);  // a row like a link (the selection box slides under)
				int         ty = iy + int(f * 0.5f);
				if (!it.a.empty()) {
					Text(c, pad + inner, ty, Fit(it.a, subF, avail).c_str(), subF, on ? kSelText : kDim);
					ty += int(subF * 1.4f);
				}
				const int fh = int(f * 1.9f), fx = pad + inner, fw = avail;
				Rect(c, fx, ty, fw, fh, kPanel, on ? 0.5f : 0.9f);
				Frame(c, fx, ty, fw, fh, 1, on ? kSelText : kLine);
				const bool        empty = it.b.empty();
				const std::string shown = empty ? b.hint.Get() : it.b;
				Text(c, fx + int(f * 0.5f), ty + (fh - int(f * 1.25f)) / 2, Fit(shown, f, fw - int(f * 1.5f)).c_str(), f, empty ? kDim : on ? kSelText : kText);
				break;
			}
			case Web::Kind::kChoice: {
				const auto& l = L.links[std::size_t(it.link)];
				const bool  on = a_sel == it.link && Covered(box, pad, iy, c.w - 2 * pad, l.h);
				if (!on) Rect(c, pad, iy, c.w - 2 * pad, l.h, kPanel, 0.75f);
				int         ty = iy + int(f * 0.45f);
				if (!it.a.empty()) {
					Text(c, pad + inner, ty, Fit(it.a, subF, avail).c_str(), subF, on ? kSelText : kDim);
					ty += int(subF * 1.4f);
				}
				const int n = std::max(1, int(b.options.size()));
				const int gap = std::max(2, int(f * 0.2f));
				const int bw = (avail - gap * (n - 1)) / n, bh = int(f * 1.9f);
				// one size for every button, small enough for the longest label ("Activities" in five tabs)
				float lf = f * 0.85f;
				// (text width is not quite proportional to the size: step down until every label fits)
				const int room = bw - int(f * 0.4f);
				for (const auto& o : b.options) {
					const auto t = o.Get();
					for (int k = 0; k < 24 && lf > f * 0.45f && TextWidth(t.c_str(), lf) > room; ++k) lf *= 0.95f;
				}
				lf = std::max(lf, f * 0.45f);
				for (int i = 0; i < n && i < int(b.options.size()); ++i) {
					const int  bx = pad + inner + i * (bw + gap);
					const bool picked = i == l.value;
					// each button a mouse target of its own (BlockPoint), over the link's
					if (const int hy0 = std::max(ty, c.clipY0), hy1 = std::min(ty + bh, c.clipY1); hy1 > hy0 && i < 64)
						Hit(kHitOption + it.link * 64 + i, { bx, hy0, bw, hy1 - hy0 });
					if (picked) Rect(c, bx, ty, bw, bh, on ? kSelText : kStripe[3], on ? 0.9f : 1.0f);
					else Frame(c, bx, ty, bw, bh, 1, on ? kSelText : kLine);
					const auto label = Fit(b.options[std::size_t(i)].Get(), lf, bw - int(f * 0.4f));
					TextCentered(c, bx + bw / 2, ty + (bh - int(lf * 1.235f)) / 2, label.c_str(), lf, picked ? (on ? kSelBg : kBgBottom) : on ? kSelText : kText);
				}
				break;
			}
			case Web::Kind::kTile: {
				const bool marked = b.fraction > 0.5f;
				if (it.image && !it.image->px.empty()) {
					Rect(c, it.x, iy, it.w, it.h, kPanel, 0.75f);
					DrawPicture(c, *it.image, it.x, iy, it.w, it.h);
				} else {
					Rect(c, it.x, iy, it.w, it.h, kPanel, 0.75f);
					TextCentered(c, it.x + it.w / 2, iy + it.h / 2 - int(subF * 0.6f), it.image ? Tr("图片无法加载") : Tr("图片加载中…"), subF, kDim);
				}
				if (!it.lines.empty()) {  // the caption on a dark strip at the bottom
					const int sh = int(subF * 1.5f);
					Rect(c, it.x, iy + it.h - sh, it.w, sh, kBgBottom, 0.65f);
					Text(c, it.x + int(f * 0.3f), iy + it.h - sh + int(subF * 0.2f), it.lines[0].c_str(), subF, kText);
				}
				if (marked) {
					// a frame and a round badge with a check mark (drawn: the text font has no check glyph)
					Frame(c, it.x, iy, it.w, it.h, std::max(2, int(f * 0.14f)), kStripe[3]);
					const int d = int(f * 1.4f), bx = it.x + it.w - d - int(f * 0.3f), by = iy + int(f * 0.3f);
					RoundRect(c, bx, by, d, d, d / 2, kStripe[3], kStripe[3]);
					const int   t = std::max(2, int(f * 0.13f));
					const float pts[3][2] = { { 0.27f, 0.52f }, { 0.43f, 0.68f }, { 0.74f, 0.35f } };
					for (int s = 0; s < 2; ++s) {
						const float x0 = bx + pts[s][0] * d, y0 = by + pts[s][1] * d, x1 = bx + pts[s + 1][0] * d, y1 = by + pts[s + 1][1] * d;
						const int   steps = int(std::max(std::abs(x1 - x0), std::abs(y1 - y0))) + 1;
						for (int k = 0; k <= steps; ++k) {
							const float u = float(k) / float(steps);
							Rect(c, int(x0 + (x1 - x0) * u) - t / 2, int(y0 + (y1 - y0) * u) - t / 2, t, t, kText);
						}
					}
				}
				if (it.link >= 0 && a_sel == it.link) {
					Frame(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), std::max(3, int(f * 0.2f)), kSelText);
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
					const float       t = float(x - gx) / float(gw - 1) * float(v.size() - 1);
					const std::size_t i0 = std::min(v.size() - 2, std::size_t(t));
					const float       yv = py(v[i0] + (v[i0 + 1] - v[i0]) * (t - float(i0)));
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
					Text(c, pad + inner, ty, l.c_str(), noteF * b.scale, kDim);
					ty += int(noteF * b.scale * 1.4f);
				}
				break;
			}
			case Web::Kind::kImage: {
				if (it.image && !it.image->px.empty()) {
					const auto& im = *it.image;
					const float s = it.series > 0.0f ? it.series : 1.0f;
					const int   dw = std::max(1, int(float(im.w) * s)), dh = std::max(1, int(float(im.h) * s));
					const int   ox = pad + inner + (avail - dw) / 2;
					for (int yy = 0; yy < dh; ++yy) {
						const int sy = std::min(im.h - 1, int(float(yy) / s));
						for (int xx = 0; xx < dw; ++xx) {
							const int   sx = std::min(im.w - 1, int(float(xx) / s));
							const auto* p = &im.px[(std::size_t(sy) * im.w + sx) * 4];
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
		if (maxScroll > 0) ScrollBar(c, top, L.viewH, cy, a_scroll);
	}

	bool BlockWheel(const BlockLayout& a_layout, const std::string& a_key, int a_notches, int& a_scroll)
	{
		if (!a_layout.Laid(a_key)) return false;
		const int view = a_layout.viewH;
		const int maxScroll = std::max(0, a_layout.contentH - view);
		const int step = std::max(1, view / 10);
		a_scroll = std::clamp(a_scroll - a_notches * step, 0, maxScroll);
		return true;  // taken even at the ends: on a page the wheel never turns into arrow keys
	}

	bool BlockNav(const BlockLayout& a_layout, const std::string& a_key, OS::Key a_dir, int& a_sel, int& a_scroll)
	{
		const bool  laid = a_layout.Laid(a_key);
		const auto& links = a_layout.links;
		const int   nl = laid ? int(links.size()) : 0;
		const int   view = a_layout.viewH;
		const int   step = std::max(1, view * 2 / 5);
		const int   maxScroll = laid ? std::max(0, a_layout.contentH - view) : 0;
		auto        show = [&](const BlockLink& l) {
            if (l.y < a_scroll) a_scroll = std::max(0, l.y);
            if (l.y + l.h > a_scroll + view) a_scroll = std::min(maxScroll, l.y + l.h - view);
		};
		// in a grid of tiles: the nearest tile straight above / below in the same column; past the grid's edge the
		// link before / after the grid
		if (a_sel >= 0 && a_sel < nl && links[std::size_t(a_sel)].x >= 0) {
			const auto& cur = links[std::size_t(a_sel)];
			int         first = a_sel, last = a_sel;
			while (first > 0 && links[std::size_t(first - 1)].x >= 0) --first;
			while (last + 1 < nl && links[std::size_t(last + 1)].x >= 0) ++last;
			const bool down = a_dir == OS::Key::kDown;
			int        best = -1;
			for (int i = first; i <= last; ++i) {
				const auto& t = links[std::size_t(i)];
				if (t.x != cur.x || (down ? t.y <= cur.y : t.y >= cur.y)) continue;
				if (best < 0 || std::abs(t.y - cur.y) < std::abs(links[std::size_t(best)].y - cur.y)) best = i;
			}
			if (best >= 0) {
				a_sel = best;
				show(links[std::size_t(best)]);
				return true;
			}
			if (down && last + 1 >= nl) {  // the grid ends the page: scroll to the end
				if (a_scroll >= maxScroll) return false;
				a_scroll = maxScroll;
				return true;
			}
			a_sel = down ? last : first;  // the plain steps below go on from the grid's edge
			if (!down && first == 0) {
				a_sel = -1;
				a_scroll = 0;
				return true;
			}
		}
		if (a_dir == OS::Key::kDown) {
			int next = a_sel + 1;
			if (a_sel < 0) {
				next = 0;
				while (next < nl && links[std::size_t(next)].y < a_scroll) ++next;
			}
			if (next < nl && links[std::size_t(next)].y < a_scroll + view + view / 2) {
				a_sel = next;
				const auto& l = links[std::size_t(next)];
				if (l.y + l.h > a_scroll + view) a_scroll = std::min(maxScroll, l.y + l.h - view);
				if (l.y < a_scroll) a_scroll = l.y;
			} else {
				if (a_scroll >= maxScroll) return false;
				a_scroll = std::min(maxScroll, a_scroll + step);
				if (a_sel >= 0 && a_sel < nl && links[std::size_t(a_sel)].y < a_scroll) a_sel = -1;
			}
			return true;
		}
		int prev = a_sel - 1;
		if (a_sel < 0) {
			prev = nl - 1;
			while (prev >= 0 && links[std::size_t(prev)].y + links[std::size_t(prev)].h > a_scroll + view) --prev;
		}
		if (a_sel >= 0 && prev >= 0 && prev < nl && links[std::size_t(prev)].x >= 0) {  // into a grid from below: its lowest tile
			int i = prev;
			while (i > 0 && links[std::size_t(i - 1)].x >= 0) {
				--i;
				const auto& t = links[std::size_t(i)];
				const auto& p = links[std::size_t(prev)];
				if (t.y + t.h > p.y + p.h || (t.y + t.h == p.y + p.h && t.x < p.x)) prev = i;
			}
		}
		if (prev >= 0 && prev < nl && links[std::size_t(prev)].y + links[std::size_t(prev)].h > a_scroll - view / 2) {
			a_sel = prev;
			const auto& l = links[std::size_t(prev)];
			if (l.y < a_scroll) a_scroll = std::max(0, l.y);
			if (l.y + l.h > a_scroll + view) a_scroll = std::min(maxScroll, l.y + l.h - view);
		} else if (a_scroll > 0) {
			a_scroll = std::max(0, a_scroll - step);
			if (a_sel >= 0 && a_sel < nl && links[std::size_t(a_sel)].y + links[std::size_t(a_sel)].h > a_scroll + view) a_sel = -1;
		} else if (a_sel >= 0) {
			a_sel = -1;
		} else {
			return false;
		}
		return true;
	}

	bool TileStep(const BlockLayout& a_layout, const std::string& a_key, int& a_sel, int& a_scroll, bool a_right)
	{
		const BlockLink* l = a_layout.Link(a_key, a_sel);
		if (!l || l->x < 0) return false;
		const auto& links = a_layout.links;
		const int   nl = int(links.size());
		int         first = a_sel, last = a_sel;
		while (first > 0 && links[std::size_t(first - 1)].x >= 0) --first;
		while (last + 1 < nl && links[std::size_t(last + 1)].x >= 0) ++last;
		const auto& cur = *l;
		auto        centre = [](const BlockLink& a) { return a.y + a.h / 2; };
		int         nextX = -1;
		for (int i = first; i <= last; ++i) {
			const int x = links[std::size_t(i)].x;
			if (a_right ? x > cur.x && (nextX < 0 || x < nextX) : x < cur.x && (nextX < 0 || x > nextX)) nextX = x;
		}
		int best = -1;
		for (int i = first; nextX >= 0 && i <= last; ++i) {
			const auto& t = links[std::size_t(i)];
			if (t.x != nextX) continue;
			if (best < 0 || std::abs(centre(t) - centre(cur)) < std::abs(centre(links[std::size_t(best)]) - centre(cur))) best = i;
		}
		if (best < 0) best = std::clamp(a_sel + (a_right ? 1 : -1), first, last);  // past the outer column: the next in order
		if (best == a_sel) return false;
		a_sel = best;
		const auto& t = links[std::size_t(best)];
		const int   maxScroll = std::max(0, a_layout.contentH - a_layout.viewH);
		if (t.y < a_scroll) a_scroll = std::max(0, t.y);
		if (t.y + t.h > a_scroll + a_layout.viewH) a_scroll = std::min(maxScroll, t.y + t.h - a_layout.viewH);
		return true;
	}

	bool SliderStep(const BlockLayout& a_layout, const std::string& a_key, int a_sel, bool a_right)
	{
		const BlockLink* l = a_layout.Link(a_key, a_sel);
		if (!l || !l->slider) return false;
		const auto now = std::chrono::steady_clock::now();
		g_sliderStreak = now - g_sliderLast < std::chrono::milliseconds(250) ? g_sliderStreak + 1 : 0;
		g_sliderLast = now;
		// held down: steps grow (1, then a fiftieth, then a tenth of the range)
		const int range = l->hi - l->lo;
		const int step = g_sliderStreak < 8 ? 1 : g_sliderStreak < 24 ? std::max(1, range / 50) : std::max(1, range / 10);
		const int next = std::clamp(l->value + (a_right ? step : -step), l->lo, l->hi);
		if (next == l->value) return false;
		g_sliders[a_key + "#" + std::to_string(a_sel)] = next;
		if (g_sliders.size() > 200) g_sliders.erase(g_sliders.begin());
		return true;
	}

	void ForgetSlider(const std::string& a_key, int a_index) { g_sliders.erase(a_key + "#" + std::to_string(a_index)); }

	void PutImage(const std::string& a_key, std::vector<std::uint8_t> a_rgba, int a_w, int a_h)
	{
		if (a_rgba.empty() || a_w <= 0 || a_h <= 0 || a_rgba.size() < std::size_t(a_w) * std::size_t(a_h) * 4) {
			g_memImages.erase(a_key);
		} else {
			g_memImages.insert_or_assign(a_key, Picture{ std::move(a_rgba), a_w, a_h });
		}
		OS::Invalidate();
	}

	bool PathAllowed(const std::string& a_path, bool a_absolute)
	{
		if (a_path.empty() || a_path.find('\0') != std::string::npos) return false;
		auto slash = [](char ch) { return ch == '\\' || ch == '/'; };
		if (slash(a_path[0])) return false;  // \\server, //server, \\?\, \\.\ and root-relative "\x"
		const auto colon = a_path.find(':');
		if (colon != std::string::npos) {
			// only "C:\..." (a local drive), and only where absolute paths are allowed
			const bool drive = colon == 1 && std::isalpha(static_cast<unsigned char>(a_path[0])) && a_path.size() > 2 && slash(a_path[2]);
			if (!a_absolute || !drive || a_path.find(':', 2) != std::string::npos) return false;
		}
		if (!a_absolute) {
			// no ".." part ("..", "a\..\..", "a/../b")
			std::size_t start = 0;
			while (start <= a_path.size()) {
				std::size_t end = start;
				while (end < a_path.size() && !slash(a_path[end])) ++end;
				std::string_view part(a_path.data() + start, end - start);
				while (!part.empty() && (part.back() == ' ' || part.back() == '.') && part != ".." && part != ".") part.remove_suffix(1);  // Windows drops trailing dots / spaces: ".. " is ".."
				if (part == "..") return false;
				start = end + 1;
			}
		}
		return true;
	}

	void DropImages(const std::string& a_prefix)
	{
		std::erase_if(g_memImages, [&](const auto& a_kv) { return a_kv.first.rfind(a_prefix, 0) == 0; });
	}
}
