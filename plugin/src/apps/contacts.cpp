// Contacts app: the crew of the home ship (where they are, alive or not); a call can bring one to the player
// (the game side handles the "summon:<form ID>" command and answers with Ui::SetCallResult). Each contact can have a
// photo from the Gallery as their avatar (Data\SFSE\Plugins\PhoneTest\avatars.tsv: form ID -> picture path).

#include "apps/apps.h"
#include "gallery.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/images.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "ui.h"

#include <algorithm>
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
	};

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
			m_sel = 0;
			m_first = 0;
			m_avatars.Load();  // here, not on the render thread
		}

		unsigned Seq() const override { return Images::Seq(); }  // an avatar or a photo finished decoding

		void Wants(std::vector<std::string>& a_topics) const override
		{
			if (Screen() == kList) a_topics.emplace_back("contacts");
		}

		bool OnPoint(int a_id) override
		{
			if (Screen() != kList || a_id < 0 || a_id >= int(m_list.size())) return false;
			m_sel = a_id;
			return true;
		}

		bool OnKey(OS::Key a_key) override
		{
			switch (Screen()) {
			case kCall: return CallKey(a_key);
			case kPick: return PickKey(a_key);
			default: return ListKey(a_key);
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			switch (Screen()) {
			case kCall: DrawCall(c, a_y); break;
			case kPick: DrawPick(c, a_y); break;
			default: DrawList(c, a_y); break;
			}
		}

		void Set(std::vector<Ui::Contact> a_list)
		{
			m_list = std::move(a_list);
			m_loaded = true;
			m_sel = std::clamp(m_sel, 0, std::max(0, int(m_list.size()) - 1));
		}
		void SetResult(std::string a_text) { m_result = std::move(a_text); }

	private:
		std::vector<Ui::Contact>  m_list;
		bool                      m_loaded = false;
		int                       m_sel = 0;
		int                       m_first = 0;  // top row of the list in view
		Ui::Contact               m_callee;  // on the call and pick screens
		std::string               m_result;  // Tr("“收到，马上到。”") etc.
		Avatars                   m_avatars;
		std::vector<std::wstring> m_photos;      // pick screen: display paths, newest first
		int                       m_pick = 0;    // selected tile (0 = "no photo" when the contact has one)
		int                       m_pickTop = 0;  // first row shown

		bool ListKey(OS::Key a_key)
		{
			const int n = int(m_list.size());
			switch (a_key) {
			case OS::Key::kUp:
				if (n) m_sel = (m_sel + n - 1) % n;
				return true;
			case OS::Key::kDown:
				if (n) m_sel = (m_sel + 1) % n;
				return true;
			case OS::Key::kEnter:
				if (!n) return false;
				m_callee = m_list[std::size_t(std::clamp(m_sel, 0, n - 1))];
				m_result.clear();
				Push(kCall);
				return true;
			case OS::Key::kRight:  // choose their avatar
				if (!n) return false;
				m_callee = m_list[std::size_t(std::clamp(m_sel, 0, n - 1))];
				OpenPick();
				return true;
			default: return false;
			}
		}

		bool CallKey(OS::Key a_key)
		{
			if (a_key == OS::Key::kRight) {
				OpenPick();
				return true;
			}
			if (a_key != OS::Key::kEnter || m_callee.dead || !m_callee.formID) return false;
			char cmd[24];
			std::snprintf(cmd, sizeof(cmd), "summon:%08X", m_callee.formID);
			OS::Send(cmd);
			m_result = Tr("正在请求…");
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
			const int   n = int(m_list.size());
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("呼叫") }, { "→", Tr("头像") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			char        note[16] = "";
			if (n) std::snprintf(note, sizeof(note), Tr("%d 人"), n);
			int         y = Header(c, a_y, Tr("联系人"), n ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!m_loaded) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("读取中…"), f, kDim);
				return;
			}
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("没有船员"), std::max(16.0f, H * 0.05f), kText);
				TextCentered(c, c.w / 2, y + int(H * 0.12f) + int(H * 0.08f), Tr("家园飞船的船员和跟随你的同伴会出现在这里"), sf, kDim);
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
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
				const auto& ct = m_list[i];
				const bool  on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				Hit(i, { pad, y, c.w - 2 * pad, rowH - 4 });
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int ax = pad + inner, ay = y + (rowH - 4 - av) / 2;
				Avatar(c, ax + av / 2.0f, ay + av / 2.0f, av / 2.0f, m_avatars.Find(ct.formID), ct.name,
					ct.dead ? kDim : (ct.distance >= 0 ? kStripe[3] : kPanel));
				const int tx = ax + av + inner;
				Text(c, tx, y + int(H * 0.008f), Fit(ct.name, f, c.w - pad - inner - tx).c_str(), f, fg);
				const std::string where = ct.dead ? Tr("已阵亡") : ct.where;
				Text(c, tx, y + int(H * 0.008f) + int(f * 1.35f), Fit(where, sf, c.w - pad - inner - tx).c_str(), sf,
					ct.distance >= 0 && !on ? kStripe[3] : dim);
				y += rowH;
			}
		}

		void DrawCall(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const auto& ct = m_callee;
			Prompts(c, { { "Enter", ct.dead ? "—" : Tr("叫过来") }, { "→", Tr("头像") }, { Tr("退格"), Tr("挂断") } });
			const float big = std::max(18.0f, H * 0.065f), f = std::max(13.0f, H * 0.04f);
			const int   av = int(std::min(W * 0.4f, H * 0.2f));
			const int   cy = a_y + int(H * 0.1f) + av / 2;
			Ring(c, c.w / 2.0f, float(cy), av / 2.0f + av * 0.12f, 3, kStripe[1], 0.8f);
			Avatar(c, c.w / 2.0f, float(cy), av / 2.0f, m_avatars.Find(ct.formID), ct.name, ct.dead ? kDim : kStripe[3]);
			int y = cy + av / 2 + int(av * 0.25f);
			TextCentered(c, c.w / 2, y, Fit(ct.name, big, c.w - 2 * Pad(c)).c_str(), big, kText);
			y += int(big * 1.5f);
			TextCentered(c, c.w / 2, y, Fit(ct.dead ? Tr("已阵亡") : ct.where, f, c.w - 2 * Pad(c)).c_str(), f, kDim);
			y += int(f * 2.2f);
			const std::string status = ct.dead ? Tr("无法接通") : (m_result.empty() ? Tr("通话中…") : m_result);
			TextCentered(c, c.w / 2, y, status.c_str(), f, ct.dead ? kWarn : kGold);
			// connected, not yet summoned: a button that says what Enter does (the prompt bar alone was missed)
			if (!ct.dead && m_result.empty()) {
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

	void SetCallResult(std::string a_text)
	{
		std::lock_guard lk(OS::Lock());
		Instance().SetResult(std::move(a_text));
		OS::Invalidate();
	}
}
