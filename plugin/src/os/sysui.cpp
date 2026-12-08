#include "os/sysui.h"

#include "lang.h"
#include "os/app.h"
#include "os/kit.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	// ---- on-screen keyboard ----
	struct KbdKey
	{
		const char* label;  // shown ("" = the value)
		char        value;  // typed character; '\b' delete, ' ' space, '\n' done
		int         span;   // width in key units (10 per row)
	};
	const std::vector<std::vector<KbdKey>>& Rows()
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

	int UnitOf(const std::vector<KbdKey>& a_row, int a_key)
	{
		int u = 0;
		for (int i = 0; i < a_key && i < int(a_row.size()); ++i) u += a_row[std::size_t(i)].span;
		return u;
	}

	int KeyAt(const std::vector<KbdKey>& a_row, int a_unit)
	{
		int u = 0;
		for (int i = 0; i < int(a_row.size()); ++i) {
			u += a_row[std::size_t(i)].span;
			if (a_unit < u) return i;
		}
		return int(a_row.size()) - 1;
	}

	struct Keyboard
	{
		bool              open = false;
		std::string       text;
		int               row = 1, col = 0;
		OS::KeyboardSetup setup;
	};
	Keyboard   g_kbd;
	OS::Dialog g_dialog;
	bool       g_dialogOpen = false;
	int        g_dialogSel = 0;

	bool KeyboardKey(OS::Key a_key)
	{
		const auto& rows = Rows();
		auto&       k = g_kbd;
		switch (a_key) {
		case OS::Key::kLeft: k.col = (k.col + int(rows[std::size_t(k.row)].size()) - 1) % int(rows[std::size_t(k.row)].size()); return true;
		case OS::Key::kRight: k.col = (k.col + 1) % int(rows[std::size_t(k.row)].size()); return true;
		case OS::Key::kUp:
		case OS::Key::kDown: {
			const int unit = UnitOf(rows[std::size_t(k.row)], k.col);
			k.row = (k.row + (a_key == OS::Key::kDown ? 1 : int(rows.size()) - 1)) % int(rows.size());
			k.col = KeyAt(rows[std::size_t(k.row)], unit);
			return true;
		}
		case OS::Key::kEnter: {
			const char v = rows[std::size_t(k.row)][std::size_t(k.col)].value;
			if (v == '\b') {
				if (!k.text.empty()) k.text.pop_back();
			} else if (v == '\n') {
				std::string q = k.text;
				while (!q.empty() && q.back() == ' ') q.pop_back();
				while (!q.empty() && q.front() == ' ') q.erase(0, 1);
				if (q.empty() && !k.setup.allowEmpty) return false;
				auto done = std::move(k.setup.done);
				k = {};  // closed before the call: it may open the keyboard again
				if (done) done(q);
			} else if (k.text.size() < k.setup.maxLen && !(v == ' ' && (k.text.empty() || k.text.back() == ' '))) {
				k.text += v;
			}
			return true;
		}
		case OS::Key::kBack:
			if (!k.text.empty()) {
				k.text.pop_back();
			} else {
				auto cancel = std::move(k.setup.cancel);
				k = {};
				if (cancel) cancel();
			}
			return true;
		default: return false;
		}
	}

	bool DialogKey(OS::Key a_key)
	{
		switch (a_key) {
		case OS::Key::kLeft:
		case OS::Key::kRight:
		case OS::Key::kUp:
		case OS::Key::kDown:
			if (!g_dialog.buttons[1].empty()) g_dialogSel = 1 - g_dialogSel;
			return true;
		case OS::Key::kEnter:
		case OS::Key::kBack: {
			auto done = std::move(g_dialog.done);
			g_dialogOpen = false;  // closed before the call: it may open another dialog
			if (done) done(a_key == OS::Key::kBack ? -1 : g_dialogSel);
			return true;
		}
		default: return false;
		}
	}

	void DrawKeyboard(Canvas& c)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const auto& rows = Rows();
		const float f = std::max(12.0f, H * 0.036f);
		const int   keyH = int(H * 0.068f), gap = std::max(3, int(H * 0.008f));
		const int   fieldH = int(f * 2.0f);
		const int   promptH = int(H * 0.08f);
		const int   kbH = fieldH + gap * 3 + int(rows.size()) * (keyH + gap);
		const int   top = c.h - promptH - int(H * 0.015f) - kbH - gap;
		Rect(c, 0, top - gap, c.w, c.h - top + gap, kBgBottom, 0.97f);
		Rect(c, 0, top - gap, c.w, 1, kLine);
		// the text field
		const int fx = pad, fw = c.w - 2 * pad;
		Rect(c, fx, top, fw, fieldH, kPanel);
		Frame(c, fx, top, fw, fieldH, 1, kGold);
		const std::string shown = g_kbd.text.empty() ? std::string(Tr(g_kbd.setup.hint.c_str())) : g_kbd.text;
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
				Hit(kHitSysUi + r * 64 + k, { kx, ky, kw, keyH });
				Rect(c, kx, ky, kw, keyH, on ? kSelBg : kPanel, on ? 1.0f : 0.95f);
				if (!on) Frame(c, kx, ky, kw, keyH, 1, kLine, 0.6f);
				char        one[2] = { key.value, 0 };
				const char* label = key.value == '\n' ? Tr(g_kbd.setup.enter.c_str()) : *key.label ? Tr(key.label) : one;
				float       lf = *key.label ? kf * 0.8f : kf;
				while (lf > 7.0f && TextWidth(label, lf) > kw - 6) lf *= 0.9f;
				TextCentered(c, kx + kw / 2, ky + (keyH - int(lf * 1.25f)) / 2, label, lf, on ? kSelText : key.value == '\n' ? kGold : kText);
				kx += kw + gap;
			}
			ky += keyH + gap;
		}
		Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("输入") }, { Tr("退格"), Tr("删除") } });
	}

	void DrawDialog(Canvas& c)
	{
		const auto& d = g_dialog;
		const float H = float(c.h);
		const int   pad = Pad(c);
		Rect(c, 0, 0, c.w, c.h, { 0, 0, 0 }, 0.6f);
		const float f = std::max(14.0f, H * 0.045f);
		const int   cw = c.w - 4 * pad;
		const auto  title = Wrap(d.title, f * 1.1f, cw - 2 * pad);
		const auto  text = Wrap(d.text, f * 0.8f, cw - 2 * pad);
		const int   ch = int(f * 2.2f) + int(title.size()) * int(f * 1.5f) + int(text.size()) * int(f * 1.15f) + int(f * 3.2f);
		const int   cx = 2 * pad, cy = (c.h - ch) / 2;
		Rect(c, 0, c.h - int(H * 0.1f), c.w, int(H * 0.1f), kBgBottom);  // under the dialog's own prompts
		RoundRect(c, cx, cy, cw, ch, int(f * 0.4f), kPanel, kBgBottom);
		Frame(c, cx, cy, cw, ch, 2, kGold);
		Rect(c, cx, cy, cw, int(f * 0.25f), kGold);
		int y = cy + int(f * 0.8f);
		Text(c, cx + pad, y, d.badge.c_str(), f * 0.65f, kGold);
		Text(c, cx + cw - pad - TextWidth("×", f), y - int(f * 0.2f), "×", f, kDim);
		y += int(f * 1.3f);
		for (const auto& l : title) {
			Text(c, cx + pad, y, l.c_str(), f * 1.1f, kText);
			y += int(f * 1.5f);
		}
		for (const auto& l : text) {
			Text(c, cx + pad, y, l.c_str(), f * 0.8f, kDim);
			y += int(f * 1.15f);
		}
		y += int(f * 0.6f);
		// one button when the second has no label
		const int n = d.buttons[1].empty() ? 1 : 2;
		const int bw = n == 1 ? cw - 2 * pad : (cw - 3 * pad) / 2, bh = int(f * 1.6f);
		for (int i = 0; i < n; ++i) {
			const int  bx = cx + pad + i * (bw + pad);
			const bool on = g_dialogSel == i;
			Hit(kHitSysUi + 0x10000 + i, { bx, y, bw, bh });
			if (on) Rect(c, bx, y, bw, bh, kSelBg);
			else Frame(c, bx, y, bw, bh, 1, kLine);
			TextCentered(c, bx + bw / 2, y + (bh - int(f * 0.9f)) / 2, d.buttons[i].c_str(), f * 0.75f, on ? kSelText : kText);
		}
		Prompts(c, { { "←→", Tr("选择") }, { "Enter", Tr("确定") }, { Tr("退格"), Tr("关闭") } });
	}
}

namespace OS
{
	void OpenKeyboard(const char* a_hint, std::function<void(const std::string&)> a_done)
	{
		KeyboardSetup s;
		s.hint = a_hint ? a_hint : "";
		s.done = std::move(a_done);
		OpenKeyboard(std::move(s));
	}

	void OpenKeyboard(KeyboardSetup a_setup)
	{
		g_dialogOpen = false;
		g_kbd = {};
		g_kbd.open = true;
		g_kbd.text = a_setup.text.substr(0, a_setup.maxLen);
		g_kbd.setup = std::move(a_setup);
		Invalidate();
	}

	void OpenDialog(Dialog a_dialog)
	{
		g_kbd = {};
		g_dialog = std::move(a_dialog);
		g_dialogOpen = true;
		g_dialogSel = 0;
		Invalidate();
	}
}

namespace SysUi
{
	bool Open() { return g_kbd.open || g_dialogOpen; }

	bool Key(OS::Key a_key)
	{
		if (g_kbd.open) return KeyboardKey(a_key);
		if (g_dialogOpen) return DialogKey(a_key);
		return false;
	}

	void Draw(Canvas& c)
	{
		if (g_kbd.open) DrawKeyboard(c);
		else if (g_dialogOpen) DrawDialog(c);
	}

	bool Point(int a_id)
	{
		const int n = a_id - kHitSysUi;
		if (g_kbd.open && n >= 0 && n < 0x10000) {
			const auto& rows = Rows();
			const int   r = n / 64, k = n % 64;
			if (r >= int(rows.size()) || k >= int(rows[std::size_t(r)].size())) return false;
			g_kbd.row = r, g_kbd.col = k;
			return true;
		}
		if (g_dialogOpen && (n == 0x10000 || (n == 0x10001 && !g_dialog.buttons[1].empty()))) {
			g_dialogSel = n - 0x10000;
			return true;
		}
		return false;
	}

	void Close()
	{
		g_kbd = {};
		g_dialogOpen = false;
		g_dialog.done = nullptr;
	}
}
