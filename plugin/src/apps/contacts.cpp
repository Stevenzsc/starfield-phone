// Contacts app: the crew of the home ship (where they are, alive or not). Enter calls them: named crew and companions
// talk on the phone (call.h; the game side handles "call:<form ID>"), and a call can bring one to the player
// ("summon:<form ID>", answered with Ui::SetCallResult). A companion who waits to talk in person calls the player
// (Ui::ShowIncoming). The first row opens the dial pad: four digits bring up the letters that belong to them, and the
// number can be called (dial.h; "dial:<key>"); "recent" lists the numbers that were reached. Each contact can have a photo from the Gallery as their avatar
// (Data\SFSE\Plugins\PhoneTest\avatars.tsv: form ID -> picture path); without one the four companions show the
// game's own portrait.

#include "apps/apps.h"
#include "call.h"
#include "dial.h"
#include "gallery.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/images.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/svc/settings.h"
#include "ui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kList = 0,
		kCall,
		kPick,  // choose the avatar photo
		kPad,
		kRecent,
	};

	// the pad's keys, three in a row
	constexpr int kPadKeys = 12, kPadCols = 3, kPadRecent = 9, kPadZero = 10, kPadDelete = 11;

	constexpr const char* kAvatarFile = "Data\\SFSE\\Plugins\\PhoneTest\\avatars.tsv";
	constexpr int         kPickCols = 3;

	std::string Utf8(const std::wstring& a_w)
	{
		const auto u8 = std::filesystem::path(a_w).u8string();
		return { u8.begin(), u8.end() };
	}

	std::wstring Wide(const std::string& a_u8) { return std::filesystem::path(std::u8string(a_u8.begin(), a_u8.end())).wstring(); }

	// avatars by contact form ID (OS lock): read once, written on every change (a few lines)
	class Avatars
	{
	public:
		const std::wstring* Find(std::uint32_t a_id) const
		{
			Load();
			const auto it = m_map.find(a_id);
			return it != m_map.end() ? &it->second : nullptr;
		}

		void Set(std::uint32_t a_id, std::wstring a_path)
		{
			Load();
			if (a_path.empty()) m_map.erase(a_id);
			else m_map[a_id] = std::move(a_path);
			std::ofstream out(kAvatarFile, std::ios::binary | std::ios::trunc);
			for (const auto& [id, path] : m_map) {
				char key[16];
				std::snprintf(key, sizeof(key), "%08X\t", id);
				out << key << Utf8(path) << '\n';
			}
			if (!out) OS::Log("contacts: could not write %s", kAvatarFile);
		}

	private:
		mutable std::map<std::uint32_t, std::wstring> m_map;
		mutable bool                                  m_loaded = false;

	public:
		// read the file (game thread, OnOpen); later calls do nothing
		void Load() const
		{
			if (m_loaded) return;
			m_loaded = true;
			std::ifstream in(kAvatarFile, std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				const auto tab = line.find('\t');
				if (tab == std::string::npos || tab + 1 >= line.size()) continue;
				m_map[std::uint32_t(std::strtoul(line.substr(0, tab).c_str(), nullptr, 16))] = Wide(line.substr(tab + 1));
			}
		}
	};

	// the game's portrait of a companion (os/images.h), nullptr for anyone else
	const std::wstring* Portrait(std::uint32_t a_npc)
	{
		static const std::map<std::uint32_t, std::wstring> kPortraits{ { 0x5983, L"game:sarahmorgan" }, { 0x5999, L"game:samcoe" },
			{ 0x59A7, L"game:andreja" }, { 0x5787, L"game:barrett" } };
		const auto it = kPortraits.find(a_npc);
		return it != kPortraits.end() ? &it->second : nullptr;
	}

	// a contact's avatar: the photo (decoded at about twice the drawn size) or the first letter of the name on a disc
	void Avatar(Canvas& c, float a_cx, float a_cy, float a_r, const std::wstring* a_photo, const std::string& a_name, Rgb a_bg)
	{
		if (a_photo) {
			const int px = int(a_r * 4);
			if (const auto img = Images::Get(*a_photo, px, px); img && !img->px.empty()) {
				CoverDisc(c, a_cx, a_cy, a_r, img->px.data(), img->w, img->h);
				return;
			}
		}
		Disc(c, a_cx, a_cy, a_r, a_bg);
		const auto ini = FirstChar(a_name);
		TextCentered(c, int(a_cx), int(a_cy - a_r * 0.64f), ini.c_str(), a_r * 1.1f, kText);
	}

	class Contacts final : public OS::App
	{
	public:
		Contacts() : App({ "contacts", "联系人", "人", 0xE716, 0.10f }) {}  // People icon

		void OnOpen() override
		{
			m_loaded = false;  // "loading" until the game side feeds the list
			m_sel = 1;         // the first person; row 0 is the dial pad
			m_first = 0;
			m_avatars.Load();  // here, not on the render thread
			if (m_incoming) {
				m_incoming = false;
				Push(kCall);
			} else if (m_openPad) {
				m_openPad = false;
				HangUp();
				Push(kPad);
			} else {
				HangUp();
			}
		}

		void OnClose() override { HangUp(); }

		// an avatar or a photo finished decoding, or the call goes on
		unsigned Seq() const override { return Images::Seq() + Call::Seq(); }

		void Options(std::vector<std::pair<std::string, std::string>>& a_rows) const override
		{
			const auto& v = Svc::Settings::Get();
			a_rows.emplace_back(Tr("通话音量"), std::to_string(v.callVolume) + "%");
			a_rows.emplace_back(Tr("同伴来电"), v.callIn ? Tr("开") : Tr("关"));
		}

		void ChangeOption(int a_row, int a_dir) override
		{
			auto v = Svc::Settings::Get();
			if (a_row == 0) v.callVolume = std::clamp(v.callVolume + 10 * a_dir, 0, 100);
			else if (a_row == 1) v.callIn = !v.callIn;
			else return;
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			OS::Invalidate();
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			if (Screen() == kList) a_topics.emplace_back("contacts");
			if (Screen() == kList || Screen() == kPad || Screen() == kRecent) a_topics.emplace_back("dialpad");
		}

		bool OnPoint(int a_id) override
		{
			if (Screen() == kCall && a_id >= 0 && a_id < int(CallRows().size())) {
				m_callSel = a_id;
				return true;
			}
			if (Screen() == kPad && a_id >= 0 && a_id < kPadKeys + int(Matches().size())) {
				m_padSel = a_id;
				return true;
			}
			if (Screen() == kRecent && a_id >= 0 && a_id < int(Recent().size())) {
				m_recentSel = a_id;
				return true;
			}
			if (Screen() != kList || a_id < 0 || a_id > int(m_list.size())) return false;
			m_sel = a_id;
			return true;
		}

		bool OnKey(OS::Key a_key) override
		{
			switch (Screen()) {
			case kCall: return CallKey(a_key);
			case kPick: return PickKey(a_key);
			case kPad: return PadKey(a_key);
			case kRecent: return RecentKey(a_key);
			default: return ListKey(a_key);
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			switch (Screen()) {
			case kCall: DrawCall(c, a_y); break;
			case kPick: DrawPick(c, a_y); break;
			case kPad: DrawPad(c, a_y); break;
			case kRecent: DrawRecent(c, a_y); break;
			default: DrawList(c, a_y); break;
			}
		}

		void Set(std::vector<Ui::Contact> a_list)
		{
			m_list = std::move(a_list);
			m_loaded = true;
			m_sel = std::clamp(m_sel, 0, int(m_list.size()));
		}

		void SetDial(std::vector<Ui::DialState> a_list) { m_dial = std::move(a_list); }

		// from a link: the pad with a number typed
		bool OpenPad(const std::string& a_key)
		{
			const auto* e = Dial::Find(a_key);
			if (!e && !a_key.empty()) return false;
			m_digits = e ? e->digits : "";
			m_padSel = 4;
			const auto found = Matches();
			for (int i = 0; i < int(found.size()); ++i) {
				if (found[std::size_t(i)] == e) m_padSel = kPadKeys + i;
			}
			if (OS::Shown() == this) {  // open already: Launch would not come through OnOpen
				HangUp();
				ResetNav();
				Push(kPad);
			} else {
				m_openPad = true;
			}
			OS::Launch(*this);
			OS::Invalidate();
			return true;
		}

		std::wstring PhotoOf(const Ui::Contact& a_c) const
		{
			const auto* p = Photo(a_c);
			return p ? *p : std::wstring{};
		}

		void SetResult(std::string a_text) { m_result = std::move(a_text); }

		// their call rings: this app opens on it
		void Incoming(const Ui::Contact& a_who)
		{
			m_callee = a_who;
			m_dialKey = a_who.dial;
			m_result.clear();
			m_callSel = 0;
			if (OS::Shown() == this) return;
			m_incoming = true;
			OS::Launch(*this);
		}

	private:
		std::vector<Ui::Contact>  m_list;
		bool                      m_loaded = false;
		int                       m_sel = 0;
		int                       m_first = 0;  // top row of the list in view
		Ui::Contact               m_callee;  // on the call and pick screens
		std::string               m_dialKey;  // the callee is this number of the dial pad ("" = one of the crew)
		std::string               m_digits;   // pad: typed, at most four
		int                       m_padSel = 4;  // pad: a key, or kPadKeys + a number found
		int                       m_recentSel = 0, m_recentFirst = 0;
		bool                      m_openPad = false;  // OnOpen goes to the pad
		std::vector<Ui::DialState> m_dial;
		std::string               m_result;  // Tr("“收到，马上到。”") etc.
		bool                      m_incoming = false;  // OnOpen goes to the call screen
		int                       m_callSel = 0;       // call screen: selected row
		int                       m_callTop = 0;       // first row shown
		int                       m_menu = 0;          // Call::View::menu m_callSel belongs to
		Call::Phase               m_phase = Call::Phase::kNone;  // as last seen
		std::chrono::steady_clock::time_point m_quietUntil{};    // rows that came by themselves: no Enter until then
		Avatars                   m_avatars;
		std::vector<std::wstring> m_photos;      // pick screen: display paths, newest first
		int                       m_pick = 0;    // selected tile (0 = "no photo" when the contact has one)
		int                       m_pickTop = 0;  // first row shown

		bool ListKey(OS::Key a_key)
		{
			const int n = int(m_list.size()) + 1;  // the dial pad, then the crew
			const int sel = std::clamp(m_sel, 0, n - 1);
			switch (a_key) {
			case OS::Key::kUp: m_sel = (sel + n - 1) % n; return true;
			case OS::Key::kDown: m_sel = (sel + 1) % n; return true;
			case OS::Key::kEnter:
				if (!sel) {
					m_digits.clear();
					m_padSel = 4;
					Push(kPad);
					return true;
				}
				m_callee = m_list[std::size_t(sel - 1)];
				m_dialKey.clear();
				m_result.clear();
				if (m_callee.talk && !m_callee.dead) StartCall();
				Push(kCall);
				return true;
			case OS::Key::kRight:  // choose their avatar
				if (!sel) return false;
				m_callee = m_list[std::size_t(sel - 1)];
				m_dialKey.clear();
				OpenPick();
				return true;
			default: return false;
			}
		}

		// ---- the dial pad ----
		std::vector<const Dial::Entry*> Matches() const { return m_digits.size() == 4 ? Dial::Match(m_digits) : std::vector<const Dial::Entry*>{}; }

		const Ui::DialState* StateOf(const Dial::Entry& a_e) const
		{
			const auto it = std::find_if(m_dial.begin(), m_dial.end(), [&](const Ui::DialState& s) { return s.key == a_e.key; });
			return it == m_dial.end() ? nullptr : &*it;
		}

		// the numbers that were reached, the ones with more to hear first
		std::vector<const Dial::Entry*> Recent() const
		{
			std::vector<const Dial::Entry*> out;
			for (const bool news : { true, false }) {
				for (const auto& e : Dial::Entries()) {
					if (const auto* s = StateOf(e); s && s->called && s->news == news) out.push_back(&e);
				}
			}
			return out;
		}

		// "Merc for hire · Jemison / Mars", or why they cannot be reached
		std::string About(const Dial::Entry& a_e) const
		{
			const auto* s = StateOf(a_e);
			if (s && s->far) return s->where;
			if (s && !s->reach && !s->where.empty()) return Tr("超出通话范围：") + s->where;
			return s && !s->where.empty() ? a_e.label.Get() + " · " + s->where : a_e.label.Get();
		}

		void CallNumber(const Dial::Entry& a_e)
		{
			m_callee = {};
			m_callee.name = a_e.name.Get();
			m_callee.where = a_e.Number() + " · " + a_e.label.Get();
			m_callee.formID = a_e.Id();
			m_callee.talk = true;
			m_dialKey = a_e.key;
			StartCall();
			Push(kCall);
		}

		void Press(int a_key)
		{
			if (a_key == kPadRecent) {
				m_recentSel = m_recentFirst = 0;
				Push(kRecent);
				return;
			}
			if (a_key == kPadDelete) {
				if (!m_digits.empty()) m_digits.pop_back();
				return;
			}
			if (m_digits.size() >= 4) m_digits.clear();  // a new number
			m_digits += a_key == kPadZero ? '0' : char('1' + a_key);
			if (!Matches().empty()) m_padSel = kPadKeys;  // the letters came up: Enter calls
		}

		bool PadKey(OS::Key a_key)
		{
			const auto found = Matches();
			const int  n = int(found.size());
			int        sel = std::clamp(m_padSel, 0, kPadKeys + n - 1);
			const int  col = sel % kPadCols;
			switch (a_key) {
			case OS::Key::kUp:
				if (sel == kPadKeys) sel = kPadZero;
				else if (sel > kPadKeys) --sel;
				else if (sel >= kPadCols) sel -= kPadCols;
				else sel = n ? kPadKeys + n - 1 : kPadKeys - kPadCols + col;
				break;
			case OS::Key::kDown:
				if (sel >= kPadKeys) sel = sel + 1 < kPadKeys + n ? sel + 1 : 1;
				else if (sel + kPadCols < kPadKeys) sel += kPadCols;
				else sel = n ? kPadKeys : col;
				break;
			case OS::Key::kLeft:
				if (sel >= kPadKeys) return true;
				sel += col ? -1 : kPadCols - 1;
				break;
			case OS::Key::kRight:
				if (sel >= kPadKeys) return true;
				sel += col < kPadCols - 1 ? 1 : 1 - kPadCols;
				break;
			case OS::Key::kEnter:
				m_padSel = sel;
				if (sel >= kPadKeys) CallNumber(*found[std::size_t(sel - kPadKeys)]);
				else Press(sel);
				return true;
			case OS::Key::kBack:
				if (m_digits.empty()) return false;
				if (sel >= kPadKeys) m_padSel = kPadZero;
				m_digits.pop_back();
				return true;
			default: return false;
			}
			m_padSel = sel;
			return true;
		}

		bool RecentKey(OS::Key a_key)
		{
			const auto list = Recent();
			const int  n = int(list.size());
			if (!n) return false;
			const int sel = std::clamp(m_recentSel, 0, n - 1);
			switch (a_key) {
			case OS::Key::kUp: m_recentSel = (sel + n - 1) % n; return true;
			case OS::Key::kDown: m_recentSel = (sel + 1) % n; return true;
			case OS::Key::kEnter: CallNumber(*list[std::size_t(sel)]); return true;
			default: return false;
			}
		}

		void DrawPad(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  found = Matches();
			const int   n = int(found.size());
			const int   sel = std::clamp(m_padSel, 0, kPadKeys + n - 1);
			const int   bottom = Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", sel >= kPadKeys ? Tr("呼叫") : Tr("输入") },
                                              { Tr("退格"), m_digits.empty() ? Tr("返回") : Tr("删除") } });
			int         y = Header(c, a_y, Tr("拨号盘"), "SSCOM");
			const float f = std::max(13.0f, H * 0.04f), sf = f * 0.8f, big = std::max(24.0f, H * 0.085f);

			// what is typed; the letters come up by themselves after the fourth digit
			std::string line;
			for (std::size_t i = 0; i < 4; ++i) line += i < m_digits.size() ? std::string(1, m_digits[i]) : std::string("·");
			if (n) {
				const auto& e = *found[std::size_t(sel >= kPadKeys ? sel - kPadKeys : 0)];
				line = e.Number();
			}
			float lf = big;
			while (lf > 14.0f && Fit(line, lf, c.w - 2 * pad) != line) lf *= 0.92f;
			TextCentered(c, c.w / 2, y + int((big - lf) * 0.6f), line.c_str(), lf, n ? kGold : kText);
			y += int(big * 1.35f);
			const bool unknown = m_digits.size() == 4 && !n;
			TextCentered(c, c.w / 2, y, Fit(unknown ? Tr("没有这个号码") : n ? "" : Tr("输入四位数字，字母会自动出现"), sf, c.w - 2 * pad).c_str(), sf, unknown ? kWarn : kDim);
			y += n ? int(H * 0.005f) : int(sf * 1.6f);

			// the numbers found stand under the keys
			const int rowH = int(f * 1.3f + sf * 1.35f + H * 0.018f), gap = std::max(3, int(H * 0.008f));
			const int rowsY = bottom - gap - n * (rowH + gap);
			for (int i = 0; i < n; ++i) {
				const auto& e = *found[std::size_t(i)];
				const int   ry = rowsY + i * (rowH + gap);
				const bool  on = sel == kPadKeys + i;
				Hit(kPadKeys + i, { pad, ry, c.w - 2 * pad, rowH });
				Rect(c, pad, ry, c.w - 2 * pad, rowH, on ? kSelBg : kPanel, on ? 1.0f : 0.85f);
				const int in = int(W * 0.035f), room = c.w - 2 * pad - 2 * in;
				const auto title = (n > 1 ? e.Number() : e.name.Get()) + "  " + (n > 1 ? e.name.Get() : std::string{});
				Text(c, pad + in, ry + int(H * 0.007f), Fit(title, f, room).c_str(), f, on ? kSelText : kText);
				Text(c, pad + in, ry + int(H * 0.007f) + int(f * 1.3f), Fit(About(e), sf, room).c_str(), sf, on ? kSelText : kDim);
			}

			static constexpr const char* kKeys[] = { "1", "2", "3", "4", "5", "6", "7", "8", "9", "", "0", "" };
			static constexpr const char* kLetters[] = { "", "ABC", "DEF", "GHI", "JKL", "MNO", "PQRS", "TUV", "WXYZ", "", "", "" };
			const int                    rows = kPadKeys / kPadCols, bottomKeys = rowsY - gap;
			const int                    keyH = std::max(8, (bottomKeys - y - (rows - 1) * gap) / rows);
			const int                    keyW = (c.w - 2 * pad - (kPadCols - 1) * gap) / kPadCols;
			const float                  kf = std::min(keyH * 0.5f, H * 0.055f), tf = std::min(keyH * 0.24f, sf * 0.75f);
			for (int i = 0; i < kPadKeys; ++i) {
				const int  x = pad + (i % kPadCols) * (keyW + gap), ky = y + (i / kPadCols) * (keyH + gap);
				const bool on = i == sel;
				Hit(i, { x, ky, keyW, keyH });
				Rect(c, x, ky, keyW, keyH, on ? kSelBg : kPanel, on ? 1.0f : 0.85f);
				const Rgb fg = on ? kSelText : kText, dim = on ? kSelText : kDim;
				if (i == kPadRecent || i == kPadDelete) {
					const auto label = Fit(i == kPadRecent ? Tr("最近") : Tr("删除"), sf, keyW - 4);
					TextCentered(c, x + keyW / 2, ky + int(keyH / 2 - sf * 0.65f), label.c_str(), sf, i == kPadRecent && NewsCount() && !on ? kGold : dim);
					continue;
				}
				const bool letters = kLetters[i][0] != 0;
				TextCentered(c, x + keyW / 2, ky + int(keyH * 0.5f - kf * (letters ? 0.85f : 0.65f)), kKeys[i], kf, fg);
				if (letters) TextCentered(c, x + keyW / 2, ky + int(keyH * 0.5f + kf * 0.4f), kLetters[i], tf, dim);
			}
		}

		int NewsCount() const
		{
			return int(std::count_if(m_dial.begin(), m_dial.end(), [](const Ui::DialState& s) { return s.news; }));
		}

		void DrawRecent(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  list = Recent();
			const int   n = int(list.size());
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("呼叫") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("最近通话"));
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("还没有打过电话"), std::max(16.0f, H * 0.05f), kText);
				return;
			}
			const int limit = bottom - int(H * 0.01f), inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int sel = std::clamp(m_recentSel, 0, n - 1), visible = std::max(1, (limit - y) / rowH);
			m_recentFirst = std::clamp(std::clamp(m_recentFirst, sel - visible + 1, sel), 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - m_recentFirst) * rowH, c.w - 2 * pad, rowH - 4 });
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = m_recentFirst; i < n && y + rowH <= limit + 2; ++i, y += rowH) {
				const auto& e = *list[std::size_t(i)];
				const auto* s = StateOf(e);
				const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				Hit(i, { pad, y, c.w - 2 * pad, rowH - 4 });
				const int room = c.w - 2 * pad - 2 * inner;
				Text(c, pad + inner, y + int(H * 0.008f), Fit(e.name.Get() + "  " + e.Number(), f, room).c_str(), f, on ? kSelText : kText);
				const bool        news = s && s->news && s->reach;
				const std::string about = news ? Tr("有新进展") + std::string(" · ") + About(e) : About(e);
				Text(c, pad + inner, y + int(H * 0.008f) + int(f * 1.35f), Fit(about, sf, room).c_str(), sf, on ? Rgb{ 70, 76, 84 } : news ? kGold : kDim);
			}
		}

		const std::wstring* Photo(const Ui::Contact& a_c) const
		{
			const auto* own = m_avatars.Find(a_c.formID);
			return own ? own : Portrait(a_c.npc);
		}

		void Command(const char* a_what)
		{
			char cmd[24];
			std::snprintf(cmd, sizeof(cmd), "%s:%08X", a_what, m_callee.formID);
			OS::Send(cmd);
		}

		void StartCall()
		{
			m_result.clear();
			m_callSel = m_callTop = m_menu = 0;
			if (m_dialKey.empty()) Command("call");
			else OS::Send("dial:" + m_dialKey);
		}

		// the app leaves the screen or the player hangs up; a call still ringing for the player goes on ringing
		static void HangUp()
		{
			if (Call::Get().phase != Call::Phase::kIncoming) Call::Stop();
		}

		// the call of the contact on the call screen (nothing yet: the game side has not started it)
		Call::View View() const
		{
			auto v = Call::Get();
			return v.id == m_callee.formID ? v : Call::View{};
		}

		// the call screen's rows
		enum class Do
		{
			kSay,  // a menu option: Row::option
			kAnswer,
			kDecline,
			kSummon,
			kAgain,
		};
		struct Row
		{
			Do          act;
			std::string text;
			int         option = 0;
		};
		std::vector<Row> CallRows() const { return CallRows(View()); }
		std::vector<Row> CallRows(const Call::View& a_v) const
		{
			std::vector<Row> rows;
			if (m_callee.dead || !m_callee.formID) return rows;
			const bool crew = m_dialKey.empty();  // only they can come over
			if (!m_result.empty() || !m_callee.talk) {
				if (m_result.empty()) rows.push_back({ Do::kSummon, Tr("叫过来") });
				return rows;
			}
			switch (a_v.phase) {
			case Call::Phase::kIncoming:
				rows.push_back({ Do::kAnswer, Tr("接听") });
				rows.push_back({ Do::kDecline, Tr("拒接") });
				break;
			case Call::Phase::kMenu:
				for (int i = 0; i < int(a_v.options.size()); ++i) rows.push_back({ Do::kSay, a_v.options[std::size_t(i)], i });
				if (crew) rows.push_back({ Do::kSummon, Tr("叫过来") });
				break;
			case Call::Phase::kEnded:
				rows.push_back({ Do::kAgain, a_v.incoming ? Tr("回拨") : Tr("再次呼叫") });
				if (crew) rows.push_back({ Do::kSummon, Tr("叫过来") });
				break;
			default: break;
			}
			return rows;
		}

		// the call went on by itself: the selection starts at the top, and an Enter meant for the line before (skip it,
		// answer the phone) must not pick one of the new rows
		void Follow(const Call::View& a_v)
		{
			if (a_v.menu == m_menu && a_v.phase == m_phase) return;
			if (m_phase == Call::Phase::kTalking || m_phase == Call::Phase::kIncoming) {
				m_quietUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
			}
			m_menu = a_v.menu;
			m_phase = a_v.phase;
			m_callSel = m_callTop = 0;
		}

		bool CallKey(OS::Key a_key)
		{
			const auto view = View();
			const auto rows = CallRows(view);
			const int  n = int(rows.size());
			Follow(view);
			switch (a_key) {
			case OS::Key::kRight: OpenPick(); return true;
			case OS::Key::kBack: Call::Stop(); return false;  // the system leaves the screen
			case OS::Key::kUp:
				if (n) m_callSel = (std::clamp(m_callSel, 0, n - 1) + n - 1) % n;
				return n > 0;
			case OS::Key::kDown:
				if (n) m_callSel = (std::clamp(m_callSel, 0, n - 1) + 1) % n;
				return n > 0;
			case OS::Key::kEnter: break;
			default: return false;
			}
			if (!n) {
				if (view.phase != Call::Phase::kTalking) return false;
				Call::Skip();
				return true;
			}
			if (std::chrono::steady_clock::now() < m_quietUntil) return true;
			const auto& row = rows[std::size_t(std::clamp(m_callSel, 0, n - 1))];
			m_callSel = 0;
			switch (row.act) {
			case Do::kSay: Call::Choose(row.option); break;
			case Do::kAnswer: Call::Answer(); break;
			case Do::kDecline:
				Call::Stop();
				Pop();
				break;
			case Do::kSummon:
				Call::Stop();
				Command("summon");
				m_result = Tr("正在请求…");
				break;
			case Do::kAgain: StartCall(); break;
			}
			return true;
		}

		void OpenPick()
		{
			m_photos.clear();
			for (const auto& p : Gallery::List()) m_photos.push_back(p.display);
			m_pick = 0;
			m_pickTop = 0;
			Push(kPick);
		}

		// tiles of the pick screen: "no photo" first when the contact has one, then the photos
		bool HasNoneTile() const { return m_callee.formID && m_avatars.Find(m_callee.formID); }
		int  TileCount() const { return int(m_photos.size()) + (HasNoneTile() ? 1 : 0); }

		bool PickKey(OS::Key a_key)
		{
			const int n = TileCount();
			if (!n) return false;
			switch (a_key) {
			case OS::Key::kLeft: m_pick = std::max(0, m_pick - 1); return true;
			case OS::Key::kRight: m_pick = std::min(n - 1, m_pick + 1); return true;
			case OS::Key::kUp: m_pick = std::max(0, m_pick - kPickCols); return true;
			case OS::Key::kDown: m_pick = std::min(n - 1, m_pick + kPickCols); return true;
			case OS::Key::kEnter: {
				const bool none = HasNoneTile();
				m_avatars.Set(m_callee.formID, none && m_pick == 0 ? std::wstring{} : m_photos[std::size_t(m_pick - (none ? 1 : 0))]);
				Pop();
				return true;
			}
			default: return false;
			}
		}

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   crew = int(m_list.size()), n = crew + 1;  // row 0: the dial pad
			const int   bottom = std::clamp(m_sel, 0, n - 1) ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("呼叫") }, { "→", Tr("头像") }, { Tr("退格"), Tr("返回") } }) :
			                                                   Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			char        note[16] = "";
			if (crew) std::snprintf(note, sizeof(note), Tr("%d 人"), crew);
			int         y = Header(c, a_y, Tr("联系人"), crew ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			if (!m_loaded) {
				TextCentered(c, c.w / 2, y + rowH + int(H * 0.1f), Tr("读取中…"), f, kDim);
			} else if (!crew) {
				TextCentered(c, c.w / 2, y + rowH + int(H * 0.12f), Tr("没有船员"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + rowH + int(H * 0.12f) + int(H * 0.08f), Tr("家园飞船的船员和跟随你的同伴会出现在这里"), sf, kDim);
			}
			const int av = int(rowH * 0.7f);  // avatar size
			const int sel = std::clamp(m_sel, 0, n - 1);
			const int visible = std::max(1, (limit - y) / rowH);
			const int first = std::clamp(std::clamp(m_first, sel - visible + 1, sel), 0, std::max(0, n - visible));
			m_first = first;  // kept: a list scrolled by the wheel stays put when the cursor picks a row in it
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
			for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
				if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
				const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				Hit(i, { pad, y, c.w - 2 * pad, rowH - 4 });
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int ax = pad + inner, ay = y + (rowH - 4 - av) / 2;
				if (!i) {
					// three by three dots
					Disc(c, ax + av / 2.0f, ay + av / 2.0f, av / 2.0f, kStripe[1]);
					for (int d = 0; d < 9; ++d) Disc(c, ax + av * (0.3f + 0.2f * float(d % 3)), ay + av * (0.3f + 0.2f * float(d / 3)), av * 0.055f, kText);
					const int  tx = ax + av + inner, news = NewsCount();
					const auto sub = news ? Tr("有新进展：") + std::to_string(news) : std::string(Tr("拨打你见过的号码"));
					Text(c, tx, y + int(H * 0.008f), Fit(Tr("拨号盘"), f, c.w - pad - inner - tx).c_str(), f, fg);
					Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, news && !on ? kGold : dim);
					y += rowH;
					continue;
				}
				const auto& ct = m_list[std::size_t(i - 1)];
				Avatar(c, ax + av / 2.0f, ay + av / 2.0f, av / 2.0f, Photo(ct), ct.name,
					ct.dead ? kDim : (ct.distance >= 0 ? kStripe[3] : kPanel));
				const int tx = ax + av + inner;
				Text(c, tx, y + int(H * 0.008f), Fit(ct.name, f, c.w - pad - inner - tx).c_str(), f, fg);
				const std::string where = ct.dead ? Tr("已阵亡") : ct.wants ? Tr("想和你当面谈谈") : ct.talk && !ct.reach && !ct.far ? Tr("超出通话范围：") + ct.where : ct.where;
				Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(where, sf, c.w - pad - inner - tx).c_str(), sf,
					ct.wants && !ct.dead && !on ? kGold : ct.distance >= 0 && !on ? kStripe[3] : dim);
				y += rowH;
			}
		}

		// the call: portrait with a ring that moves with the voice, name, what is said, and the choices along the bottom
		void DrawCall(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const auto& ct = m_callee;
			const int   pad = Pad(c);
			const auto  view = View();
			const auto  rows = CallRows(view);
			const int   n = int(rows.size());
			Follow(view);
			const bool  talking = view.phase == Call::Phase::kTalking;
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("确定") }, { Tr("退格"), Tr("挂断") } }) :
			              talking ? Prompts(c, { { "Enter", Tr("跳过") }, { Tr("退格"), Tr("挂断") } }) :
			                        Prompts(c, { { "→", Tr("头像") }, { Tr("退格"), Tr("挂断") } });
			const float big = std::max(18.0f, H * 0.058f), f = std::max(13.0f, H * 0.038f), rf = f * 0.95f;

			// the rows from the bottom up: as many as fit under the smallest top part, the selected one always
			struct Shown
			{
				std::vector<std::string> lines;
				int                      h = 0;
			};
			const int          rowPad = int(rf * 0.45f), gap = std::max(2, int(H * 0.006f)), inner = int(W * 0.035f);
			const int          sel = std::clamp(m_callSel, 0, std::max(0, n - 1));
			std::vector<Shown> items;
			for (const auto& r : rows) {
				Shown s;
				s.lines = Wrap(r.text, rf, c.w - 2 * pad - 2 * inner);
				if (s.lines.size() > 3) s.lines.resize(3);
				s.h = int(s.lines.size()) * int(rf * 1.35f) + 2 * rowPad;
				items.push_back(std::move(s));
			}
			const int room = int((bottom - a_y) * (n > 2 ? 0.52f : 0.4f));
			auto      height = [&](int a_from, int a_to) {
				int h = 0;
				for (int i = a_from; i <= a_to; ++i) h += items[std::size_t(i)].h + gap;
				return h;
			};
			m_callTop = std::clamp(m_callTop, 0, sel);
			while (m_callTop < sel && height(m_callTop, sel) > room) ++m_callTop;
			int last = m_callTop - 1;
			while (last + 1 < n && (last < m_callTop || height(m_callTop, last + 1) <= room)) ++last;
			while (m_callTop > 0 && last == n - 1 && height(m_callTop - 1, last) <= room) --m_callTop;
			const int listH = n ? height(m_callTop, last) : 0;
			const int listY = bottom - int(H * 0.012f) - listH;

			// portrait, name, status
			const bool ringing = view.phase == Call::Phase::kRinging || view.phase == Call::Phase::kIncoming;
			const int  av = int(std::min(W * 0.5f, H * (n > 2 ? 0.17f : 0.24f)));
			const int  cy = a_y + int(H * 0.035f) + av / 2 + int(av * 0.1f);
			const Rgb  ring = ct.dead ? kDim : ct.wants ? kGold : kStripe[1];
			Ring(c, c.w / 2.0f, float(cy), av / 2.0f + av * (0.07f + 0.09f * std::clamp(view.level, 0.0f, 1.0f)), 3, ring, ringing ? 0.45f : 0.85f);
			Avatar(c, c.w / 2.0f, float(cy), av / 2.0f, Photo(ct), ct.name, ct.dead ? kDim : kStripe[3]);
			int y = cy + av / 2 + int(av * 0.18f);
			TextCentered(c, c.w / 2, y, Fit(ct.name, big, c.w - 2 * pad).c_str(), big, kText);
			y += int(big * 1.4f);
			std::string status;
			if (ct.dead) status = Tr("无法接通");
			else if (!m_result.empty()) status = m_result;
			else if (!ct.talk) status = Tr("通话中…");
			else if (view.phase == Call::Phase::kIncoming) status = Tr("来电…");
			else if (view.phase == Call::Phase::kRinging || view.phase == Call::Phase::kNone) status = Tr("正在呼叫…");
			else if (view.phase == Call::Phase::kEnded) status = view.missed ? Tr("未接来电") : view.declined ? Tr("对方拒接，TA 就在你身边") : view.tooFar ? (view.line.empty() ? Tr("距离太远，无法实时通话") : Tr("不在同一星系，无法实时通话")) : Tr("通话已结束");
			else status = Tr("通话中…");
			TextCentered(c, c.w / 2, y, Fit(status, f, c.w - 2 * pad).c_str(), f, ct.dead ? kWarn : kGold);
			y += int(f * 1.7f);
			const bool courier = view.phase == Call::Phase::kEnded && view.tooFar && !view.line.empty();  // the line says what it does
			const bool saying = view.phase == Call::Phase::kTalking || view.phase == Call::Phase::kMenu || courier;
			if (!saying) {
				const char* note = ct.dead ? Tr("已阵亡") : ct.wants ? Tr("想和你当面谈谈") : ct.where.c_str();
				TextCentered(c, c.w / 2, y, Fit(note, f * 0.9f, c.w - 2 * pad).c_str(), f * 0.9f, kDim);
				y += int(f * 1.5f);
			}

			// what is said: smaller until it fits
			if (saying && m_result.empty() && !view.line.empty()) {
				const std::string text = view.player ? Tr("你：") + view.line : view.line;
				const int         area = (n ? listY : bottom) - y - int(H * 0.01f);
				float             tf = f * 1.05f;
				auto              lines = Wrap(text, tf, c.w - 2 * pad);
				while (tf > 11.0f && int(lines.size()) * int(tf * 1.4f) > area) {
					tf *= 0.93f;
					lines = Wrap(text, tf, c.w - 2 * pad);
				}
				for (const auto& l : lines) {
					if (y + int(tf * 1.4f) > (n ? listY : bottom)) break;
					TextCentered(c, c.w / 2, y, l.c_str(), tf, view.player ? kDim : kText);
					y += int(tf * 1.4f);
				}
			}

			for (int i = m_callTop, yy = listY; i <= last; ++i) {
				const auto& s = items[std::size_t(i)];
				const bool  on = i == sel;
				Hit(i, { pad, yy, c.w - 2 * pad, s.h });
				if (on) Rect(c, pad, yy, c.w - 2 * pad, s.h, kSelBg);
				else Rect(c, pad, yy, c.w - 2 * pad, s.h, kPanel, 0.85f);
				const bool own = rows[std::size_t(i)].act != Do::kSay;  // the phone's own actions stand out from what the player says
				int        ty = yy + rowPad;
				for (const auto& l : s.lines) {
					if (own) TextCentered(c, c.w / 2, ty, l.c_str(), rf, on ? kSelText : kGold);
					else Text(c, pad + inner, ty, l.c_str(), rf, on ? kSelText : kText);
					ty += int(rf * 1.35f);
				}
				yy += s.h + gap;
			}
			if (m_callTop > 0) TextCentered(c, c.w - pad / 2, listY, "↑", f * 0.7f, kDim);
			if (last < n - 1) TextCentered(c, c.w - pad / 2, bottom - int(f * 1.4f), "↓", f * 0.7f, kDim);
		}

		// a grid of the Gallery's photos, square tiles (centre cropped)
		void DrawPick(Canvas& c, int a_y)
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			const int   n = TileCount();
			const int   bottom = n ? Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("设为头像") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Fit(m_callee.name, std::max(18.0f, H * 0.062f), c.w - 2 * pad).c_str(), Tr("选择头像"));
			const float f = std::max(13.0f, H * 0.04f);
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("还没有照片"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("手机相机或拍照模式拍的照片会出现在这里"), f * 0.8f, kDim);
				return;
			}
			const int gap = std::max(3, pad / 3);
			const int tile = (c.w - 2 * pad - gap * (kPickCols - 1)) / kPickCols;
			const int rows = std::max(1, (bottom - y + gap) / (tile + gap));
			const int selRow = std::clamp(m_pick, 0, n - 1) / kPickCols;
			m_pickTop = std::clamp(m_pickTop, std::max(0, selRow - rows + 1), selRow);  // keep the selection in view
			const bool none = HasNoneTile();
			for (int r = 0; r < rows; ++r) {
				for (int col = 0; col < kPickCols; ++col) {
					const int i = (m_pickTop + r) * kPickCols + col;
					if (i >= n) break;
					const int x = pad + col * (tile + gap), ty = y + r * (tile + gap);
					Rect(c, x, ty, tile, tile, kPanel);
					if (none && i == 0) {
						TextCentered(c, x + tile / 2, ty + tile / 2 - int(f * 0.7f), Tr("无头像"), f, kDim);
					} else if (const auto img = Images::Get(m_photos[std::size_t(i - (none ? 1 : 0))], tile * 2, tile * 2); img && !img->px.empty()) {
						Cover(c, x, ty, tile, tile, img->px.data(), img->w, img->h);
					}
					if (i == m_pick) {
						const int b = std::max(3, tile / 40);
						Frame(c, x - b, ty - b, tile + 2 * b, tile + 2 * b, b, kSelBg);
					}
				}
			}
		}
	};

	Contacts& Instance()
	{
		static Contacts app;
		return app;
	}
}

namespace Apps
{
	OS::App& ContactsApp() { return Instance(); }
	bool     OpenDialPad(const std::string& a_key) { return Instance().OpenPad(a_key); }
}

// the game side's feed (ui.h)
namespace Ui
{
	void SetContacts(std::vector<Contact> a_list)
	{
		std::lock_guard lk(OS::Lock());
		Instance().Set(std::move(a_list));
		OS::Invalidate();
	}

	void SetDial(std::vector<DialState> a_list)
	{
		std::lock_guard lk(OS::Lock());
		Instance().SetDial(std::move(a_list));
		OS::Invalidate();
	}

	std::wstring ContactPhoto(const Contact& a_who)
	{
		std::lock_guard lk(OS::Lock());
		return Instance().PhotoOf(a_who);
	}

	void ShowIncoming(const Contact& a_who)
	{
		std::lock_guard lk(OS::Lock());
		Instance().Incoming(a_who);
		OS::Invalidate();
	}

	void SetCallResult(std::string a_text)
	{
		std::lock_guard lk(OS::Lock());
		Instance().SetResult(std::move(a_text));
		OS::Invalidate();
	}
}
