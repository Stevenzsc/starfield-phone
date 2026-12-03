// Star Map app: where the player is, as a coordinate share code (sharecode.h) players can post outside the game, and
// the way back: a typed or saved code arms the next star map landing on that planet to put the ship down at the
// code's latitude / longitude (game side: landing.cpp). Saved places are kept for all characters in
// Data\SFSE\Plugins\PhoneTest\places.tsv (code TAB name TAB planet).
//   root     the current code, the armed landing, a menu (save, enter a code, saved places, location details)
//   saved    the saved places; Enter: land there or delete
//   details  the location rows (info page "info:map", apps/info.cpp)
// Game side: topic "starmap" (Ui::SetStarMap), commands "geo:check:<code>" (answered by Ui::SetGeoLookup),
// "geo:arm:<code>", "geo:disarm".

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/os.h"
#include "sharecode.h"
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kRoot = 0,
		kSaved,
		kDetails,
	};

	enum class Item
	{
		kSave,
		kEnter,
		kSavedList,
		kDetails,
		kDisarm,
	};

	constexpr std::size_t kMaxPlaces = 60;

	struct Place
	{
		std::string code, name, planet;
	};

	Ui::StarMapState g_state;  // OS lock
	bool             g_stateFresh = false;
	std::wstring     g_placesFile;

	std::string CoordsText(double a_lat, double a_lon)
	{
		char buf[96];
		std::snprintf(buf, sizeof(buf), "%s %.3f°  %s %.3f°", a_lat >= 0 ? Tr("北纬") : Tr("南纬"), std::fabs(a_lat),
			a_lon >= 0 ? Tr("东经") : Tr("西经"), std::fabs(a_lon));
		return buf;
	}

	// a share code's coordinates, or "" when it does not decode
	std::string CodeCoords(const std::string& a_code)
	{
		ShareCode::Place p;
		return ShareCode::Decode(a_code, p) == ShareCode::Error::kNone ? CoordsText(p.lat, p.lon) : std::string{};
	}

	const char* ErrorText(ShareCode::Error a_e)
	{
		switch (a_e) {
		case ShareCode::Error::kLength: return "分享码是 14 或 18 个字符";
		case ShareCode::Error::kSymbol: return "分享码里没有 0、O、1、I 这几个字符";
		case ShareCode::Error::kCheck: return "分享码有误，请检查是否输错";
		case ShareCode::Error::kRange: return "分享码里的坐标无效";
		default: return "";
		}
	}

	class StarMapApp final : public OS::App
	{
	public:
		StarMapApp() : App({ "map", "星图", "星", 0xE774, 0.25f }) {}  // Globe icon

		void OnOpen() override
		{
			ResetNav();
			m_sel = 0;
			g_stateFresh = false;
			Apps::InfoReload(Ui::Info::kMap);
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			a_topics.emplace_back("starmap");
			if (Screen() == kDetails) a_topics.emplace_back("info:map");
		}

		bool OnKey(OS::Key a_key) override
		{
			switch (Screen()) {
			case kRoot: return RootKey(a_key);
			case kSaved: return SavedKey(a_key);
			case kDetails:
				if (a_key == OS::Key::kUp) m_scroll = std::max(0, m_scroll - 1);
				else if (a_key == OS::Key::kDown) m_scroll = std::min(std::max(0, Apps::InfoRowCount(Ui::Info::kMap) - 1), m_scroll + 1);
				else return false;
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			switch (Screen()) {
			case kSaved: DrawSaved(c, a_y); break;
			case kDetails: {
				const int bottom = Prompts(c, { { "↑↓", Tr("滚动") }, { Tr("退格"), Tr("返回") } });
				const int y = Header(c, a_y, Tr("位置详情"));
				Apps::DrawInfoRows(c, y, bottom, Ui::Info::kMap, m_scroll, "暂无数据");
				break;
			}
			default: DrawRoot(c, a_y); break;
			}
		}

		// the game side armed a landing (OS lock held): a "geo:arm" for that code is done
		void OnArmed(const std::string& a_code)
		{
			if (m_pendingArm && !a_code.empty() && ShareCode::Normalize(a_code) == m_pending) {
				m_pending.clear();
				m_pendingArm = false;
			}
		}

		// game side answered "geo:check:<code>" (OS lock held)
		void OnLookup(const std::string& a_code, const std::string& a_planet, const std::string& a_error)
		{
			if (a_code != m_pending || OS::Shown() != this) return;
			m_pending.clear();
			m_pendingArm = false;
			if (!a_error.empty() || a_planet.empty()) {
				ErrorDialog(a_error.empty() ? "找不到这个星球" : a_error.c_str());
				return;
			}
			OS::Dialog d;
			d.badge = Tr("分享码");
			d.title = a_planet;
			d.text = ShareCode::Group(ShareCode::Normalize(a_code)) + "  " + CodeCoords(a_code) + "  " +
			         Tr("设为降落目标后，打开星图，在这颗星球上任选一处降落。");
			d.buttons[0] = Tr("设为目标");
			d.buttons[1] = Tr("保存");
			const std::string code = a_code, planet = a_planet;
			d.done = [this, code, planet](int a_button) {
				if (a_button == 0) Arm(code);
				else if (a_button == 1) AskName(code, planet);
			};
			OS::OpenDialog(std::move(d));
		}

	private:
		int                m_sel = 0;     // root menu
		int                m_savedSel = 0;
		int                m_scroll = 0;  // details
		std::string        m_pending;     // code sent to the game side, waiting for its answer
		bool               m_pendingArm = false;  // m_pending was "geo:arm": only an error is answered
		std::vector<Place> m_places;
		bool               m_loaded = false;

		std::vector<Item> Items() const
		{
			std::vector<Item> v;
			if (!g_state.code.empty()) v.push_back(Item::kSave);
			v.push_back(Item::kEnter);
			v.push_back(Item::kSavedList);
			v.push_back(Item::kDetails);
			if (!g_state.armedCode.empty()) v.push_back(Item::kDisarm);
			return v;
		}

		std::string ItemLabel(Item a_item) const
		{
			switch (a_item) {
			case Item::kSave: return Tr("保存当前坐标");
			case Item::kEnter: return Tr("输入分享码");
			case Item::kSavedList: {
				char buf[96];
				std::snprintf(buf, sizeof(buf), "%s (%zu)", Tr("已保存的坐标"), Places().size());
				return buf;
			}
			case Item::kDetails: return Tr("位置详情");
			case Item::kDisarm: return Tr("取消降落目标");
			}
			return {};
		}

		// ---- saved places ----
		const std::vector<Place>& Places() const
		{
			const_cast<StarMapApp*>(this)->Load();
			return m_places;
		}

		void Load()
		{
			if (m_loaded) return;
			m_loaded = true;
			if (g_placesFile.empty()) return;
			std::ifstream in(std::filesystem::path(g_placesFile), std::ios::binary);
			std::string   line;
			while (std::getline(in, line) && m_places.size() < kMaxPlaces) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				if (line.empty() || line[0] == '#') continue;
				Place p;
				const auto t1 = line.find('\t'), t2 = t1 == std::string::npos ? t1 : line.find('\t', t1 + 1);
				p.code = line.substr(0, t1);
				if (t1 != std::string::npos) p.name = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
				if (t2 != std::string::npos) p.planet = line.substr(t2 + 1);
				ShareCode::Place dummy;
				if (ShareCode::Decode(p.code, dummy) != ShareCode::Error::kNone) continue;
				p.code = ShareCode::Group(ShareCode::Normalize(p.code));  // a hand-edited file: lower case, no dashes
				if (std::none_of(m_places.begin(), m_places.end(), [&](const Place& x) { return x.code == p.code; })) m_places.push_back(std::move(p));
			}
		}

		void Save() const
		{
			if (g_placesFile.empty()) return;
			std::error_code ec;
			const std::filesystem::path path(g_placesFile);
			std::filesystem::create_directories(path.parent_path(), ec);
			std::ofstream out(path, std::ios::binary | std::ios::trunc);
			out << "# StarPhone saved places: share code TAB name TAB planet\r\n";
			for (const auto& p : m_places) out << p.code << '\t' << p.name << '\t' << p.planet << "\r\n";
		}

		static std::string Clean(std::string a_s)
		{
			for (auto& ch : a_s)
				if (ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
			return a_s;
		}

		void AddPlace(const std::string& a_code, std::string a_name, const std::string& a_planet)
		{
			Load();
			const auto code = ShareCode::Group(ShareCode::Normalize(a_code));
			std::erase_if(m_places, [&](const Place& p) { return ShareCode::Normalize(p.code) == ShareCode::Normalize(code); });
			if (m_places.size() >= kMaxPlaces) m_places.pop_back();
			m_places.insert(m_places.begin(), Place{ code, Clean(a_name.empty() ? a_planet : std::move(a_name)), Clean(a_planet) });
			Save();
		}

		void AskName(const std::string& a_code, const std::string& a_planet)
		{
			OS::KeyboardSetup s;
			s.hint = "名称（可留空）";
			s.text = a_planet;
			s.enter = "保存";
			s.maxLen = 32;
			s.allowEmpty = true;
			s.done = [this, a_code, a_planet](const std::string& a_name) {
				AddPlace(a_code, a_name, a_planet);
				OS::Dialog d;
				d.badge = Tr("星图");
				d.title = Tr("已保存");
				d.text = ShareCode::Group(ShareCode::Normalize(a_code));
				d.buttons[0] = Tr("确定");
				OS::OpenDialog(std::move(d));
			};
			OS::OpenKeyboard(std::move(s));
		}

		// ---- actions ----
		void ErrorDialog(const char* a_zh)
		{
			OS::Dialog d;
			d.badge = Tr("分享码");
			d.title = Tr("无法使用这个分享码");
			d.text = Tr(a_zh);
			d.buttons[0] = Tr("确定");
			OS::OpenDialog(std::move(d));
		}

		void Check(const std::string& a_typed)
		{
			ShareCode::Place p;
			const auto       e = ShareCode::Decode(a_typed, p);
			if (e != ShareCode::Error::kNone) {
				ErrorDialog(ErrorText(e));
				return;
			}
			m_pending = ShareCode::Normalize(a_typed);
			m_pendingArm = false;
			OS::Send("geo:check:" + m_pending);
		}

		void Arm(const std::string& a_code)
		{
			m_pending = ShareCode::Normalize(a_code);  // an error comes back through OnLookup, success as the armed state
			m_pendingArm = true;
			OS::Send("geo:arm:" + m_pending);
			while (Depth() > 1) Pop();
			m_sel = 0;
		}

		bool RootKey(OS::Key a_key)
		{
			const auto items = Items();
			const int  n = int(items.size());
			m_sel = std::clamp(m_sel, 0, n - 1);
			switch (a_key) {
			case OS::Key::kUp: m_sel = (m_sel + n - 1) % n; return true;
			case OS::Key::kDown: m_sel = (m_sel + 1) % n; return true;
			case OS::Key::kEnter:
				switch (items[std::size_t(m_sel)]) {
				case Item::kSave: AskName(g_state.code, g_state.planet); return true;
				case Item::kEnter: {
					OS::KeyboardSetup s;
					s.hint = "输入分享码";
					s.enter = "确定";
					s.maxLen = 24;
					s.done = [this](const std::string& a_typed) { Check(a_typed); };
					OS::OpenKeyboard(std::move(s));
					return true;
				}
				case Item::kSavedList:
					m_savedSel = 0;
					Push(kSaved);
					return true;
				case Item::kDetails:
					m_scroll = 0;
					Apps::InfoReload(Ui::Info::kMap);
					Push(kDetails);
					return true;
				case Item::kDisarm: OS::Send("geo:disarm"); return true;
				}
				return true;
			default: return false;
			}
		}

		bool SavedKey(OS::Key a_key)
		{
			Load();
			const int n = int(m_places.size());
			if (!n) return false;
			m_savedSel = std::clamp(m_savedSel, 0, n - 1);
			switch (a_key) {
			case OS::Key::kUp: m_savedSel = (m_savedSel + n - 1) % n; return true;
			case OS::Key::kDown: m_savedSel = (m_savedSel + 1) % n; return true;
			case OS::Key::kEnter: {
				const Place p = m_places[std::size_t(m_savedSel)];
				OS::Dialog  d;
				d.badge = Tr("已保存的坐标");
				d.title = p.name;
				d.text = p.code + "  " + p.planet + "  " + CodeCoords(p.code);
				d.buttons[0] = Tr("设为目标");
				d.buttons[1] = Tr("删除");
				d.done = [this, p](int a_button) {
					if (a_button == 0) {
						Arm(p.code);
					} else if (a_button == 1) {
						OS::Dialog q;
						q.badge = Tr("已保存的坐标");
						q.title = Tr("删除这个坐标？");
						q.text = p.name + "  " + p.code;
						q.buttons[0] = Tr("删除");
						q.buttons[1] = Tr("取消");
						q.done = [this, p](int a_b) {
							if (a_b != 0) return;
							std::erase_if(m_places, [&](const Place& x) { return x.code == p.code; });
							Save();
						};
						OS::OpenDialog(std::move(q));
					}
				};
				OS::OpenDialog(std::move(d));
				return true;
			}
			default: return false;
			}
		}

		// ---- drawing ----
		void DrawRoot(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("确定") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("星图"));
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			const int   inner = int(W * 0.035f);
			const int   cw = c.w - 2 * pad;
			float       cf = std::max(18.0f, H * 0.062f);  // the code, as large as fits the card
			if (!g_state.code.empty()) {
				const int tw = TextWidth(g_state.code.c_str(), cf);
				if (tw > cw - 2 * inner) cf = std::max(12.0f, cf * float(cw - 2 * inner) / float(tw) * 0.97f);
			}
			// the current code
			{
				const int ch = int(sf * 1.5f + cf * 1.5f + sf * 1.6f + f * 0.6f);
				Rect(c, pad, y, cw, ch, kPanel, 0.85f);
				int yy = y + int(f * 0.3f);
				Text(c, pad + inner, yy, Tr("当前坐标分享码"), sf, kDim);
				yy += int(sf * 1.5f);
				if (!g_stateFresh) {
					Text(c, pad + inner, yy, Tr("读取中…"), f, kDim);
				} else if (g_state.code.empty()) {
					Text(c, pad + inner, yy + int((cf - f) * 0.4f), Tr("不在星球表面"), f, kDim);
				} else {
					Text(c, pad + inner, yy, g_state.code.c_str(), cf, kGold);
				}
				yy += int(cf * 1.5f);
				if (g_stateFresh && !g_state.code.empty())
					Text(c, pad + inner, yy, Fit(g_state.planet + "  " + g_state.coords, sf, cw - 2 * inner).c_str(), sf, kText);
				y += ch + int(H * 0.015f);
			}
			// the armed landing, or the last one that used a code
			if (!g_state.armedCode.empty() || !g_state.landed.empty()) {
				const bool armed = !g_state.armedCode.empty();
				const auto hint = Wrap(armed ? Tr("打开星图，在这颗星球上任选一处降落，飞船会落在这个坐标附近（可能偏差 1 km 左右）。") : g_state.landed, sf, cw - 2 * inner);
				const int  lines = std::min<int>(5, int(hint.size()));
				const int  ch = int(sf * 1.5f) + (armed ? int(f * 1.4f) + int(sf * 1.4f) : 0) + lines * int(sf * 1.3f) + int(f * 0.4f);
				Rect(c, pad, y, cw, ch, kPanel, 0.85f);
				Rect(c, pad, y, int(W * 0.012f) + 1, ch, armed ? kGold : kStripe[3]);
				int yy = y + int(f * 0.3f);
				Text(c, pad + inner, yy, armed ? Tr("降落目标") : Tr("已按分享码降落"), sf, armed ? kGold : kDim);
				yy += int(sf * 1.5f);
				if (armed) {
					Text(c, pad + inner, yy, Fit(g_state.armedPlanet, f, cw - 2 * inner).c_str(), f, kText);
					yy += int(f * 1.4f);
					Text(c, pad + inner, yy, Fit(g_state.armedCoords, sf, cw - 2 * inner).c_str(), sf, kText);
					yy += int(sf * 1.4f);
				}
				for (int i = 0; i < lines; ++i, yy += int(sf * 1.3f)) Text(c, pad + inner, yy, hint[std::size_t(i)].c_str(), sf, armed ? kDim : kText);
				y += ch + int(H * 0.015f);
			}
			// menu
			const auto items = Items();
			const int  n = int(items.size());
			const int  sel = std::clamp(m_sel, 0, n - 1);
			const int  rowH = int(f * 2.0f);
			const int  limit = bottom - int(H * 0.01f);
			const int  visible = std::max(1, (limit - y) / rowH);
			const int  first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, cw, rowH - 4 });
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < n && y + rowH <= limit + 2; ++i, y += rowH) {
				RowMark(i, y);
				const bool on = Covered(box, pad, y, cw, rowH - 4);
				if (!on) Rect(c, pad, y + rowH - 3, cw, 1, kLine, 0.7f);
				Text(c, pad + inner, y + int((rowH - 4 - f * 1.2f) / 2), ItemLabel(items[std::size_t(i)]).c_str(), f,
					on ? kSelText : (items[std::size_t(i)] == Item::kDisarm ? kWarn : kText));
			}
		}

		void DrawSaved(Canvas& c, int a_y)
		{
			Load();
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   n = int(m_places.size());
			const int   bottom = n ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("确定") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			char        note[32] = "";
			if (n) std::snprintf(note, sizeof(note), "%d", n);
			int         y = Header(c, a_y, Tr("已保存的坐标"), n ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.12f), Tr("还没有保存的坐标"), std::max(16.0f, H * 0.05f), kText);
				const auto lines = Wrap(Tr("在星图里保存当前坐标，或输入别人分享的分享码。"), sf, c.w - 4 * pad);
				int        yy = y + int(H * 0.2f);
				for (const auto& l : lines) {
					TextCentered(c, c.w / 2, yy, l.c_str(), sf, kDim);
					yy += int(sf * 1.4f);
				}
				return;
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int cw = c.w - 2 * pad;
			const int sel = std::clamp(m_savedSel, 0, n - 1);
			const int visible = std::max(1, (limit - y) / rowH);
			const int first = std::clamp(sel - visible + 1, 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, cw, rowH - 4 });
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < n && y + rowH <= limit + 2; ++i, y += rowH) {
				const auto& p = m_places[std::size_t(i)];
				RowMark(i, y);
				const bool on = Covered(box, pad, y, cw, rowH - 4);
				if (!on) Rect(c, pad, y + rowH - 3, cw, 1, kLine, 0.7f);
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int top = y + int(H * 0.008f);
				Text(c, pad + inner, top, Fit(p.name, f, cw - 2 * inner).c_str(), f, fg);
				const int codeW = TextWidth(p.code.c_str(), sf);
				Text(c, pad + inner, top + int(f * 1.35f), Fit(p.planet, sf, cw - 3 * inner - codeW).c_str(), sf, dim);
				Text(c, pad + cw - inner - codeW, top + int(f * 1.35f), p.code.c_str(), sf, on ? fg : kGold);
			}
		}
	};

	StarMapApp g_app;
}

namespace Apps
{
	OS::App& MapApp() { return g_app; }
}

namespace Ui
{
	void SetStarMap(StarMapState a_state)
	{
		std::lock_guard lk(OS::Lock());
		g_state = std::move(a_state);
		g_stateFresh = true;
		g_app.OnArmed(g_state.armedCode);
		OS::Invalidate();
	}

	void SetGeoLookup(std::string a_code, std::string a_planet, std::string a_error)
	{
		std::lock_guard lk(OS::Lock());
		g_app.OnLookup(ShareCode::Normalize(a_code), a_planet, a_error);
		OS::Invalidate();
	}

	void SetPlacesFile(std::wstring a_path)
	{
		std::lock_guard lk(OS::Lock());
		g_placesFile = std::move(a_path);
	}
}
