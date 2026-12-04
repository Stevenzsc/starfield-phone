// StarSpot (星点评): shop reviews of the Settled Systems. Data: reviews.h (TSV files). The game side tells which shop the
// player is in and which are near ("shops:near"), how many credits a merchant has left ("shops:credits:<shop>") and
// which quest checks hold ("shops:conds"); reviews with quest conditions show only while theirs hold.
//
// Screens: 0 home (here, nearby, categories, top list, regulars), 1 shop, 2 reviewer, 3 shop list. Every screen is a
// SolNet block page (os/blocks.h); links are "s:<shop>", "u:<author>", "l:<list>", "sort".

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/blocks.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/os.h"
#include "os/svc/settings.h"
#include "os/svc/signal.h"
#include "os/svc/time.h"
#include "reviews.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>
#include <string_view>
#include <utility>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum ScreenId : int
	{
		kHome = 0,
		kShop = 1,
		kAuthor = 2,
		kList = 3,
		kWrite = 4,  // the player's own review of shop param
	};

	// lists (kList param): -1 all shops, -2 top rated, -3 regular reviewers, -4 nearby, >= 0 a type index in g_types
	constexpr int kAll = -1, kTop = -2, kRegulars = -3, kNear = -4;

	// game side state (OS lock)
	int                         g_here = -1;
	std::vector<int>            g_near;
	std::map<int, long long>    g_credits;  // shop -> credits left, -1 unknown
	std::vector<signed char>    g_conds;    // per Reviews::Atoms(): 1 holds, 0 not; empty: not known yet
	std::vector<std::string>    g_types;    // shop types in first-seen order
	Apps::StarSpotState         g_state;    // unlock share, written reviews, the player's own, closed shops

	// The game thread hands its data over here (its own small lock) instead of taking the OS lock, which the render
	// worker holds for a whole draw; the app takes it in under the OS lock before it uses the data (TakeIncoming).
	struct Incoming
	{
		bool                     near = false, conds = false;
		int                      here = -1;
		std::vector<int>         nearList;
		std::map<int, long long> credits;
		std::vector<signed char> condStates;
		bool                     state = false;
		Apps::StarSpotState      st;
	};
	std::mutex       g_inLock;
	Incoming         g_in;
	Incoming         g_sent;  // everything handed over so far: unchanged data is dropped (the game polls every second)
	std::atomic_bool g_appOpen{ false };  // StarSpot is on screen: new data redraws it
	std::vector<Apps::StarSpotState::Mine> g_local;  // posted here, not in a state from the game side yet (OS lock)

	unsigned g_dataVer = 1;

	// OS lock held
	void TakeIncoming()
	{
		Incoming in;
		{
			std::lock_guard lk(g_inLock);
			if (!g_in.near && !g_in.conds && !g_in.state && g_in.credits.empty()) return;
			in = std::move(g_in);
			g_in = {};
		}
		bool changed = false;
		if (in.near && (in.here != g_here || in.nearList != g_near)) {
			g_here = in.here;
			g_near = std::move(in.nearList);
			changed = true;
		}
		for (const auto& [shop, credits] : in.credits) {
			auto [it, added] = g_credits.try_emplace(shop, credits);
			if (added || it->second != credits) it->second = credits, changed = true;
		}
		if (in.conds && in.condStates != g_conds) {
			g_conds = std::move(in.condStates);
			changed = true;
		}
		if (in.state) {
			g_state = std::move(in.st);
			if (!g_state.known) g_local.clear();
			// the player's posts the game side has not taken yet stay shown
			std::erase_if(g_local, [](const Apps::StarSpotState::Mine& l) {
				return std::any_of(g_state.mine.begin(), g_state.mine.end(),
					[&](const Apps::StarSpotState::Mine& m) { return m.shop == l.shop && m.stars == l.stars && m.phrase == l.phrase; });
			});
			for (const auto& l : g_local) {
				std::erase_if(g_state.mine, [&](const Apps::StarSpotState::Mine& m) { return m.shop == l.shop; });
				g_state.mine.push_back(l);
			}
			changed = true;
		}
		if (changed) ++g_dataVer;
	}

	void NewData()
	{
		if (g_appOpen.load()) OS::Invalidate();
	}

	// reviews without conditions come in over game days, oldest first (the game side's story; before it tells, only
	// the first ones show)
	Apps::StarSpotState::Shop* ShopState(int a_shop)
	{
		if (a_shop < 0 || a_shop >= int(g_state.shops.size()) || g_state.shops[std::size_t(a_shop)].shown < 0) return nullptr;
		return &g_state.shops[std::size_t(a_shop)];
	}
	int Visible(int a_shop)
	{
		if (const auto* s = ShopState(a_shop)) return s->shown;
		return Reviews::ShownAt(Reviews::Shops()[std::size_t(a_shop)].plain, Reviews::kFirstShare);
	}
	// a review that came in during this game: its place in the shop's dates (-1 none)
	int Arrival(const Reviews::Review& a_r)
	{
		const auto* s = a_r.conds.empty() ? ShopState(a_r.shop) : nullptr;
		if (!s) return -1;
		const int k = a_r.seq - (s->shown - int(s->dates.size()));
		return k >= 0 && k < int(s->dates.size()) ? k : -1;
	}
	// the date a review shows: the day it came in, else its own
	const std::string& ShownDate(const Reviews::Review& a_r)
	{
		const int k = Arrival(a_r);
		return k >= 0 ? g_state.shops[std::size_t(a_r.shop)].dates[std::size_t(k)] : a_r.date;
	}

	bool Closed(int a_shop) { return std::find(g_state.closed.begin(), g_state.closed.end(), a_shop) != g_state.closed.end(); }

	// game date "YYYY-MM-DD" and a day number for it
	std::string Today()
	{
		const auto& n = Svc::Time::Get();
		char        buf[16];
		std::snprintf(buf, sizeof(buf), "%04u-%02u-%02u", n.year, n.month + 1, n.day);
		return buf;
	}
	int DayNum(const std::string& a_iso)
	{
		return int(Reviews::DayNumber(a_iso));
	}

	std::uint32_t Mix(std::string_view a_s, std::uint32_t a_h = 2166136261u)
	{
		for (const char c : a_s) a_h = (a_h ^ static_cast<unsigned char>(c)) * 16777619u;
		return a_h;
	}

	bool Holds(const Reviews::Review& a_r)
	{
		if (a_r.conds.empty()) return a_r.seq < Visible(a_r.shop);
		if (!Svc::Settings::Get().shopQuestReviews) return false;  // the player turned the quest-progress ones off
		const auto& atoms = Reviews::Atoms();
		if (g_conds.size() != atoms.size()) return false;
		for (const auto& c : a_r.conds) {
			bool done = false;
			for (const auto& atom : c.any) {
				const auto it = std::lower_bound(atoms.begin(), atoms.end(), atom);
				if (it == atoms.end() || *it != atom) return false;
				done = done || g_conds[std::size_t(it - atoms.begin())] > 0;
			}
			if (done == c.negate) return false;
		}
		return true;
	}

	struct Score
	{
		int    n = 0;
		double avg = 0;
	};
	Score ScoreOf(const std::vector<int>& a_reviews)
	{
		Score s;
		long  sum = 0;
		for (const int i : a_reviews) {
			const auto& r = Reviews::All()[std::size_t(i)];
			if (!Holds(r)) continue;
			++s.n;
			sum += r.stars;
		}
		s.avg = s.n ? double(sum) / s.n : 0;
		return s;
	}

	// what the cached scores and pages were made from: the game side's data (g_dataVer, bumped by every change), the
	// options that filter reviews or pick their text, and the language
	std::string DataKey()
	{
		const auto& v = Svc::Settings::Get();
		return std::to_string(g_dataVer) + ":" + (v.shopQuestReviews ? "1" : "0") + std::to_string(v.shopLang) + Lang::Code() + Today() + ":" +
		       std::to_string(int(Svc::Time::Get().hour));  // the hour: how busy the shop is now
	}

	// every shop's score, made once per DataKey (lists show many shops, and pages are redrawn while the selection
	// slides)
	const Score& ShopScore(int a_shop)
	{
		static std::vector<Score> scores;
		static std::string        key;
		const auto                now = DataKey();
		const auto&               shops = Reviews::Shops();
		if (now != key || scores.size() != shops.size()) {
			scores.assign(shops.size(), {});
			for (std::size_t i = 0; i < shops.size(); ++i) scores[i] = ScoreOf(shops[i].reviews);
			// the reviews written in this game count too
			std::vector<long> sums(shops.size(), 0);
			std::vector<int>  ns(shops.size(), 0);
			const auto        add = [&](int a_shop, int a_stars) {
				if (a_shop < 0 || a_shop >= int(shops.size())) return;
				sums[std::size_t(a_shop)] += a_stars;
				++ns[std::size_t(a_shop)];
			};
			for (const auto& g : g_state.gens) {
				if (g.tmpl >= 0 && g.tmpl < int(Reviews::Templates().size())) add(g.shop, Reviews::Templates()[std::size_t(g.tmpl)].stars);
			}
			for (const auto& m : g_state.mine) add(m.shop, m.stars);
			for (std::size_t i = 0; i < shops.size(); ++i) {
				if (!ns[i]) continue;
				auto& s = scores[i];
				s.avg = (s.avg * s.n + double(sums[i])) / double(s.n + ns[i]);
				s.n += ns[i];
			}
			key = now;
		}
		static const Score none;
		return a_shop >= 0 && a_shop < int(scores.size()) ? scores[std::size_t(a_shop)] : none;
	}

	std::string Stars(int a_n)
	{
		std::string s;
		for (int i = 0; i < 5; ++i) s += i < a_n ? "★" : "☆";
		return s;
	}

	std::string ScoreText(const Score& a_s)
	{
		if (!a_s.n) return Tr("暂无点评");
		char buf[96];
		std::snprintf(buf, sizeof(buf), Tr("%.1f★ · %d 条点评"), a_s.avg, a_s.n);
		return buf;
	}

	std::string Grouped(long long a_v)
	{
		std::string d = std::to_string(a_v < 0 ? -a_v : a_v);
		for (int i = int(d.size()) - 3; i > 0; i -= 3) d.insert(std::size_t(i), ",");
		return (a_v < 0 ? "-" : "") + d;
	}

	std::string Date(const std::string& a_iso)
	{
		const unsigned y = unsigned(std::atoi(a_iso.c_str())), m = unsigned(std::atoi(a_iso.c_str() + 5)), d = unsigned(std::atoi(a_iso.c_str() + 8));
		return m >= 1 && m <= 12 ? Lang::Date(y, m - 1, d) : a_iso;
	}

	Web::Block ShopLink(int a_shop, const char* a_prefix = nullptr)
	{
		const auto& s = Reviews::Shops()[std::size_t(a_shop)];
		std::string sub = ScoreText(ShopScore(a_shop)) + " · " + (Reviews::TypeName(s.type));
		if (Closed(a_shop)) sub = std::string(Tr("已歇业")) + " · " + sub;
		auto        b = Web::Link((a_prefix ? std::string(a_prefix) : std::string{}) + s.name.Get(), "s:" + std::to_string(a_shop), sub);
		b.icon = Reviews::TypeIcon(s.type);
		return b;
	}

	// shops sorted best first (rating, then number of reviews)
	std::vector<int> Ranked(std::vector<int> a_shops)
	{
		std::stable_sort(a_shops.begin(), a_shops.end(), [&](int a, int b) {
			const auto &x = ShopScore(a), &y = ShopScore(b);
			return x.avg != y.avg ? x.avg > y.avg : x.n > y.n;
		});
		return a_shops;
	}

	// a review's text in the language picked in the app's options (the other one when it has only that)
	const std::string& ReviewText(const Web::Text& a_t)
	{
		switch (Svc::Settings::Get().shopLang) {
		case 1: return a_t.zh.empty() ? a_t.en : a_t.zh;
		case 2: return a_t.en.empty() ? a_t.zh : a_t.en;
		default: return a_t.Get();
		}
	}
	bool ReviewZh(const Web::Text& a_t) { return &ReviewText(a_t) == &a_t.zh; }
	// a template's text for a shop, names filled in the same language
	std::string TemplateText(const Reviews::Template& a_t, int a_shop) { return Reviews::Fill(ReviewText(a_t.text), a_shop, ReviewZh(a_t.text)); }

	// how busy a shop is now, by its kind and the game hour
	const char* Busy(const std::string& a_type, float a_hour)
	{
		const auto in = [&](float a, float b) { return a <= b ? a_hour >= a && a_hour < b : a_hour >= a || a_hour < b; };
		int level = 1;  // 0 quiet, 1 few people, 2 busy, 3 peak
		if (a_type == "bar" || a_type == "club" || a_type == "casino") level = in(19, 2) ? 3 : in(16, 19) ? 2 : in(6, 15) ? 0 : 1;
		else if (a_type == "food") level = in(11.5f, 13.5f) || in(18, 20.5f) ? 3 : in(7, 22) ? 1 : 0;
		else if (a_type == "cafe") level = in(7, 10) ? 3 : in(10, 18) ? 2 : in(21, 6) ? 0 : 1;
		else if (a_type == "medical" || a_type == "drugs") level = in(8, 11) ? 2 : in(22, 6) ? 0 : 1;
		else if (a_type == "hotel") level = in(20, 1) ? 2 : 1;
		else level = in(12, 13.5f) || in(17, 19) ? 2 : in(9, 21) ? 1 : 0;
		switch (level) {
		case 0: return Tr("冷清");
		case 2: return Tr("客人不少");
		case 3: return Tr("高峰时段 · 可能要排队");
		default: return Tr("人不多");
		}
	}

	// the answers to the player's own review: the owner the next day, another customer (most times) two days on
	struct Answer
	{
		bool        owner = false;
		std::string who, text;
	};
	std::vector<Answer> Answers(const Apps::StarSpotState::Mine& a_m)
	{
		std::vector<Answer> out;
		const auto&         shops = Reviews::Shops();
		if (a_m.shop < 0 || a_m.shop >= int(shops.size())) return out;
		const int  age = DayNum(Today()) - DayNum(a_m.date);
		const auto seed = Mix(shops[std::size_t(a_m.shop)].key + a_m.date + std::to_string(a_m.stars) + std::to_string(a_m.phrase));
		if (age >= 1 && !Closed(a_m.shop)) {
			const auto list = Reviews::TemplatesFor("owner", a_m.shop, a_m.stars);
			if (!list.empty()) {
				const auto& t = Reviews::Templates()[std::size_t(list[seed % list.size()])];
				out.push_back({ true, {}, TemplateText(t, a_m.shop) });
			}
		}
		if (age >= 2 && seed % 10 < 6) {
			const auto list = Reviews::TemplatesFor("follow", a_m.shop, a_m.stars);
			if (!list.empty()) {
				const auto& t = Reviews::Templates()[std::size_t(list[(seed / 7) % list.size()])];
				out.push_back({ false, t.author.Get(), TemplateText(t, a_m.shop) });
			}
		}
		return out;
	}

	std::string OwnerLabel(int a_shop)
	{
		const auto& s = Reviews::Shops()[std::size_t(a_shop)];
		return s.owner.Empty() ? std::string(Tr("店主回复")) : std::string(Tr("店主回复")) + " · " + s.owner.Get();
	}

	template <class T>
	std::string Choice(const T& a_labels, int a_i)
	{
		return Tr(a_labels[std::size_t(a_i)]);
	}

	class ReviewsApp final : public OS::App
	{
	public:
		ReviewsApp() : App({ "starspot", "星点评", "评", 0xE734, 0.12f }) {}  // FavoriteStar icon

		void Options(std::vector<std::pair<std::string, std::string>>& a_rows) const override
		{
			static const char* kBanner[] = { "关", "开", "仅手机拿出时", "仅手机收起时" };
			static const char* kRepeat[] = { "5 分钟", "15 分钟", "30 分钟", "1 小时" };
			static const char* kLang[] = { "跟随手机", "中文", "English" };
			static const char* kSortName[] = { "最新", "好评优先", "差评优先" };
			const auto& v = Svc::Settings::Get();
			a_rows.emplace_back(Tr("到店提醒"), Choice(kBanner, v.shopBanner));
			a_rows.emplace_back(Tr("同一家店再次提醒"), Choice(kRepeat, v.shopRepeat));
			a_rows.emplace_back(Tr("随任务变化的点评"), v.shopQuestReviews ? Tr("显示") : Tr("隐藏"));
			a_rows.emplace_back(Tr("点评语言"), v.shopLang == 0 ? Tr(kLang[0]) : kLang[v.shopLang]);  // native names
			a_rows.emplace_back(Tr("默认排序"), Choice(kSortName, v.shopSort));
		}

		void ChangeOption(int a_row, int a_dir) override
		{
			auto v = Svc::Settings::Get();
			auto wrap = [&](int a_value, int a_count) { return (a_value + a_dir + a_count) % a_count; };
			switch (a_row) {
			case 0: v.shopBanner = wrap(v.shopBanner, 4); break;
			case 1: v.shopRepeat = wrap(v.shopRepeat, int(std::size(Svc::Settings::kShopRepeatMinutes))); break;
			case 2: v.shopQuestReviews = !v.shopQuestReviews; break;
			case 3: v.shopLang = wrap(v.shopLang, 3); break;
			case 4: v.shopSort = wrap(v.shopSort, 3); break;
			default: return;
			}
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			OS::Invalidate();
		}

		void OnOpen() override
		{
			g_appOpen = true;
			TakeIncoming();
			m_pages.assign(1, Page{});
			// opened inside a shop: straight to it (Back goes to the home page)
			if (g_here >= 0) Open(kShop, g_here, false);
		}

		// closed: give back what the pages took (the review data itself is loaded once at startup, about 1 MB)
		void OnClose() override
		{
			g_appOpen = false;
			m_pages.clear();
			m_layout = {};
			m_cacheKey.clear();
			m_title.clear();
			std::vector<Web::Block>().swap(m_blocks);
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			a_topics.emplace_back("shops:near");
			a_topics.emplace_back("shops:conds");
			const auto& p = Cur();
			if (Screen() == kShop && p.param >= 0) a_topics.emplace_back("shops:credits:" + std::to_string(p.param));
		}

		bool OnKey(OS::Key a_key) override
		{
			if (Svc::Signal::Bars() <= 0) return a_key != OS::Key::kBack;  // offline: only Back (the system closes the app)
			TakeIncoming();
			auto&       p = Cur();
			const auto  key = Key();
			switch (a_key) {
			case OS::Key::kUp:
			case OS::Key::kDown: return BlockNav(m_layout, key, a_key, p.sel, p.scroll);
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (Screen() == kWrite) {
					const auto* l = m_layout.Link(key, p.sel);
					return l && WriteChange(p, l->target, a_key == OS::Key::kRight ? 1 : -1);
				}
				if (Screen() != kShop) return false;
				p.sort = (p.sort + (a_key == OS::Key::kRight ? 1 : 2)) % 3;
				p.sel = -1, p.scroll = 0;
				OS::Invalidate();
				return true;
			case OS::Key::kEnter: {
				const auto* l = m_layout.Link(key, p.sel);
				if (!l) return false;
				const auto& t = l->target;
				if (Screen() == kWrite) {
					if (t == "post") Post(p);
					else WriteChange(p, t, 1);
					return true;
				}
				if (t == "write") {
					const int shop = p.param;
					Open(kWrite, shop);
					auto& w = Cur();
					w.stars = 5, w.phrase = 0;
					for (const auto& m : g_state.mine) {  // editing: start from what was posted
						if (m.shop != shop) continue;
						w.stars = m.stars;
						const auto list = PhrasesFor(m.stars);
						for (std::size_t i = 0; i < list.size(); ++i) {
							if (list[i] == m.phrase) w.phrase = int(i);
						}
					}
					w.sel = 0;
				} else if (t == "sort") {
					p.sort = (p.sort + 1) % 3;
					OS::Invalidate();
				} else if (t.rfind("s:", 0) == 0) {
					Open(kShop, std::atoi(t.c_str() + 2));
				} else if (t.rfind("u:", 0) == 0) {
					Open(kAuthor, std::atoi(t.c_str() + 2));
				} else if (t.rfind("l:", 0) == 0) {
					Open(kList, std::atoi(t.c_str() + 2));
				}
				return true;
			}
			default: return false;
			}
		}

		// StarSpot is a SolNet service: without signal only a notice (-1: not measured since the phone came out)
		void DrawOffline(Canvas& c, int a_y)
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			Prompts(c, { { Tr("退格"), Tr("返回") } });
			const int   top = Header(c, a_y, Tr("星点评"));
			const float f = std::max(13.0f, H * 0.04f);
			m_layout = {};
			if (Svc::Signal::Bars() < 0) {
				TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("正在搜索信号…"), f, kDim);
				return;
			}
			if (HasIcon(0xE871)) Icon(c, c.w / 2, top + int(H * 0.12f), 0xE871, H * 0.08f, kDim);
			TextCentered(c, c.w / 2, top + int(H * 0.2f), Tr("无法连接到星网"), std::max(16.0f, H * 0.05f), kText);
			int ly = top + int(H * 0.28f);
			for (const auto& l : Wrap(Tr("星点评需要星网信号。回到飞船附近，或去人多的定居点再试。"), f * 0.85f, c.w - 4 * pad)) {
				TextCentered(c, c.w / 2, ly, l.c_str(), f * 0.85f, kDim);
				ly += int(f * 1.25f);
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			TakeIncoming();
			if (Svc::Signal::Bars() <= 0) {
				DrawOffline(c, a_y);
				return;
			}
			const float H = float(c.h);
			const int   pad = Pad(c);
			auto&       p = Cur();
			const bool  shop = Screen() == kShop;
			const int   bottom = shop ? Prompts(c, { { "←→", Tr("排序") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
			                            Prompts(c, { { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			// the page's blocks are made again only when the page or what it shows changed (DataKey), not on every
			// redraw (the selection box sliding redraws the page every frame)
			const std::string cacheKey = Key() + "|" + DataKey();
			if (cacheKey != m_cacheKey) {
				m_cacheKey = cacheKey;
				Build(p, m_title, m_blocks);
			}
			const float tf = std::max(18.0f, H * 0.062f);
			const int   top = Header(c, a_y, Fit(m_title, tf, c.w - 2 * pad).c_str());
			DrawBlocks(c, top, bottom - int(H * 0.01f), m_blocks, {}, Key(), p.sel, p.scroll, SelId(), m_layout);
		}

	private:
		struct Page
		{
			int param = 0;
			int sel = -1, scroll = 0;
			int sort = 0;  // shop page: 0 newest, 1 best, 2 worst
			int stars = 5, phrase = 0;  // writing a review: the rating, the sentence (index in PhrasesFor(stars))
			int seenBefore = 0;         // shop page: the shop's reviews that came in and were seen before it opened
		};

		static std::vector<int> PhrasesFor(int a_stars)
		{
			std::vector<int> out;
			for (std::size_t i = 0; i < Reviews::Phrases().size(); ++i) {
				if (Reviews::Phrases()[i].stars == a_stars) out.push_back(int(i));
			}
			return out;
		}

		// Left / Right (Enter: next) on a row of the writing page
		bool WriteChange(Page& p, const std::string& a_row, int a_dir)
		{
			if (a_row == "stars") {
				p.stars = std::clamp(p.stars + a_dir, 1, 5);
				p.phrase = 0;
			} else if (a_row == "phrase") {
				const int n = int(PhrasesFor(p.stars).size());
				if (n <= 1) return true;
				p.phrase = (p.phrase + a_dir + n) % n;
			} else {
				return false;
			}
			OS::Invalidate();
			return true;
		}

		void Post(const Page& p)
		{
			const auto list = PhrasesFor(p.stars);
			if (list.empty()) return;
			const Apps::StarSpotState::Mine post{ p.param, p.stars, list[std::size_t(p.phrase) % list.size()], Today() };
			OS::Send("starspot:post:" + std::to_string(post.shop) + ":" + std::to_string(post.stars) + ":" + std::to_string(post.phrase));
			// shown at once; the game side saves it and sends it back with the date
			std::erase_if(g_local, [&](const auto& m) { return m.shop == post.shop; });
			g_local.push_back(post);
			std::erase_if(g_state.mine, [&](const auto& m) { return m.shop == post.shop; });
			g_state.mine.push_back(post);
			++g_dataVer;
			Pop();
			OS::Invalidate();
		}
		std::vector<Page> m_pages;
		BlockLayout       m_layout;
		std::string             m_cacheKey;  // what m_title / m_blocks were built for (Draw)
		std::string             m_title;
		std::vector<Web::Block> m_blocks;

		Page& Cur()
		{
			if (m_pages.size() < std::size_t(Depth())) m_pages.resize(std::size_t(Depth()));
			return m_pages[std::size_t(Depth() - 1)];
		}
		const Page& Cur() const { return const_cast<ReviewsApp*>(this)->Cur(); }

		void Build(Page& p, std::string& title, std::vector<Web::Block>& blocks)
		{
			title = Tr("星点评");
			blocks.clear();
			if (Reviews::Shops().empty()) {
				blocks.push_back(Web::Paragraph(Tr("没有找到点评数据。请检查 Data\\SFSE\\Plugins\\PhoneTest\\reviews 文件夹。")));
			} else {
				switch (Screen()) {
				case kShop: ShopPage(p, title, blocks); break;
				case kAuthor: AuthorPage(p, title, blocks); break;
				case kList: ListPage(p, title, blocks); break;
				case kWrite: WritePage(p, title, blocks); break;
				default: HomePage(blocks); break;
				}
			}
		}

		std::string Key() const
		{
			const auto& p = Cur();
			return "starspot:" + std::to_string(Screen()) + ":" + std::to_string(p.param) + ":" + std::to_string(p.sort) +
			       (Screen() == kWrite ? ":" + std::to_string(p.stars) + ":" + std::to_string(p.phrase) : std::string{});
		}

		void Open(int a_screen, int a_param, bool a_slide = true)
		{
			if (a_slide) {
				Push(a_screen);
			} else {
				ResetNav();
				if (a_screen != kHome) Push(a_screen);
			}
			auto& p = Cur();
			p = Page{};
			p.param = a_param;
			if (a_screen == kShop) {
				p.sort = Svc::Settings::Get().shopSort;
				// the new reviews show as new on this page, and are seen from now on
				if (auto* s = ShopState(a_param)) {
					p.seenBefore = s->seen;
					if (s->seen < int(s->dates.size())) {
						s->seen = int(s->dates.size());
						OS::Send("starspot:seen:" + std::to_string(a_param) + ":" + std::to_string(s->seen));
						++g_dataVer;
					}
				}
			}
			OS::Invalidate();
		}

		void HomePage(std::vector<Web::Block>& b)
		{
			const auto& shops = Reviews::Shops();
			if (g_here >= 0 && g_here < int(shops.size())) {
				b.push_back(Web::Heading(Tr("你在这里")));
				b.push_back(ShopLink(g_here));
			}
			b.push_back(Web::Heading(Tr("附近")));
			int shown = 0;
			for (const int i : Ranked(g_near)) {
				if (i == g_here || i >= int(shops.size())) continue;
				if (++shown > 8) break;
				b.push_back(ShopLink(i));
			}
			if (!shown) b.push_back(Web::Note(Tr("附近没有收录的店铺。到城市或空间站里看看吧。")));
			else if (int(g_near.size()) > 9) b.push_back(Web::Link(Tr("附近全部店铺"), "l:" + std::to_string(kNear)));
			// the newest reviews that came in during this game, any shop
			struct Recent
			{
				int                review;
				const std::string* date;
				bool               fresh;
			};
			std::vector<Recent> recent;
			for (std::size_t si = 0; si < shops.size(); ++si) {
				const auto* st = ShopState(int(si));
				if (!st || st->dates.empty()) continue;
				for (const int i : shops[si].reviews) {
					const int k = Arrival(Reviews::All()[std::size_t(i)]);
					if (k >= 0) recent.push_back({ i, &st->dates[std::size_t(k)], k >= st->seen });
				}
			}
			if (!recent.empty()) {
				std::stable_sort(recent.begin(), recent.end(), [](const Recent& x, const Recent& y) { return *x.date > *y.date; });
				b.push_back(Web::Heading(Tr("最近新点评")));
				for (std::size_t n = 0; n < recent.size() && n < 5; ++n) {
					const auto& r = Reviews::All()[std::size_t(recent[n].review)];
					std::string sub = Reviews::Authors()[std::size_t(r.author)].name.Get() + " · " + Date(*recent[n].date);
					if (recent[n].fresh) sub += std::string(" · ") + Tr("新");
					b.push_back(Web::Link(Stars(r.stars) + "  " + shops[std::size_t(r.shop)].name.Get(), "s:" + std::to_string(r.shop), sub));
				}
			}
			b.push_back(Web::Heading(Tr("榜单")));
			b.push_back(Web::Link(Tr("好评榜"), "l:" + std::to_string(kTop), Tr("殖民星系评分最高的店")));
			b.push_back(Web::Link(Tr("常驻点评人"), "l:" + std::to_string(kRegulars), Tr("跟着老饕和老兵逛遍星系")));
			b.push_back(Web::Link(Tr("全部店铺"), "l:" + std::to_string(kAll)));
			b.push_back(Web::Heading(Tr("分类")));
			for (std::size_t t = 0; t < g_types.size(); ++t) {
				int n = 0;
				for (const auto& s : shops) n += s.type == g_types[t];
				char sub[48];
				std::snprintf(sub, sizeof(sub), Tr("%d 家店"), n);
				auto link = Web::Link((Reviews::TypeName(g_types[t])), "l:" + std::to_string(t), sub);
				link.icon = Reviews::TypeIcon(g_types[t]);
				b.push_back(std::move(link));
			}
		}

		void ShopPage(Page& p, std::string& a_title, std::vector<Web::Block>& b)
		{
			const auto& shops = Reviews::Shops();
			if (p.param < 0 || p.param >= int(shops.size())) return;
			const auto& s = shops[std::size_t(p.param)];
			a_title = s.name.Get();
			const auto sc = ShopScore(p.param);
			b.push_back(Web::Pair(Tr("评分"), sc.n ? Stars(int(sc.avg + 0.5)) + " " + ScoreText(sc) : ScoreText(sc), sc.n ? float(sc.avg / 5.0) : -1.0f));
			b.push_back(Web::Pair(Tr("类型"), (Reviews::TypeName(s.type))));
			if (!s.chest.empty()) {
				const auto it = g_credits.find(p.param);
				std::string v = Tr("查询中…");
				if (it != g_credits.end()) v = it->second >= 0 ? Grouped(it->second) + " " + Tr("信用点") : Tr("到店后可查看");
				b.push_back(Web::Pair(Tr("商人余额"), v));
			}
			if (Closed(p.param)) {
				b.push_back(Web::Pair(Tr("状态"), Tr("已歇业")));
			} else {
				b.push_back(Web::Pair(Tr("此刻"), Busy(s.type, Svc::Time::Get().hour)));
			}
			if (p.param == g_here) b.push_back(Web::Note(Tr("你正在这家店里。")));
			if (!s.tags.Empty()) b.push_back(Web::Note(s.tags.Get()));
			if (!s.blurb.Empty()) b.push_back(Web::Paragraph(s.blurb.Get()));
			const Apps::StarSpotState::Mine* mine = nullptr;
			for (const auto& m : g_state.mine) {
				if (m.shop == p.param) mine = &m;
			}
			if (!Reviews::Phrases().empty()) b.push_back(Web::Link(mine ? Tr("修改我的点评") : Tr("写点评"), "write"));
			static const char* kSort[] = { "排序：最新", "排序：好评优先", "排序：差评优先" };
			b.push_back(Web::Link(Tr(kSort[p.sort]), "sort"));
			// the file's reviews that show now, the ones written in this game (templates) and the player's own
			struct Item
			{
				int         kind = 0;  // 0 file review, 1 written, 2 the player's
				int         index = 0;
				int         stars = 3;
				std::string date;
				bool        fresh = false;  // came in since the page was last opened
			};
			std::vector<Item> list;
			for (const int i : s.reviews) {
				const auto& r = Reviews::All()[std::size_t(i)];
				const int   k = Arrival(r);
				if (Holds(r)) list.push_back({ 0, i, r.stars, ShownDate(r), k >= 0 && k >= p.seenBefore });
			}
			for (std::size_t i = 0; i < g_state.gens.size(); ++i) {
				const auto& g = g_state.gens[i];
				if (g.shop == p.param && g.tmpl >= 0 && g.tmpl < int(Reviews::Templates().size())) {
					list.push_back({ 1, int(i), Reviews::Templates()[std::size_t(g.tmpl)].stars, g.date });
				}
			}
			if (mine) list.push_back({ 2, 0, mine->stars, mine->date });
			std::stable_sort(list.begin(), list.end(), [&](const Item& a, const Item& c) {
				if (p.sort) return p.sort == 1 ? a.stars > c.stars : a.stars < c.stars;
				return a.date > c.date;
			});
			char head[64];
			std::snprintf(head, sizeof(head), Tr("点评（%d）"), int(list.size()));
			b.push_back(Web::Heading(head));
			for (const auto& it : list) {
				if (it.kind == 1) {
					const auto& t = Reviews::Templates()[std::size_t(g_state.gens[std::size_t(it.index)].tmpl)];
					b.push_back(Web::Link(Stars(t.stars) + "  " + t.author.Get(), "-", Date(it.date)));
					b.push_back(Web::Paragraph(TemplateText(t, p.param)));
					continue;
				}
				if (it.kind == 2) {
					const auto& w = Reviews::Phrases();
					const std::string who = g_state.player.empty() ? std::string(Tr("我")) : g_state.player;
					b.push_back(Web::Link(Stars(mine->stars) + "  " + who, "write", Date(mine->date) + " · " + Tr("我的点评")));
					if (mine->phrase >= 0 && mine->phrase < int(w.size())) b.push_back(Web::Paragraph(ReviewText(w[std::size_t(mine->phrase)].text)));
					for (const auto& ans : Answers(*mine)) {
						b.push_back(Web::Note((ans.owner ? OwnerLabel(p.param) : ans.who + " " + Tr("回复")) + "：" + ans.text));
					}
					continue;
				}
				const auto& r = Reviews::All()[std::size_t(it.index)];
				const auto& a = Reviews::Authors()[std::size_t(r.author)];
				std::string sub = Date(it.date);
				if (a.Regular()) sub += std::string(" · ") + Tr("常驻点评人");
				if (it.fresh) sub += std::string(" · ") + Tr("新");
				b.push_back(Web::Link(Stars(r.stars) + "  " + a.name.Get(), "u:" + std::to_string(r.author), sub));
				b.push_back(Web::Paragraph(ReviewText(r.text)));
				for (const int ri : r.replies) {
					const auto& rep = Reviews::Replies()[std::size_t(ri)];
					const std::string who = rep.who < 0 ? OwnerLabel(p.param) : Reviews::Authors()[std::size_t(rep.who)].name.Get() + " " + Tr("回复");
					b.push_back(Web::Note(who + "：" + ReviewText(rep.text)));
				}
			}
		}

		// the player's own review of shop p.param: a rating and one of the prepared sentences (no typing on the phone)
		void WritePage(Page& p, std::string& a_title, std::vector<Web::Block>& b)
		{
			const auto& shops = Reviews::Shops();
			if (p.param < 0 || p.param >= int(shops.size())) return;
			a_title = Tr("写点评");
			b.push_back(Web::Note(shops[std::size_t(p.param)].name.Get()));
			b.push_back(Web::Link(Stars(p.stars), "stars", Tr("←→ 调整星级")));
			const auto list = PhrasesFor(p.stars);
			if (!list.empty()) {
				const auto& w = Reviews::Phrases()[std::size_t(list[std::size_t(p.phrase) % list.size()])];
				char        sub[64];
				std::snprintf(sub, sizeof(sub), Tr("←→ 换一句（%d/%d）"), p.phrase % int(list.size()) + 1, int(list.size()));
				b.push_back(Web::Link(ReviewText(w.text), "phrase", sub));
				b.push_back(Web::Link(Tr("发布"), "post", Tr("店家和其他顾客可能会回复")));
			}
		}

		void AuthorPage(Page& p, std::string& a_title, std::vector<Web::Block>& b)
		{
			const auto& authors = Reviews::Authors();
			if (p.param < 0 || p.param >= int(authors.size())) return;
			const auto& a = authors[std::size_t(p.param)];
			a_title = a.name.Get();
			if (!a.title.Empty()) b.push_back(Web::Note(a.title.Get()));
			if (!a.bio.Empty()) b.push_back(Web::Paragraph(a.bio.Get()));
			const auto sc = ScoreOf(a.reviews);
			char n[48];
			std::snprintf(n, sizeof(n), "%d", sc.n);
			b.push_back(Web::Pair(Tr("点评数"), n));
			if (sc.n) {
				char avg[16];
				std::snprintf(avg, sizeof(avg), "%.1f★", sc.avg);
				b.push_back(Web::Pair(Tr("平均打分"), avg));
			}
			if (a.Regular()) b.push_back(Web::Pair(Tr("身份"), Tr("常驻点评人")));
			b.push_back(Web::Heading(Tr("TA 的点评")));
			for (const int i : a.reviews) {
				const auto& r = Reviews::All()[std::size_t(i)];
				if (!Holds(r)) continue;
				const auto& s = Reviews::Shops()[std::size_t(r.shop)];
				b.push_back(Web::Link(Stars(r.stars) + "  " + s.name.Get(), "s:" + std::to_string(r.shop), Date(ShownDate(r))));
				b.push_back(Web::Paragraph(ReviewText(r.text)));
			}
		}

		void ListPage(Page& p, std::string& a_title, std::vector<Web::Block>& b)
		{
			const auto&      shops = Reviews::Shops();
			std::vector<int> list;
			if (p.param == kRegulars) {
				a_title = Tr("常驻点评人");
				std::vector<int> regs;
				for (std::size_t i = 0; i < Reviews::Authors().size(); ++i) {
					if (Reviews::Authors()[i].Regular()) regs.push_back(int(i));
				}
				std::stable_sort(regs.begin(), regs.end(), [](int x, int y) {
					const auto &a = Reviews::Authors()[std::size_t(x)], &c = Reviews::Authors()[std::size_t(y)];
					return a.profile != c.profile ? a.profile : a.reviews.size() > c.reviews.size();
				});
				for (const int i : regs) {
					const auto& a = Reviews::Authors()[std::size_t(i)];
					char        sub[96];
					std::snprintf(sub, sizeof(sub), Tr("%d 条点评 · %d 家店"), ScoreOf(a.reviews).n, a.shops);
					std::string line = a.title.Empty() ? std::string(sub) : a.title.Get() + " · " + sub;
					b.push_back(Web::Link(a.name.Get(), "u:" + std::to_string(i), line));
				}
				return;
			}
			if (p.param == kNear) {
				a_title = Tr("附近");
				list = g_near;
			} else {
				for (std::size_t i = 0; i < shops.size(); ++i) {
					if (p.param == kAll || p.param == kTop || (p.param >= 0 && p.param < int(g_types.size()) && shops[i].type == g_types[std::size_t(p.param)])) {
						list.push_back(int(i));
					}
				}
				a_title = p.param == kAll ? Tr("全部店铺") : p.param == kTop ? Tr("好评榜") : p.param >= 0 && p.param < int(g_types.size()) ? (Reviews::TypeName(g_types[std::size_t(p.param)])) : Tr("星点评");
			}
			list = Ranked(list);
			if (p.param == kTop) {
				// at least 5 reviews, the best 20
				std::erase_if(list, [](int i) { return ShopScore(i).n < 5; });
				if (list.size() > 20) list.resize(20);
			}
			int rank = 0;
			for (const int i : list) {
				char pre[16];
				std::snprintf(pre, sizeof(pre), "%d. ", ++rank);
				b.push_back(ShopLink(i, p.param == kTop ? pre : nullptr));
			}
			if (list.empty()) b.push_back(Web::Note(Tr("这里还没有店铺。")));
		}
	};

	ReviewsApp& TheApp()
	{
		static ReviewsApp app;
		return app;
	}
}

namespace Apps
{
	OS::App& ReviewsApp() { return TheApp(); }

	void ReviewsLoaded()
	{
		std::lock_guard lk(OS::Lock());
		g_types.clear();
		for (const auto& s : Reviews::Shops()) {
			if (std::find(g_types.begin(), g_types.end(), s.type) == g_types.end()) g_types.push_back(s.type);
		}
		g_conds.clear();
		g_credits.clear();
		g_here = -1;
		g_near.clear();
		g_state = {};
		g_local.clear();
		std::lock_guard in(g_inLock);
		g_in = {};
		g_sent = {};
	}

	void ReviewsSetNear(int a_here, std::vector<int> a_near)
	{
		{
			std::lock_guard lk(g_inLock);
			if (g_sent.near && g_sent.here == a_here && g_sent.nearList == a_near) return;
			g_sent.near = true, g_sent.here = a_here, g_sent.nearList = a_near;
			g_in.near = true;
			g_in.here = a_here;
			g_in.nearList = std::move(a_near);
		}
		NewData();
	}

	void ReviewsSetCredits(int a_shop, long long a_credits)
	{
		{
			std::lock_guard lk(g_inLock);
			if (auto it = g_sent.credits.find(a_shop); it != g_sent.credits.end() && it->second == a_credits) return;
			g_sent.credits[a_shop] = a_credits;
			g_in.credits[a_shop] = a_credits;
		}
		NewData();
	}

	void ReviewsSetState(StarSpotState a_state)
	{
		{
			std::lock_guard lk(g_inLock);
			g_in.state = true;
			g_in.st = std::move(a_state);
		}
		NewData();
	}

	void ReviewsSetConds(std::vector<signed char> a_states)
	{
		{
			std::lock_guard lk(g_inLock);
			if (g_sent.conds && g_sent.condStates == a_states) return;
			g_sent.conds = true, g_sent.condStates = a_states;
			g_in.conds = true;
			g_in.condStates = std::move(a_states);
		}
		NewData();
	}

	bool ReviewsShopCard(int a_shop, ShopCard& a_card)
	{
		std::lock_guard lk(OS::Lock());
		TakeIncoming();
		if (a_shop < 0 || a_shop >= int(Reviews::Shops().size())) return false;
		const auto& s = Reviews::Shops()[std::size_t(a_shop)];
		const auto& sc = ShopScore(a_shop);
		a_card = {};
		a_card.name = s.name.Get();
		a_card.type = Reviews::TypeName(s.type);
		a_card.avg = sc.avg;
		a_card.count = sc.n;
		for (const int i : s.reviews) {
			const auto& r = Reviews::All()[std::size_t(i)];
			if (r.stars >= 4 && Holds(r)) {
				a_card.quote = ReviewText(r.text);
				break;
			}
		}
		return true;
	}

	std::string ReviewsSummary(int a_shop)
	{
		std::lock_guard lk(OS::Lock());
		TakeIncoming();
		if (a_shop < 0 || a_shop >= int(Reviews::Shops().size())) return {};
		const auto& s = Reviews::Shops()[std::size_t(a_shop)];
		return s.name.Get() + "  " + ScoreText(ShopScore(a_shop));
	}
}
