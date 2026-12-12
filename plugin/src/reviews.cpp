// StarSpot review data: the TSV files of Data\SFSE\Plugins\PhoneTest\reviews\ (defaults/reviews/README.txt).

#include "reviews.h"

#include "lang.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace
{
	std::vector<Reviews::Shop>   g_shops;
	std::vector<Reviews::Review> g_reviews;
	std::vector<Reviews::Author> g_authors;
	std::vector<std::string>     g_atoms;
	std::vector<Reviews::Reply>    g_replies;
	std::vector<Reviews::Template> g_templates;
	std::vector<Reviews::Phrase>   g_phrases;
	std::map<std::string, int, std::less<>> g_shopIndex, g_authorIndex;

	std::uint32_t Hash(std::string_view a_s, std::uint32_t a_h = 2166136261u)
	{
		for (const char c : a_s) a_h = (a_h ^ static_cast<unsigned char>(c)) * 16777619u;
		return a_h;
	}

	std::vector<std::string> Split(const std::string& a_line, char a_sep)
	{
		std::vector<std::string> out;
		std::size_t              at = 0;
		for (;;) {
			const auto next = a_line.find(a_sep, at);
			out.push_back(a_line.substr(at, next == std::string::npos ? std::string::npos : next - at));
			if (next == std::string::npos) break;
			at = next + 1;
		}
		return out;
	}

	std::string Trim(std::string a_s)
	{
		while (!a_s.empty() && (a_s.back() == '\r' || a_s.back() == ' ')) a_s.pop_back();
		std::size_t i = 0;
		while (i < a_s.size() && a_s[i] == ' ') ++i;
		return a_s.substr(i);
	}

	std::string Field(const std::vector<std::string>& a_p, std::size_t a_i)
	{
		if (a_i >= a_p.size()) return {};
		auto s = Trim(a_p[a_i]);
		return s == "-" ? std::string{} : s;
	}

	// tags as shown: "a,b" -> "a, b", "甲,乙" -> "甲、乙"
	std::string Tags(std::string a_s, bool a_zh)
	{
		std::string out;
		for (std::size_t i = 0; i < a_s.size(); ++i) {
			if (a_s[i] != ',') { out += a_s[i]; continue; }
			out += a_zh ? "、" : ", ";
			while (i + 1 < a_s.size() && a_s[i + 1] == ' ') ++i;
		}
		return out;
	}

	std::vector<std::string> List(const std::string& a_field)
	{
		std::vector<std::string> out;
		if (a_field.empty()) return out;
		for (auto& s : Split(a_field, ',')) {
			s = Trim(s);
			if (!s.empty() && s != "-") out.push_back(s);
		}
		return out;
	}

	bool ValidDate(const std::string& a_d)
	{
		if (a_d.size() != 10 || a_d[4] != '-' || a_d[7] != '-') return false;
		for (std::size_t i : { 0u, 1u, 2u, 3u, 5u, 6u, 8u, 9u }) {
			if (a_d[i] < '0' || a_d[i] > '9') return false;
		}
		const int m = std::atoi(a_d.c_str() + 5), d = std::atoi(a_d.c_str() + 8);
		return m >= 1 && m <= 12 && d >= 1 && d <= 31;
	}

	bool ValidAtom(const std::string& a_atom)
	{
		const auto colon = a_atom.rfind(':');
		if (colon == std::string::npos || colon + 1 >= a_atom.size()) return false;
		for (std::size_t i = colon + 1; i < a_atom.size(); ++i) {
			if (a_atom[i] < '0' || a_atom[i] > '9') return false;
		}
		std::string plugin;
		unsigned    id = 0;
		return Reviews::SplitId(std::string_view(a_atom).substr(0, colon), plugin, id);
	}

	int AuthorIndex(const std::string& a_en, const std::string& a_zh)
	{
		const auto key = a_en.empty() ? a_zh : a_en;
		if (auto it = g_authorIndex.find(key); it != g_authorIndex.end()) return it->second;
		Reviews::Author a;
		a.en = key;
		a.name = { a_zh.empty() ? key : a_zh, key, {} };
		g_authors.push_back(std::move(a));
		return g_authorIndex[key] = int(g_authors.size()) - 1;
	}

	struct Parser
	{
		void (*log)(const char*) = nullptr;
		int  problems = 0;

		void Warn(const std::string& a_file, int a_line, const char* a_what)
		{
			if (++problems > 40 || !log) return;
			char buf[512];
			std::snprintf(buf, sizeof(buf), "reviews: %s line %d: %s", a_file.c_str(), a_line, a_what);
			log(buf);
		}

		void File(const std::string& a_name, const std::string& a_text)
		{
			std::istringstream in(a_text);
			std::string        line;
			int                n = 0;
			while (std::getline(in, line)) {
				++n;
				if (n == 1 && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) line.erase(0, 3);  // BOM
				while (!line.empty() && line.back() == '\r') line.pop_back();
				if (line.empty() || line[0] == '#') continue;
				const auto p = Split(line, '\t');
				const auto kind = Trim(p[0]);
				if (kind == "S") Shop(a_name, n, p);
				else if (kind == "M") Where(a_name, n, p);
				else if (kind == "R") Review(a_name, n, p);
				else if (kind == "A") Profile(a_name, n, p);
				else if (kind == "O") Owner(a_name, n, p);
				else if (kind == "P") ReplyLine(a_name, n, p);
				else if (kind == "T") TemplateLine(a_name, n, p);
				else if (kind == "W") PhraseLine(a_name, n, p);
				else Warn(a_name, n, "unknown line kind");
			}
		}

		Reviews::Shop& ShopFor(const std::string& a_key)
		{
			if (auto it = g_shopIndex.find(a_key); it != g_shopIndex.end()) return g_shops[std::size_t(it->second)];
			Reviews::Shop s;
			s.key = a_key;
			g_shops.push_back(std::move(s));
			g_shopIndex[a_key] = int(g_shops.size()) - 1;
			return g_shops.back();
		}

		void Shop(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			const auto key = Field(p, 1);
			if (p.size() < 10 || key.empty() || (Field(p, 4).empty() && Field(p, 5).empty())) return Warn(a_file, a_line, "S needs 10 fields");
			auto& s = ShopFor(key);
			s.hot = Field(p, 2) == "hot";
			s.type = Field(p, 3);
			s.name = { Field(p, 4), Field(p, 5), {} };
			s.tags = { Tags(Field(p, 6), true), Tags(Field(p, 7), false), {} };
			s.blurb = { Field(p, 8), Field(p, 9), {} };
			named.insert(key);
		}

		void Where(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			const auto key = Field(p, 1);
			if (p.size() < 6 || key.empty()) return Warn(a_file, a_line, "M needs 6 fields");
			auto& s = ShopFor(key);
			s.refs = List(Field(p, 2));
			s.cells = List(Field(p, 3));
			s.chest = Field(p, 4);
			s.location = Field(p, 5);
		}

		void Review(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 8) return Warn(a_file, a_line, "R needs 8 fields");
			const auto key = Field(p, 1);
			const int  stars = std::atoi(Field(p, 2).c_str());
			const auto date = Field(p, 3);
			if (key.empty() || stars < 1 || stars > 5) return Warn(a_file, a_line, "R: bad shop or stars");
			if (!ValidDate(date)) return Warn(a_file, a_line, "R: date must be YYYY-MM-DD");
			Reviews::Review r;
			ShopFor(key);
			r.shop = g_shopIndex[key];
			r.stars = stars;
			r.date = date;
			r.author = AuthorIndex(Field(p, 5), Field(p, 4));
			r.text = { Field(p, 6), Field(p, 7), {} };
			if (r.text.Empty()) return Warn(a_file, a_line, "R: no text");
			for (auto& c : List(Field(p, 8))) {
				Reviews::Cond cond;
				cond.negate = c[0] == '!';
				for (auto& atom : Split(cond.negate ? c.substr(1) : c, '|')) {
					atom = Trim(atom);
					if (!ValidAtom(atom)) return Warn(a_file, a_line, "R: bad condition (quest:stage)");
					cond.any.push_back(std::move(atom));
				}
				r.conds.push_back(std::move(cond));
			}
			g_reviews.push_back(std::move(r));
		}

		void Profile(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 7 || Field(p, 1).empty()) return Warn(a_file, a_line, "A needs 7 fields");
			auto& a = g_authors[std::size_t(AuthorIndex(Field(p, 1), Field(p, 2)))];
			if (!Field(p, 2).empty()) a.name = { Field(p, 2), a.en, {} };
			a.title = { Field(p, 3), Field(p, 4), {} };
			a.bio = { Field(p, 5), Field(p, 6), {} };
			a.profile = true;
		}

		void Owner(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 4 || Field(p, 1).empty() || (Field(p, 2).empty() && Field(p, 3).empty())) return Warn(a_file, a_line, "O needs 4 fields");
			ShopFor(Field(p, 1)).owner = { Field(p, 2), Field(p, 3), {} };
		}

		// replies are matched with their reviews once every file is read (Finish)
		struct PendingReply
		{
			std::string file, shop, author, who, whoZh;
			int         line = 0;
			Web::Text   text;
		};
		std::vector<PendingReply> replies;

		void ReplyLine(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 7 || Field(p, 1).empty() || Field(p, 2).empty() || Field(p, 3).empty()) return Warn(a_file, a_line, "P needs 7 fields");
			PendingReply r{ a_file, Field(p, 1), Field(p, 2), Field(p, 3), Field(p, 4), a_line, { Field(p, 5), Field(p, 6), {} } };
			if (r.text.Empty()) return Warn(a_file, a_line, "P: no text");
			replies.push_back(std::move(r));
		}

		void TemplateLine(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 8) return Warn(a_file, a_line, "T needs 8 fields");
			static const char* kEvents[] = { "buy", "sell", "theft", "assault", "murder", "crime", "broke", "closed", "owner", "follow" };
			Reviews::Template t;
			t.event = Field(p, 1);
			if (std::find_if(std::begin(kEvents), std::end(kEvents), [&](const char* e) { return t.event == e; }) == std::end(kEvents)) {
				return Warn(a_file, a_line, "T: unknown event");
			}
			if (Field(p, 2) != "*") t.types = List(Field(p, 2));
			t.stars = std::atoi(Field(p, 3).c_str());
			if (t.stars < 1 || t.stars > 5) return Warn(a_file, a_line, "T: bad stars");
			const auto zh = Field(p, 4), en = Field(p, 5);
			t.author = { zh.empty() ? en : zh, en.empty() ? zh : en, {} };
			t.text = { Field(p, 6), Field(p, 7), {} };
			if (t.text.Empty()) return Warn(a_file, a_line, "T: no text");
			// (the kinds of crime were one event "crime" before: their IDs stay as they were, for the saved reviews)
			const bool crime = t.event == "theft" || t.event == "assault" || t.event == "murder";
			t.id = Hash(t.text.en.empty() ? t.text.zh : t.text.en, Hash(crime ? std::string("crime") : t.event));
			g_templates.push_back(std::move(t));
		}

		void PhraseLine(const std::string& a_file, int a_line, const std::vector<std::string>& p)
		{
			if (p.size() < 4) return Warn(a_file, a_line, "W needs 4 fields");
			Reviews::Phrase w;
			w.stars = std::atoi(Field(p, 1).c_str());
			w.text = { Field(p, 2), Field(p, 3), {} };
			if (w.stars < 1 || w.stars > 5 || w.text.Empty()) return Warn(a_file, a_line, "W: bad stars or no text");
			g_phrases.push_back(std::move(w));
		}

		std::set<std::string> named;  // shops with an S line
	};

	void Finish(Parser& a_p)
	{
		// shops without an S line (reviews or M lines for a shop no file names) are dropped with their reviews
		std::vector<int> remap(g_shops.size(), -1);
		std::vector<Reviews::Shop> shops;
		for (std::size_t i = 0; i < g_shops.size(); ++i) {
			if (a_p.named.count(g_shops[i].key)) {
				remap[i] = int(shops.size());
				shops.push_back(std::move(g_shops[i]));
			}
		}
		g_shops = std::move(shops);
		g_shopIndex.clear();
		for (std::size_t i = 0; i < g_shops.size(); ++i) g_shopIndex[g_shops[i].key] = int(i);
		std::vector<Reviews::Review> reviews;
		for (auto& r : g_reviews) {
			if (r.shop >= 0 && remap[std::size_t(r.shop)] >= 0) {
				r.shop = remap[std::size_t(r.shop)];
				reviews.push_back(std::move(r));
			}
		}
		g_reviews = std::move(reviews);
		// newest first per shop and author
		std::vector<int> order(g_reviews.size());
		for (std::size_t i = 0; i < order.size(); ++i) order[i] = int(i);
		std::stable_sort(order.begin(), order.end(), [](int a, int b) { return g_reviews[std::size_t(a)].date > g_reviews[std::size_t(b)].date; });
		std::set<std::string> atoms;
		std::vector<std::set<int>> authorShops(g_authors.size());
		for (const int i : order) {
			const auto& r = g_reviews[std::size_t(i)];
			g_shops[std::size_t(r.shop)].reviews.push_back(i);
			g_authors[std::size_t(r.author)].reviews.push_back(i);
			authorShops[std::size_t(r.author)].insert(r.shop);
			for (const auto& c : r.conds) atoms.insert(c.any.begin(), c.any.end());
		}
		for (std::size_t i = 0; i < g_authors.size(); ++i) g_authors[i].shops = int(authorShops[i].size());
		g_atoms.assign(atoms.begin(), atoms.end());
		// unlock order: per shop, its reviews without conditions oldest first
		for (auto& s : g_shops) {
			for (auto it = s.reviews.rbegin(); it != s.reviews.rend(); ++it) {
				auto& r = g_reviews[std::size_t(*it)];
				if (r.conds.empty()) r.seq = s.plain++;
			}
		}
		// replies: under the newest review of that author for that shop
		for (const auto& pr : a_p.replies) {
			const int shop = Reviews::FindShop(pr.shop);
			int       review = -1;
			if (shop >= 0) {
				for (const int i : g_shops[std::size_t(shop)].reviews) {
					if (g_authors[std::size_t(g_reviews[std::size_t(i)].author)].en == pr.author) {
						review = i;
						break;
					}
				}
			}
			if (review < 0) {
				a_p.Warn(pr.file, pr.line, "P: no such review (shop key, author en)");
				continue;
			}
			Reviews::Reply r;
			r.review = review;
			if (pr.who != "owner") {
				const auto it = g_authorIndex.find(pr.who);
				r.who = it != g_authorIndex.end() ? it->second : AuthorIndex(pr.who, pr.whoZh);
			}
			r.text = pr.text;
			g_reviews[std::size_t(review)].replies.push_back(int(g_replies.size()));
			g_replies.push_back(std::move(r));
		}
		if (a_p.log) {
			char buf[256];
			std::snprintf(buf, sizeof(buf), "reviews: %zu shops, %zu reviews, %zu reviewers, %zu quest checks, %zu replies, %zu templates, %zu phrases, %d problems",
				g_shops.size(), g_reviews.size(), g_authors.size(), g_atoms.size(), g_replies.size(), g_templates.size(), g_phrases.size(), a_p.problems);
			a_p.log(buf);
		}
	}

	void Clear()
	{
		g_shops.clear();
		g_reviews.clear();
		g_authors.clear();
		g_atoms.clear();
		g_replies.clear();
		g_templates.clear();
		g_phrases.clear();
		g_shopIndex.clear();
		g_authorIndex.clear();
	}
}

namespace Reviews
{
	void Load(const std::string& a_folder, void (*a_log)(const char*))
	{
		namespace fs = std::filesystem;
		std::vector<std::pair<std::string, std::string>> files;
		std::error_code                                  ec;
		const fs::path dir(std::u8string(a_folder.begin(), a_folder.end()));
		std::vector<fs::path> paths;
		for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
			const auto ext = it->path().extension().u8string();
			if (it->is_regular_file(ec) && (ext == u8".tsv" || ext == u8".TSV")) paths.push_back(it->path());
		}
		std::sort(paths.begin(), paths.end());
		for (const auto& p : paths) {
			std::ifstream in(p, std::ios::binary);
			if (!in) continue;
			std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			if (text.size() > 16 * 1024 * 1024) continue;  // not a review file
			const auto name = p.filename().u8string();
			files.emplace_back(std::string(name.begin(), name.end()), std::move(text));
		}
		LoadText(files, a_log);
	}

	void LoadText(const std::vector<std::pair<std::string, std::string>>& a_files, void (*a_log)(const char*))
	{
		Clear();
		Parser p;
		p.log = a_log;
		for (const auto& [name, text] : a_files) p.File(name, text);
		Finish(p);
	}

	const std::vector<Shop>&        Shops() { return g_shops; }
	const std::vector<Review>&      All() { return g_reviews; }
	const std::vector<Author>&      Authors() { return g_authors; }
	const std::vector<std::string>& Atoms() { return g_atoms; }

	const std::vector<Reply>&    Replies() { return g_replies; }
	const std::vector<Template>& Templates() { return g_templates; }
	const std::vector<Phrase>&   Phrases() { return g_phrases; }

	int FindShop(std::string_view a_key)
	{
		const auto it = g_shopIndex.find(a_key);
		return it == g_shopIndex.end() ? -1 : it->second;
	}

	int FindTemplate(std::uint32_t a_id)
	{
		for (std::size_t i = 0; i < g_templates.size(); ++i) {
			if (g_templates[i].id == a_id) return int(i);
		}
		return -1;
	}

	std::vector<int> TemplatesFor(std::string_view a_event, int a_shop, int a_stars)
	{
		const std::string type = a_shop >= 0 && a_shop < int(g_shops.size()) ? g_shops[std::size_t(a_shop)].type : std::string{};
		std::vector<int>  own, any;
		for (std::size_t i = 0; i < g_templates.size(); ++i) {
			const auto& t = g_templates[i];
			if (t.event != a_event || (a_stars >= 1 && t.stars != a_stars)) continue;
			if (t.types.empty()) any.push_back(int(i));
			else if (std::find(t.types.begin(), t.types.end(), type) != t.types.end()) own.push_back(int(i));
		}
		// the shop's own kind and the general ones together (own ones are the more fitting, but alone too few)
		own.insert(own.end(), any.begin(), any.end());
		return own;
	}

	std::string Fill(const std::string& a_t, int a_shop, int a_lang)
	{
		std::string out = a_t;
		if (a_shop < 0 || a_shop >= int(g_shops.size())) return out;
		const auto& s = g_shops[std::size_t(a_shop)];
		const auto  pick = [&](const Web::Text& a_x) -> std::string {
			if (a_lang == 1) return a_x.zh.empty() ? a_x.en : a_x.zh;
			if (a_lang == 2) return a_x.en.empty() ? a_x.zh : a_x.en;
			return a_x.Get();
		};
		const auto replace = [&](const char* a_key, const std::string& a_with) {
			for (std::size_t at; (at = out.find(a_key)) != std::string::npos;) out.replace(at, std::strlen(a_key), a_with);
		};
		replace("{shop}", pick(s.name));
		replace("{owner}", !s.owner.Empty() ? pick(s.owner) : pick(Web::Text{ "店主", "the owner", {} }));
		return out;
	}

	std::vector<Answer> Answers(int a_shop, int a_stars, int a_phrase, const std::string& a_date, double a_hours)
	{
		std::vector<Answer> out;
		if (a_shop < 0 || a_shop >= int(g_shops.size())) return out;
		const double  at = a_hours >= 0 ? a_hours : double(DayNumber(a_date)) * 24.0 + 12.0;
		const auto    seed = Hash(g_shops[std::size_t(a_shop)].key + a_date + std::to_string(a_stars) + std::to_string(a_phrase));
		if (const auto list = TemplatesFor("owner", a_shop, a_stars); !list.empty()) {
			out.push_back({ true, list[seed % list.size()], at + 6.0 + double(seed % 19) });
		}
		if (const auto list = TemplatesFor("follow", a_shop, a_stars); !list.empty() && seed % 10 < 6) {
			out.push_back({ false, list[(seed / 7) % list.size()], at + 24.0 + double((seed / 11) % 37) });
		}
		return out;
	}

	int ShownAt(int a_plain, double a_share)
	{
		if (a_share >= 1.0) return a_plain;
		return std::min(a_plain, std::max(2, int(std::ceil(a_plain * std::max(0.0, a_share)))));
	}

	// H. Hinnant's days_from_civil / civil_from_days
	long long DayNumber(int a_year, unsigned a_month, unsigned a_day)
	{
		const long long y = (long long)a_year - (a_month <= 2 ? 1 : 0);
		const long long era = (y >= 0 ? y : y - 399) / 400;
		const long long yoe = y - era * 400;
		const long long m = a_month > 2 ? (long long)a_month - 3 : (long long)a_month + 9;
		const long long doy = (153 * m + 2) / 5 + (long long)a_day - 1;
		const long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
		return era * 146097 + doe - 719468;
	}

	long long DayNumber(std::string_view a_iso)
	{
		if (a_iso.size() < 10 || a_iso[4] != '-' || a_iso[7] != '-') return 0;
		const std::string s(a_iso.substr(0, 10));
		const int         y = std::atoi(s.c_str()), m = std::atoi(s.c_str() + 5), day = std::atoi(s.c_str() + 8);
		if (m < 1 || m > 12 || day < 1 || day > 31) return 0;
		return DayNumber(y, unsigned(m), unsigned(day));
	}

	std::string DateOf(long long a_days)
	{
		const long long z = a_days + 719468;
		const long long era = (z >= 0 ? z : z - 146096) / 146097;
		const long long doe = z - era * 146097;
		const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
		const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
		const long long mp = (5 * doy + 2) / 153;
		const long long day = doy - (153 * mp + 2) / 5 + 1;
		const long long m = mp < 10 ? mp + 3 : mp - 9;
		const long long y = yoe + era * 400 + (m <= 2 ? 1 : 0);
		char            buf[32];
		std::snprintf(buf, sizeof(buf), "%04lld-%02lld-%02lld", y, m, day);
		return buf;
	}

	bool SplitId(std::string_view a_text, std::string& a_plugin, unsigned& a_id)
	{
		const auto colon = a_text.find(':');
		a_plugin = colon == std::string_view::npos ? std::string{} : std::string(a_text.substr(0, colon));
		const auto hex = colon == std::string_view::npos ? a_text : a_text.substr(colon + 1);
		if (hex.empty() || hex.size() > 8 || (colon != std::string_view::npos && a_plugin.empty())) return false;
		unsigned v = 0;
		for (const char ch : hex) {
			const int d = ch >= '0' && ch <= '9' ? ch - '0' : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10 : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10 : -1;
			if (d < 0) return false;
			v = v * 16 + unsigned(d);
		}
		a_id = v;
		return true;
	}

	const char* TypeName(const std::string& a_type)
	{
		struct Name
		{
			const char *type, *zh, *en;
		};
		static constexpr Name kNames[] = {
			{ "bar", "酒吧", "Bars" }, { "food", "餐饮", "Food" }, { "cafe", "咖啡茶饮", "Coffee & tea" }, { "club", "夜店", "Clubs" },
			{ "general", "杂货", "General goods" }, { "weapons", "武器", "Weapons" }, { "armor", "护甲宇航服", "Armor & spacesuits" },
			{ "clothing", "服饰", "Clothing" }, { "medical", "医疗", "Medical" }, { "ship", "造船厂", "Staryards" }, { "trade", "贸易", "Trade" },
			{ "books", "书店", "Books" }, { "curios", "古玩", "Curios" }, { "minerals", "矿石", "Minerals" }, { "drugs", "药品", "Pharmacy" },
			{ "hotel", "住宿", "Lodging" }, { "casino", "娱乐", "Entertainment" }, { "", "其他", "Other" },
		};
		for (const auto& n : kNames) {
			if (a_type == n.type || !*n.type) return Lang::Pick(n.zh, n.en);
		}
		return "";
	}

	int TypeIcon(const std::string& a_type)
	{
		if (a_type == "bar" || a_type == "club" || a_type == "food" || a_type == "cafe" || a_type == "hotel" || a_type == "casino") return 0xE7FC;
		if (a_type == "medical" || a_type == "drugs") return 0xE95E;
		if (a_type == "ship") return 0xE709;
		if (a_type == "weapons" || a_type == "armor") return 0xE7C1;
		if (a_type == "books") return 0xE736;
		return 0xE719;
	}
}
