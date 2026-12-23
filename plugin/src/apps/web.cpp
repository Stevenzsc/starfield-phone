// SolNet (星网) app: the in-game web. The start page is a portal (search box, site tiles by category, favourites,
// recent pages); a site page is a block page (os/blocks.h) whose links lead to other pages, sites and live pages
// ("@news", filled by the game side through Ui::SetWeb). Back goes back through the history like a phone browser.
// Without signal only pages opened online before are readable. Search boxes open the system keyboard; forum pages
// may bring a pop-up ad (a system dialog).

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/blocks.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/svc/signal.h"
#include "os/sysui.h"
#include "ui.h"
#include "web.h"

#include <algorithm>
#include <cstdlib>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kStart = 0,  // the portal
		kSite,       // any site page (the history is the browser's own)
	};

	struct WebLoc
	{
		int         site = -1;  // index in Web::Sites(); -1 = the start page
		std::string page;       // page key, or a live page id ("@here")
		std::string title;      // live pages: the label of the link that opened them
		int         sel = -1;   // selected link, -1 none
		int         scroll = 0; // content pixels scrolled
	};
	struct WebFav
	{
		WebLoc      loc;
		std::string title;
	};

	constexpr float kPopupChance = 0.02f;  // chance that opening a forum page shows a pop-up ad

	std::string WebKey(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		return a_loc.site < 0 || a_loc.site >= int(sites.size()) ? std::string{} : sites[std::size_t(a_loc.site)].id + "/" + a_loc.page;
	}

	bool Online() { return Svc::Signal::Bars() > 0; }  // -1 (not measured since the phone came out) is not online

	const Web::Page* WebPageOf(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		if (a_loc.site < 0 || a_loc.site >= int(sites.size()) || a_loc.page.empty() || a_loc.page[0] == '@') return nullptr;
		const auto& pages = sites[std::size_t(a_loc.site)].pages;
		const auto  it = pages.find(a_loc.page);
		return it == pages.end() ? nullptr : &it->second;
	}

	// link target -> location: "page", "site:page", "site:" (home), "@live[:arg]" (same site)
	bool WebResolve(const WebLoc& a_from, const std::string& a_target, WebLoc& a_to)
	{
		a_to = {};
		if (a_target.empty()) return false;
		const auto colon = a_target.find(':');
		if (a_target[0] == '@' || colon == std::string::npos) {
			a_to.site = a_from.site;
			a_to.page = a_target;
			return a_to.site >= 0;
		}
		const int site = Web::Find(a_target.substr(0, colon));
		if (site < 0) return false;
		a_to.site = site;
		a_to.page = a_target.substr(colon + 1);
		if (a_to.page.empty()) a_to.page = Web::Sites()[std::size_t(site)].home;
		return true;
	}

	// the live pages a location shows or includes
	std::vector<std::string> WebLiveIds(const WebLoc& a_loc)
	{
		std::vector<std::string> ids;
		if (a_loc.site < 0) return ids;
		if (!a_loc.page.empty() && a_loc.page[0] == '@') {
			ids.push_back(a_loc.page);
		} else if (const auto* p = WebPageOf(a_loc)) {
			for (const auto& b : p->blocks) {
				if (b.kind == Web::Kind::kInclude && std::find(ids.begin(), ids.end(), b.target) == ids.end()) ids.push_back(b.target);
			}
		}
		return ids;
	}

	// ---- sponsored content ----
	// pages without ads: money, mail and the browser's own pages
	bool ShowsAds(const WebLoc& a_loc)
	{
		const auto& sites = Web::Sites();
		if (a_loc.site < 0 || a_loc.site >= int(sites.size()) || Web::Ads().empty()) return false;
		const auto& id = sites[std::size_t(a_loc.site)].id;
		if (id == "bank" || id == "mail" || id == "ads") return false;
		for (const char* p : { "@pay:", "@buy:", "@sellitem:", "@list:", "@unlist:", "@paybounty:", "@accept:", "@refresh:" }) {
			if (a_loc.page.rfind(p, 0) == 0) return false;
		}
		return true;
	}

	std::size_t AdFor(const std::string& a_key)
	{
		std::uint64_t h = 1469598103934665603ull;
		for (const unsigned char ch : a_key) h = (h ^ ch) * 1099511628211ull;
		return std::size_t(h % Web::Ads().size());
	}

	// address line under the page header (the signal shows in the status bar); returns the y under it. a_fav: the page
	// is in the favourites (a star at the right end)
	int AddressBar(Canvas& c, int a_y, const std::string& a_address, bool a_fav = false)
	{
		const float H = float(c.h);
		const int   pad = Pad(c);
		const float f = std::max(11.0f, H * 0.03f);
		const int   y = a_y - int(H * 0.012f);
		const int   bh = int(f * 1.6f);
		Rect(c, pad, y, c.w - 2 * pad, bh, kPanel, 0.8f);
		const int star = a_fav ? int(f * 1.6f) : 0;
		Text(c, pad + int(f * 0.5f), y + int(f * 0.25f), Fit(a_address, f, c.w - 2 * pad - int(f) - star).c_str(), f, kDim);
		if (a_fav) {
			if (HasIcon(0xE735)) Icon(c, c.w - pad - star / 2 - int(f * 0.2f), y + bh / 2, 0xE735, f * 0.95f, kGold);
			else Text(c, c.w - pad - star, y + int(f * 0.25f), "*", f, kGold);
		}
		return y + bh + int(H * 0.018f);
	}

	// The start page is a portal (like an in-game web portal): the search box, the sites as icon tiles grouped by
	// category, then favourites and recent pages. Rows are drawn top to bottom; a tile row holds up to four sites.
	struct StartCell
	{
		std::string title, sub;
		int         icon = 0;
		WebLoc      loc;
		int         index = -1;  // favourite index (kind 1)
	};
	struct StartRow
	{
		int                    kind = 0;  // 0 search box, 1 favourite, 2 recent, 4 heading, 5 tiles
		std::string            title;     // heading text
		std::vector<StartCell> cells;     // one cell, or up to four tiles
	};
	constexpr int kPortalCols = 4;

	struct PortalCategory
	{
		const char* name;
		const char* ids[4];
	};
	const PortalCategory kPortal[] = {
		{ "资讯", { "news", "weather", "forum", "wiki" } },
		{ "生活", { "shop", "market", "homes", "bank" } },
		{ "社交与工作", { "mail", "social", "bounty", nullptr } },
	};

	// next selectable row from a_from in direction a_dir (no wrap); a_from itself if none
	int StartStep(const std::vector<StartRow>& a_rows, int a_from, int a_dir)
	{
		for (int i = a_from + a_dir; i >= 0 && i < int(a_rows.size()); i += a_dir) {
			if (a_rows[std::size_t(i)].kind != 4) return i;
		}
		return a_from;
	}

	class WebApp final : public OS::App
	{
	public:
		WebApp() : App({ "web", "星网", "网", 0xE909, 0.30f }) {}  // World icon: radio and data

		// ---- data from the game side (Ui::) ----
		std::map<std::string, std::vector<Web::Block>> live;  // live pages by id, as last fed
		std::map<std::string, std::string>             vars;  // {name} etc.
		std::string                                    favFile;  // UTF-8 path of favorites.tsv

		void OnOpen() override
		{
			m_cur = {};
			m_back.clear();
			m_row = 0;
			m_col = 0;
			m_startFirst = 0;
		}

		// home widget: the newest SolNet mail and the unread count; Enter on it opens the inbox
		bool HasCard() const override { return true; }
		void CardWants(std::vector<std::string>& a_topics) const override { a_topics.emplace_back("info:mail"); }
		bool GetCard(OS::Card& a_card) const override
		{
			bool        fresh = false;
			const auto& rows = Ui::InfoRows(Ui::Info::kMail, &fresh);
			if (!fresh || rows.empty()) return false;
			auto get = [&](const char* a_key) {
				for (const auto& r : rows) {
					if (r.label == a_key) return r.value;
				}
				return std::string{};
			};
			a_card.icon = 0xE715;  // Mail
			if (const int unread = std::atoi(get("unread").c_str()); unread > 0) {
				std::string n = Tr("{n} 封未读");
				if (const auto at = n.find("{n}"); at != std::string::npos) n.replace(at, 3, std::to_string(unread));
				a_card.title = std::string(Label() ? Label() : Tr(info.nameZh)) + " · " + n;
			}
			const auto subject = get("subject");
			if (subject.empty()) {
				a_card.text = Tr("没有未读邮件");
				return true;
			}
			a_card.text = (get("read") == "1" ? "" : "● ") + subject;
			const auto from = get("from"), date = get("date");
			a_card.sub = from + (date.empty() ? "" : " · " + date);
			return true;
		}
		void OnCardOpen() override
		{
			if (!Online()) return;  // offline: the start page says so
			WebLoc to;
			if (WebResolve(m_cur, "mail:", to)) Go(std::move(to), false);
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			if (!Online()) return;
			for (auto& id : WebLiveIds(m_cur)) a_topics.push_back(std::move(id));
		}

		// a live page arrived: redraw when it is on the page; keep only live pages the page or the history can show
		void Fed(const std::string& a_id)
		{
			const auto shown = WebLiveIds(m_cur);
			if (std::find(shown.begin(), shown.end(), a_id) != shown.end()) OS::Invalidate();
			if (live.size() <= 32) return;
			std::set<std::string> keep(shown.begin(), shown.end());
			for (const auto& loc : m_back) {
				for (auto& id : WebLiveIds(loc)) keep.insert(std::move(id));
			}
			for (auto it = live.begin(); it != live.end();) it = keep.count(it->first) ? std::next(it) : live.erase(it);
		}

		void LoadFavs()
		{
			m_favs.clear();
			if (favFile.empty()) return;
			std::ifstream in(std::filesystem::path(std::u8string(favFile.begin(), favFile.end())), std::ios::binary);
			std::string   line;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				const auto t1 = line.find('\t');
				const auto t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
				if (t2 == std::string::npos) continue;
				WebFav f;
				f.loc.site = Web::Find(line.substr(0, t1));
				f.loc.page = line.substr(t1 + 1, t2 - t1 - 1);
				f.title = line.substr(t2 + 1);
				if (f.loc.site < 0 || f.loc.page.empty()) continue;
				if (f.loc.page[0] == '@') f.loc.title = f.title;
				m_favs.push_back(std::move(f));
			}
		}

		// a pop-up ad over the page (a_ad: index in Web::Ads())
		void Popup(int a_ad)
		{
			const auto& ad = Web::Ads()[std::size_t(a_ad)];
			OS::OpenDialog({ Tr("广告"), ad.title.Get(), ad.sub.Get(), { Tr("查看广告"), Tr("关闭") }, [this, a_ad](int a_button) {
								if (a_button != 0) return;
								WebLoc to, from = m_cur;
								if (from.site < 0) from.site = 0;
								if (WebResolve(from, Web::Ads()[std::size_t(a_ad)].target, to)) Go(std::move(to), false);  // never two in a row
							} });
		}

		bool OnKey(OS::Key a_key) override { return m_cur.site < 0 ? StartKey(a_key) : SiteKey(a_key); }

		// on a site the wheel scrolls the page; the start page keeps it as Up / Down (rows of cells)
		bool OnWheel(int a_notches) override
		{
			return m_cur.site >= 0 && BlockWheel(m_layout, WebKey(m_cur), a_notches, m_cur.scroll);
		}

		// mouse targets: on the start page row * 16 + column, on a site the links (DrawBlocks)
		bool OnPoint(int a_id) override
		{
			if (m_cur.site >= 0) return BlockPoint(m_layout, WebKey(m_cur), a_id, m_cur.sel);
			const auto rows = StartRows();
			const int  r = a_id / 16, k = a_id % 16;
			if (a_id < 0 || r >= int(rows.size()) || rows[std::size_t(r)].kind == 4 || k >= int(rows[std::size_t(r)].cells.size())) return false;
			m_row = r;
			m_col = k;
			return true;
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (m_cur.site >= int(Web::Sites().size())) m_cur = {};
			if (m_cur.site < 0) DrawStart(c, a_y);
			else DrawSite(c, a_y);
		}

	private:
		WebLoc                 m_cur;
		std::vector<WebLoc>    m_back;     // history
		std::set<std::string>  m_visited;  // "site/page" opened online: readable offline
		std::vector<WebFav>    m_favs;
		std::vector<WebFav>    m_recent;   // newest first
		int                    m_row = 0, m_col = 0;  // start page selection: row, tile in a tile row
		int                    m_startFirst = 0;      // start page: the top row in view
		int                    m_opens = 0;  // forum pages opened since the last pop-up ad
		Kit::BlockLayout       m_layout;
		// the search box's results page: site, page id = prefix + query, title (source text) before the query
		std::string            m_kbdSite, m_kbdPrefix;
		const char*            m_kbdTitle = "";

		std::string Title(const WebLoc& a_loc) const
		{
			if (!a_loc.title.empty()) return a_loc.title;
			if (const auto* p = WebPageOf(a_loc); p && !p->title.Empty()) return Web::Expand(p->title.Get(), vars);
			const auto& sites = Web::Sites();
			return a_loc.site >= 0 && a_loc.site < int(sites.size()) ? sites[std::size_t(a_loc.site)].title.Get() : std::string(Tr("星网"));
		}

		bool IsFav(const std::string& a_key) const
		{
			return std::any_of(m_favs.begin(), m_favs.end(), [&](const WebFav& a_f) { return WebKey(a_f.loc) == a_key; });
		}

		void SaveFavs() const
		{
			if (favFile.empty()) return;
			std::ofstream out(std::filesystem::path(std::u8string(favFile.begin(), favFile.end())), std::ios::binary | std::ios::trunc);
			const auto&   sites = Web::Sites();
			for (const auto& f : m_favs) {
				if (f.loc.site < 0 || f.loc.site >= int(sites.size())) continue;
				out << sites[std::size_t(f.loc.site)].id << '\t' << f.loc.page << '\t' << f.title << '\n';
			}
		}

		// the page changed: the start page is the root screen, every site page one screen deeper (Back held reopens
		// the start page); between two site pages the system only slides
		void Moved(int a_dir)
		{
			SelReset();
			const bool deep = m_cur.site >= 0;
			if (deep && Depth() == 1) Push(kSite);
			else if (!deep && Depth() > 1) Pop();
			else OS::Transition(a_dir);
		}

		void Go(WebLoc a_to, bool a_mayPopup = true)
		{
			m_back.push_back(m_cur);
			if (m_back.size() > 40) m_back.erase(m_back.begin());
			m_cur = std::move(a_to);
			const auto key = WebKey(m_cur);
			if (Online()) m_visited.insert(key);
			Moved(1);
			// recent pages (newest first, one entry per page)
			std::erase_if(m_recent, [&](const WebFav& a_f) { return WebKey(a_f.loc) == key; });
			WebFav r;
			r.loc = m_cur;
			r.loc.sel = -1;
			r.loc.scroll = 0;
			r.title = Title(m_cur);
			m_recent.insert(m_recent.begin(), std::move(r));
			if (m_recent.size() > 20) m_recent.pop_back();
			// a pop-up ad by chance (kPopupChance), only on forum pages and never on two forum pages in a row
			static std::minstd_rand rng(std::uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
			if (Web::Sites()[std::size_t(m_cur.site)].id != "forum") return;
			++m_opens;
			if (a_mayPopup && m_opens >= 2 && ShowsAds(m_cur) && std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < kPopupChance) {
				m_opens = 0;
				Popup(int(std::uniform_int_distribution<std::size_t>(0, Web::Ads().size() - 1)(rng)));
			}
		}

		// the system keyboard for a search box: SolSearch ("#search") or a site's own ("#kbd:<site>:<page prefix>")
		bool Keyboard(const std::string& a_target)
		{
			if (a_target == "#search") {
				m_kbdSite = "search";
				m_kbdPrefix = "@search:";
				m_kbdTitle = "星搜：";
			} else if (a_target.rfind("#kbd:", 0) == 0) {
				const auto colon = a_target.find(':', 5);
				if (colon == std::string::npos) return false;
				m_kbdSite = a_target.substr(5, colon - 5);
				m_kbdPrefix = a_target.substr(colon + 1);
				m_kbdTitle = m_kbdSite == "market" ? "搜索物品：" : "搜索：";
			} else {
				return false;
			}
			OS::OpenKeyboard("输入关键词或拼音首字母", [this](const std::string& a_text) {
				const int site = Web::Find(m_kbdSite);
				if (site < 0) return;
				std::string q = a_text;
				for (auto& ch : q) {
					if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
				}
				WebLoc to;
				to.site = site;
				to.page = m_kbdPrefix + q;
				to.title = std::string(Tr(m_kbdTitle)) + q;
				Go(std::move(to));
			});
			return true;
		}

		std::vector<StartRow> StartRows() const
		{
			std::vector<StartRow> rows;
			const auto&           sites = Web::Sites();
			rows.push_back({ 0, {}, { { Tr("搜索星网…"), {}, 0xE721 } } });
			auto cellOf = [&](int a_site) {
				StartCell c;
				c.title = sites[std::size_t(a_site)].title.Get();
				c.sub = sites[std::size_t(a_site)].sub.Get();
				c.icon = sites[std::size_t(a_site)].icon;
				c.loc.site = a_site;
				c.loc.page = sites[std::size_t(a_site)].home;
				return c;
			};
			auto addTiles = [&](const char* a_heading, const std::vector<int>& a_sites) {
				if (a_sites.empty()) return;
				rows.push_back({ 4, Tr(a_heading) });
				for (std::size_t i = 0; i < a_sites.size(); i += kPortalCols) {
					StartRow r{ 5 };
					for (std::size_t k = i; k < a_sites.size() && k < i + kPortalCols; ++k) r.cells.push_back(cellOf(a_sites[k]));
					rows.push_back(std::move(r));
				}
			};
			std::vector<bool> placed(sites.size(), false);
			if (const int s = Web::Find("search"); s >= 0) placed[std::size_t(s)] = true;  // the search box is its entry
			for (const auto& cat : kPortal) {
				std::vector<int> list;
				for (const char* id : cat.ids) {
					if (!id) continue;
					if (const int s = Web::Find(id); s >= 0 && !placed[std::size_t(s)]) {
						list.push_back(s);
						placed[std::size_t(s)] = true;
					}
				}
				addTiles(cat.name, list);
			}
			std::vector<int> more;  // sites added by other mods
			for (std::size_t i = 0; i < sites.size(); ++i) {
				if (!placed[i] && !sites[i].hidden) more.push_back(int(i));
			}
			addTiles("更多网站", more);
			auto siteName = [&](const WebLoc& a_l) {
				return a_l.site >= 0 && a_l.site < int(sites.size()) ? sites[std::size_t(a_l.site)].title.Get() : std::string{};
			};
			if (!m_favs.empty()) {
				rows.push_back({ 4, Tr("收藏夹") });
				for (std::size_t i = 0; i < m_favs.size(); ++i) {
					const auto& f = m_favs[i];
					rows.push_back({ 1, {}, { { f.title, siteName(f.loc), 0xE734, f.loc, int(i) } } });
				}
			}
			if (!m_recent.empty()) {
				rows.push_back({ 4, Tr("最近访问") });
				for (std::size_t i = 0; i < m_recent.size() && i < 5; ++i) {
					const auto& r = m_recent[i];
					rows.push_back({ 2, {}, { { r.title, siteName(r.loc), 0xE81C, r.loc } } });
				}
			}
			return rows;
		}

		bool StartKey(OS::Key a_key)
		{
			const auto rows = StartRows();
			const int  nr = int(rows.size());
			int        sel = std::clamp(m_row, 0, nr - 1);
			if (rows[std::size_t(sel)].kind == 4) sel = StartStep(rows, sel, 1);
			const auto& row = rows[std::size_t(sel)];
			const int   col = std::clamp(m_col, 0, int(row.cells.size()) - 1);
			// Up / Down keep the column in tile rows (nearest tile when the row is shorter)
			auto vertical = [&](int a_dir) {
				const int next = StartStep(rows, sel, a_dir);
				if (next == sel) return false;
				const int from = row.kind == 5 ? col : 0;
				m_row = next;
				m_col = std::min(from, int(rows[std::size_t(next)].cells.size()) - 1);
				return true;
			};
			switch (a_key) {
			case OS::Key::kUp: return vertical(-1);
			case OS::Key::kDown: return vertical(1);
			case OS::Key::kLeft:
				if (row.kind != 5 || col <= 0) return false;
				m_col = col - 1;
				return true;
			case OS::Key::kRight: {
				if (row.kind == 5) {
					if (col + 1 >= int(row.cells.size())) return false;
					m_col = col + 1;
					return true;
				}
				const auto& cell = row.cells[0];
				if (row.kind != 1 || cell.index < 0 || cell.index >= int(m_favs.size())) return false;
				m_favs.erase(m_favs.begin() + cell.index);
				SaveFavs();
				// stay on the favourites: the next one moves up into this row, else the row above
				const auto after = StartRows();
				int        next = std::clamp(sel, 0, int(after.size()) - 1);
				if (after[std::size_t(next)].kind != 1) next = StartStep(after, next, -1);
				m_row = next;
				m_col = 0;
				return true;
			}
			case OS::Key::kEnter: {
				if (row.kind == 0) return Keyboard("#search");
				const auto& cell = row.cells[std::size_t(col)];
				if (cell.loc.site < 0 || cell.loc.site >= int(Web::Sites().size())) return false;
				WebLoc to = cell.loc;
				to.sel = -1;
				to.scroll = 0;
				Go(std::move(to));
				return true;
			}
			default: return false;  // Back: the start page is the top of the browser, the system closes it
			}
		}

		bool SiteKey(OS::Key a_key)
		{
			auto&      w = m_cur;
			const auto key = WebKey(w);
			switch (a_key) {
			case OS::Key::kDown:
			case OS::Key::kUp: return BlockNav(m_layout, key, a_key, w.sel, w.scroll);
			case OS::Key::kEnter: {
				const BlockLink* link = m_layout.Link(key, w.sel);
				if (!link) return false;
				if (Keyboard(link->target)) return true;  // a search box
				if (link->target.rfind("app:", 0) == 0) {  // "app:<id>": a hidden built-in app (installs it); "app:<id>/<path>": a deep link into an external app
					const auto rest = link->target.substr(4);
					const auto slash = rest.find('/');
					if (slash == std::string::npos && Apps::OpenHidden(rest)) return true;
					if (rest.rfind("dial/", 0) == 0 && Apps::OpenDialPad(rest.substr(5))) return true;  // "app:dial/<key>": a phone number
					if (!Ui::ExtOpenAppLocked(rest.substr(0, slash), slash == std::string::npos ? std::string{} : rest.substr(slash + 1))) {
						OS::Log("web: app link '%s': no such app", link->target.c_str());
					}
					return true;
				}
				WebLoc to;
				if (!WebResolve(w, link->target, to)) {
					OS::Log("web: link target '%s' not found", link->target.c_str());
					return false;
				}
				if (!to.page.empty() && to.page[0] == '@') to.title = link->label;
				Go(std::move(to));
				return true;
			}
			case OS::Key::kLeft:
			case OS::Key::kRight: {
				if (const BlockLink* l = m_layout.Link(key, w.sel); l && l->slider) return SliderStep(m_layout, key, w.sel, a_key == OS::Key::kRight);
				if (a_key == OS::Key::kLeft) return false;  // Back goes back
				// Right: add to / remove from the favourites
				const auto it = std::find_if(m_favs.begin(), m_favs.end(), [&](const WebFav& a_f) { return WebKey(a_f.loc) == key; });
				if (it != m_favs.end()) {
					m_favs.erase(it);
				} else {
					WebFav f;
					f.loc = w;
					f.loc.sel = -1;
					f.loc.scroll = 0;
					f.title = Title(w);
					m_favs.push_back(std::move(f));
				}
				SaveFavs();
				return true;
			}
			case OS::Key::kBack:
				// like a phone browser: the previous page (where it was scrolled to), the start page when there is none
				if (!m_back.empty()) {
					w = m_back.back();
					m_back.pop_back();
				} else {
					w = {};
				}
				Moved(-1);
				return true;
			default: return false;
			}
		}

		void DrawStart(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  rows = StartRows();
			const int   n = int(rows.size());
			int         sel = std::clamp(m_row, 0, n - 1);
			if (rows[std::size_t(sel)].kind == 4) sel = StartStep(rows, sel, 1);
			m_row = sel;
			const auto& selRow = rows[std::size_t(sel)];
			const int   col = std::clamp(m_col, 0, int(selRow.cells.size()) - 1);
			const bool  favSel = selRow.kind == 1;
			const int   bottom = favSel ? Prompts(c, { { "↑↓", Tr("选择") }, { "→", Tr("移除") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
			                     selRow.kind == 5 ? Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
			                                        Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("星网"));
			y = AddressBar(c, y, "sn://");
			const float f = std::max(13.0f, H * 0.042f);
			const int   rowH = int(H * 0.095f), headH = int(f * 1.7f), tileH = int(H * 0.17f), searchH = int(H * 0.08f);
			auto        height = [&](int a_i) {
                const int k = rows[std::size_t(a_i)].kind;
                return k == 4 ? headH : k == 5 ? tileH : k == 0 ? searchH + int(H * 0.01f) : rowH;
			};
			const int limit = bottom - int(H * 0.01f);
			const int view = limit - y;
			// first row: the selected row (with the heading above it) must be visible; between the selection at the top
			// and at the bottom the list stays where it was (a list scrolled by the wheel stays put when the cursor
			// picks a row in it)
			int top = sel;
			if (top > 0 && rows[std::size_t(top - 1)].kind == 4) --top;
			int least = top;
			for (int used = 0, i = sel; i >= 0; --i) {
				used += height(i);
				if (used > view) break;
				least = std::min(least, i);
			}
			int first = std::clamp(m_startFirst, least, top);
			if (first <= 1) first = 0;
			m_startFirst = first;
			int content = 0, before = 0;
			for (int i = 0; i < n; ++i) {
				if (i < first) before += height(i);
				content += height(i);
			}
			ListArea(y, limit);
			ScrollBar(c, y, view, content, before);
			const int tileW = (c.w - 2 * pad) / kPortalCols;
			// the selection box: a tile, or a whole row
			int sy = y;
			for (int i = first; i < sel; ++i) sy += height(i);
			const IRect target = selRow.kind == 5 ? IRect{ pad + col * tileW + 2, sy, tileW - 4, tileH - 6 } :
			                     selRow.kind == 0 ? IRect{ pad, sy, c.w - 2 * pad, searchH } :
			                                        IRect{ pad, sy, c.w - 2 * pad, rowH - 4 };
			const FRect box = SelBox(SelId(), target);
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			int ry = y;
			for (int i = first; i < n; ++i) {
				const auto& r = rows[std::size_t(i)];
				const int   h = height(i);
				if (ry + h > limit) break;
				RowMark(i, ry);
				if (r.kind == 4) {
					const float hf = f * 0.75f;
					const int   ty = ry + int(f * 0.55f);
					Text(c, pad, ty, r.title.c_str(), hf, kStripe[1]);
					const int gw = TextWidth(r.title.c_str(), hf) + int(hf * 0.6f);
					Rect(c, pad + gw, ty + int(hf * 0.62f), c.w - 2 * pad - gw, 1, kLine);
				} else if (r.kind == 0) {  // search box
					Hit(i * 16, { pad, ry, c.w - 2 * pad, searchH });
					const bool on = Covered(box, pad, ry, c.w - 2 * pad, searchH);
					if (!on) {
						Rect(c, pad, ry, c.w - 2 * pad, searchH, kPanel, 0.9f);
						Frame(c, pad, ry, c.w - 2 * pad, searchH, 1, kLine);
					}
					const int ix = pad + int(W * 0.06f);
					if (HasIcon(0xE721)) Icon(c, ix, ry + searchH / 2, 0xE721, f, on ? kSelText : kDim);
					Text(c, ix + int(f * 1.1f), ry + searchH / 2 - int(f * 0.62f), r.cells[0].title.c_str(), f, on ? kSelText : kDim);
				} else if (r.kind == 5) {  // tiles: icon box and name under it
					const float nf = f * 0.62f;
					for (int k = 0; k < int(r.cells.size()); ++k) {
						const auto& cell = r.cells[std::size_t(k)];
						const int   tx = pad + k * tileW;
						Hit(i * 16 + k, { tx + 2, ry, tileW - 4, tileH - 6 });
						const bool  on = Covered(box, tx + 2, ry, tileW - 4, tileH - 6);
						const int   icon = int(tileH * 0.5f);
						const int   ix = tx + (tileW - icon) / 2, iy = ry + int(tileH * 0.08f);
						Rect(c, ix, iy, icon, icon, on ? kSelText : kPanel, on ? 1.0f : 0.9f);
						Frame(c, ix, iy, icon, icon, 1, kLine);
						if (HasIcon(cell.icon)) {
							Icon(c, ix + icon / 2, iy + icon / 2, cell.icon, icon * 0.5f, on ? kSelBg : kText);
						} else {
							TextCentered(c, ix + icon / 2, iy + icon / 2 - int(icon * 0.26f), FirstChar(cell.title).c_str(), icon * 0.45f, on ? kSelBg : kText);
						}
						auto lines = Wrap(cell.title, nf, tileW - 8);  // the name in up to two lines
						if (lines.size() > 2) {
							lines[1] = Fit(lines[1] + lines[2], nf, tileW - 8);
							lines.resize(2);
						}
						int ly = iy + icon + int(tileH * 0.05f);
						for (const auto& l : lines) {
							TextCentered(c, tx + tileW / 2, ly, l.c_str(), nf, on ? kSelText : kText);
							ly += int(nf * 1.2f);
						}
					}
				} else {  // favourite / recent page
					const auto& cell = r.cells[0];
					Hit(i * 16, { pad, ry, c.w - 2 * pad, rowH - 4 });
					const bool  on = Covered(box, pad, ry, c.w - 2 * pad, rowH - 4);
					const int   tile = rowH - int(H * 0.025f);
					const int   tx = pad + int(W * 0.02f), ty = ry + (rowH - 4 - tile) / 2;
					Rect(c, tx, ty, tile, tile, on ? kSelText : kPanel, on ? 1.0f : 0.9f);
					Frame(c, tx, ty, tile, tile, 1, kLine);
					if (HasIcon(cell.icon)) Icon(c, tx + tile / 2, ty + tile / 2, cell.icon, tile * 0.5f, on ? kSelBg : r.kind == 1 ? kGold : kText);
					const int   lx = tx + tile + int(W * 0.04f);
					const int   lw = c.w - pad - lx - int(W * 0.03f);
					const float sf = f * 0.75f;
					Text(c, lx, ry + int(rowH * 0.1f), Fit(cell.title, f, lw).c_str(), f, on ? kSelText : kText);
					Text(c, lx, ry + int(rowH * 0.1f) + int(f * 1.3f), Fit(cell.sub, sf, lw).c_str(), sf, on ? kSelText : kDim);
				}
				ry += h;
			}
		}

		void DrawSite(Canvas& c, int a_y)
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			auto&       cur = m_cur;
			const auto& site = Web::Sites()[std::size_t(cur.site)];
			const auto  key = WebKey(cur);
			const bool  fav = IsFav(key);
			// the selection from the last layout of this page: a slider takes Left / Right
			const BlockLink* link = m_layout.Link(key, cur.sel);
			const int   bottom = link && link->slider ? Prompts(c, { { "←→", Tr("调整数量") }, { "Enter", Tr("确认") }, { Tr("退格"), Tr("返回") } }) :
			                                            Prompts(c, { { "→", fav ? Tr("取消收藏") : Tr("收藏") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			const float tf = std::max(18.0f, H * 0.062f);
			int         y = Header(c, a_y, Fit(Title(cur), tf, c.w - 2 * pad - int(tf * 1.2f)).c_str());
			std::string path = cur.page;
			if (!path.empty() && path[0] == '@') {
				path.erase(0, 1);
				for (auto& ch : path) {
					if (ch == ':') ch = '/';
				}
			}
			y = AddressBar(c, y, "sn://" + site.id + "/" + path, fav);
			const int   top = y, limit = bottom - int(H * 0.01f);
			const float f = std::max(13.0f, H * 0.04f);
			if (Online()) m_visited.insert(key);  // the signal came back on this page: readable offline from now on
			if (!m_visited.count(key)) {
				m_layout = {};
				if (Svc::Signal::Bars() < 0) {
					TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("正在搜索信号…"), f, kDim);
					return;
				}
				if (HasIcon(0xE871)) Icon(c, c.w / 2, top + int(H * 0.12f), 0xE871, H * 0.08f, kDim);
				TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("无法连接到星网"), std::max(16.0f, H * 0.05f), kText);
				int ly = top + int(H * 0.28f);
				for (const auto& l : Wrap(Tr("当前没有信号。回到飞船附近，或去人多的定居点再试。"), f * 0.85f, c.w - 4 * pad)) {
					TextCentered(c, c.w / 2, ly, l.c_str(), f * 0.85f, kDim);
					ly += int(f * 1.25f);
				}
				return;
			}
			// the page's blocks, live pages filled in
			std::vector<Web::Block> blocks;
			auto addLive = [&](const std::string& a_id) {
				const auto it = live.find(a_id);
				if (it == live.end()) {
					blocks.push_back(Web::Note(Tr(Online() ? "正在连接…" : "离线，暂无内容")));
					return;
				}
				if (!Online()) blocks.push_back(Web::Note(Tr("离线 · 显示的是缓存内容")));
				blocks.insert(blocks.end(), it->second.begin(), it->second.end());
			};
			if (!cur.page.empty() && cur.page[0] == '@') {
				addLive(cur.page);
			} else if (const auto* page = WebPageOf(cur)) {
				for (const auto& b : page->blocks) {
					if (b.kind == Web::Kind::kInclude) addLive(b.target);
					else blocks.push_back(b);
				}
			} else {
				blocks.push_back(Web::Heading("404"));
				blocks.push_back(Web::Paragraph(Tr("页面不存在。")));
			}
			// one sponsored link per page, at the end
			if (ShowsAds(cur) && blocks.size() >= 2) {
				const auto& ad = Web::Ads()[AdFor(key)];
				blocks.push_back(Web::Block{ Web::Kind::kAd, ad.title, ad.sub, ad.target });
			}
			DrawBlocks(c, top, limit, blocks, { &site.dir, &vars }, key, cur.sel, cur.scroll, SelId(), m_layout);
		}
	};

	WebApp& TheApp()
	{
		static WebApp app;
		return app;
	}
}

namespace Apps
{
	OS::App& WebApp() { return TheApp(); }
}

namespace Ui
{
	void LoadWeb(const char* a_folder)
	{
		std::lock_guard lk(OS::Lock());
		Web::Load(a_folder, [](const char* a_line) { OS::Log("%s", a_line); });
		OS::Log("web: %d sites", int(Web::Sites().size()));
		if (a_folder && *a_folder) {
			const std::string folder = a_folder;
			const auto        u8 = (std::filesystem::path(std::u8string(folder.begin(), folder.end())).parent_path() / "favorites.tsv").u8string();
			TheApp().favFile.assign(u8.begin(), u8.end());
			TheApp().LoadFavs();
		}
	}

	void SetWeb(const std::string& a_id, std::vector<Web::Block> a_blocks)
	{
		std::lock_guard lk(OS::Lock());
		TheApp().live[a_id] = std::move(a_blocks);
		TheApp().Fed(a_id);
	}

	void SetWebVars(std::map<std::string, std::string> a_vars)
	{
		std::lock_guard lk(OS::Lock());
		if (a_vars == TheApp().vars) return;
		TheApp().vars = std::move(a_vars);
		OS::Invalidate();
	}

	void ShowAdPopup(int a_ad)
	{
		std::lock_guard lk(OS::Lock());
		if (a_ad >= 0 && a_ad < int(Web::Ads().size())) TheApp().Popup(a_ad);
		else SysUi::Close();
	}
}
