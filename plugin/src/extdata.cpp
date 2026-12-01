// StarPhoneAPI game side: Fetch answers, Actions, topics (see extdata.h).

#include "pch.h"
#include "extdata.h"

#include "gallery.h"
#include "lang.h"
#include "ledger.h"
#include "quests.h"
#include "ssnn.h"
#include "stats.h"
#include "ui.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace
{
	using json = nlohmann::json;
	using clock = std::chrono::steady_clock;
	namespace fs = std::filesystem;

	constexpr int kBuildsPerTick = 3;  // uncached fetch keys built per frame; the rest wait for the next frames

	std::string Hex8(std::uint32_t a_v)
	{
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%08X", a_v);
		return buf;
	}

	std::uint32_t HexArg(const std::string& a_s) { return std::uint32_t(std::strtoul(a_s.c_str(), nullptr, 16)); }

	std::string Dump(const json& a_j) { return a_j.dump(-1, ' ', false, json::error_handler_t::replace); }

	// ---- answers cached per key: every app asking within the time gets the same build ----
	struct Cached
	{
		clock::time_point until;
		bool              ok = false;
		std::string       text;
	};
	std::map<std::string, Cached> g_cache;
	std::deque<Ui::ExtRequest>    g_pending;  // fetches waiting for a build

	int TtlMs(const std::string& a_key)
	{
		if (a_key.rfind("nearby", 0) == 0) return 250;
		if (a_key == "outposts" || a_key == "photos") return 3000;
		if (a_key == "planet") return 5000;
		return 1000;
	}

	void Reply(const Ui::ExtRequest& a_req, int a_type, bool a_ok, const std::string& a_text)
	{
		for (const auto& [app, tag] : a_req.to) Ui::ExtAnswer(a_type, app, tag, a_ok, a_text);
	}

	json Rows(const std::vector<Ui::InfoRow>& a_rows)
	{
		json out = json::array();
		for (const auto& r : a_rows) {
			json j{ { "label", r.label }, { "value", r.value } };
			if (r.fraction >= 0) j["bar"] = r.fraction;
			if (r.header) j["header"] = true;
			out.push_back(std::move(j));
		}
		return out;
	}

	// a live SolNet page as rows (headings, label / value pairs, texts)
	json BlockRows(const std::vector<Web::Block>& a_blocks)
	{
		json out = json::array();
		for (const auto& b : a_blocks) {
			switch (b.kind) {
			case Web::Kind::kHeading: out.push_back({ { "label", b.text.Get() }, { "header", true } }); break;
			case Web::Kind::kPair: {
				json j{ { "label", b.text.Get() }, { "value", b.value.Get() } };
				if (b.fraction >= 0) j["bar"] = b.fraction;
				out.push_back(std::move(j));
				break;
			}
			case Web::Kind::kParagraph:
			case Web::Kind::kNote:
				out.push_back({ { "text", b.text.Get() } });
				break;
			default: break;
			}
		}
		return out;
	}

	// ---- book text: the game's localized strings (.dlstrings), read on a worker thread ----
	struct StringsFile
	{
		std::vector<char>                            data;
		std::unordered_map<std::uint32_t, std::uint32_t> offsets;  // string ID -> offset into data
		std::size_t                                  start = 0;    // where string data begins
		clock::time_point                            used;
	};
	std::mutex                                          g_bookLock;  // everything below
	std::map<std::string, std::shared_ptr<StringsFile>> g_strings;   // by file ("starfield_en.dlstrings")
	std::map<std::string, std::string>                  g_books;     // "<lang>|<book id>" -> answer JSON
	std::map<std::string, std::vector<std::pair<int, std::string>>> g_bookWait;  // same key -> (app, tag) waiting

	// the plugin that holds a form's description: TESForm::GetDescriptionOwnerFile (virtual 0x21, from CommonLibSF;
	// not checked in Ghidra), guarded, and its result accepted only if it looks like a plugin file name
	bool OwnerFileSeh(const RE::TESForm* a_form, char* a_buf, std::size_t a_size)
	{
		__try {
			const auto* file = a_form->GetDescriptionOwnerFile();
			if (!file) return false;
			std::size_t i = 0;
			for (; i + 1 < a_size && file->fileName[i]; ++i) a_buf[i] = file->fileName[i];
			a_buf[i] = 0;
			return i > 4;
		} __except (1) {
			return false;
		}
	}

	std::string OwnerFile(const RE::TESForm* a_form)
	{
		char buf[264] = {};
		if (OwnerFileSeh(a_form, buf, sizeof(buf))) {
			std::string name(buf);
			std::string low = name;
			for (auto& ch : low) ch = char(std::tolower(static_cast<unsigned char>(ch)));
			if (low.size() > 4 && (low.ends_with(".esm") || low.ends_with(".esp") || low.ends_with(".esl"))) return name;
		}
		return (a_form->GetFormID() >> 24) == 0 ? "Starfield.esm" : "";
	}

	// the strings file of a plugin in a language: loose Data\Strings first, then "<plugin> - Localization.ba2", then
	// the game's own archive (worker thread, g_bookLock held)
	std::shared_ptr<StringsFile> Strings(const std::string& a_plugin, const std::string& a_lang, std::string& a_err)
	{
		// a plugin file name ("Foo.esm"): its stem by hand (path::string() throws for names outside the code page)
		const auto  dot = a_plugin.rfind('.');
		std::string stem = dot == std::string::npos || dot == 0 ? a_plugin : a_plugin.substr(0, dot);
		std::string low = stem;
		for (auto& ch : low) ch = char(std::tolower(static_cast<unsigned char>(ch)));
		const std::string file = low + "_" + a_lang + ".dlstrings";
		if (auto it = g_strings.find(file); it != g_strings.end()) {
			it->second->used = clock::now();
			return it->second;
		}
		std::vector<char> data;
		auto              u8path = [](const std::string& a_u8) { return fs::path(std::u8string(a_u8.begin(), a_u8.end())); };
		std::ifstream     loose(fs::path("Data") / "Strings" / u8path(file), std::ios::binary);
		if (loose) {
			data.assign(std::istreambuf_iterator<char>(loose), std::istreambuf_iterator<char>());
		} else {
			const fs::path archives[] = { fs::path("Data") / u8path(stem + " - Localization.ba2"), fs::path("Data") / "Starfield - Localization.ba2" };
			bool           found = false;
			for (const auto& ba2 : archives) {
				std::error_code ec;
				if (!fs::exists(ba2, ec)) continue;
				if (Ssnn::ReadArchive(ba2, "strings/" + file, data, a_err)) {
					found = true;
					break;
				}
			}
			if (!found) {
				if (a_err.empty()) a_err = file + " not found";
				return nullptr;
			}
		}
		if (data.size() < 8) {
			a_err = file + " is too short";
			return nullptr;
		}
		auto        sf = std::make_shared<StringsFile>();
		std::uint32_t count = 0;
		std::memcpy(&count, data.data(), 4);
		sf->start = 8 + std::size_t(count) * 8;
		if (sf->start > data.size()) {
			a_err = file + " is damaged";
			return nullptr;
		}
		sf->offsets.reserve(count);
		for (std::uint32_t i = 0; i < count; ++i) {
			std::uint32_t id = 0, off = 0;
			std::memcpy(&id, data.data() + 8 + std::size_t(i) * 8, 4);
			std::memcpy(&off, data.data() + 12 + std::size_t(i) * 8, 4);
			sf->offsets.emplace(id, off);
		}
		sf->data = std::move(data);
		sf->used = clock::now();
		g_strings[file] = sf;
		return sf;
	}

	bool Lookup(const StringsFile& a_sf, std::uint32_t a_id, std::string& a_out)
	{
		const auto it = a_sf.offsets.find(a_id);
		if (it == a_sf.offsets.end()) return false;
		const std::size_t at = a_sf.start + it->second;
		if (at + 4 > a_sf.data.size()) return false;
		std::uint32_t len = 0;
		std::memcpy(&len, a_sf.data.data() + at, 4);
		if (at + 4 + len > a_sf.data.size()) return false;
		a_out.assign(a_sf.data.data() + at + 4, len);
		while (!a_out.empty() && a_out.back() == '\0') a_out.pop_back();
		return true;
	}

	// book markup -> plain pages: tags dropped (<p>, <br> become line breaks), <Alias=Player> -> the player's name,
	// other aliases (only known inside their quest) -> "…", entities decoded, "[pagebreak]" splits pages
	std::vector<std::string> CleanBook(const std::string& a_text, const std::string& a_player)
	{
		std::vector<std::string> pages(1);
		auto lower = [](std::string s) {
			for (auto& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
			return s;
		};
		for (std::size_t i = 0; i < a_text.size();) {
			const char ch = a_text[i];
			if (ch == '[' && lower(a_text.substr(i, 11)) == "[pagebreak]") {
				pages.emplace_back();
				i += 11;
				continue;
			}
			if (ch == '<') {
				const auto end = a_text.find('>', i);
				if (end == std::string::npos) break;
				const auto tag = lower(a_text.substr(i + 1, end - i - 1));
				if (tag.rfind("alias", 0) == 0 || tag.rfind("global", 0) == 0 || tag.rfind("token", 0) == 0 || tag.rfind("relationshipname", 0) == 0) {
					pages.back() += tag.find("player") != std::string::npos ? a_player : "…";
				} else if (tag == "br" || tag == "br/" || tag == "br /" || tag == "/p" || tag.rfind("p ", 0) == 0 || tag == "p") {
					if (!pages.back().empty() && pages.back().back() != '\n') pages.back() += '\n';
				}
				i = end + 1;
				continue;
			}
			if (ch == '&') {
				static const std::pair<const char*, const char*> kEnt[] = { { "&lt;", "<" }, { "&gt;", ">" }, { "&amp;", "&" }, { "&quot;", "\"" },
					{ "&apos;", "'" }, { "&nbsp;", " " } };
				bool done = false;
				for (const auto& [e, r] : kEnt) {
					if (a_text.compare(i, std::strlen(e), e) == 0) {
						pages.back() += r;
						i += std::strlen(e);
						done = true;
						break;
					}
				}
				if (done) continue;
			}
			if (ch != '\r') pages.back() += ch;
			++i;
		}
		// trim, at most one empty line in a row, drop empty pages
		std::vector<std::string> out;
		for (auto& p : pages) {
			std::string t;
			int         nl = 0;
			for (char c : p) {
				if (c == '\n') {
					if (++nl <= 2 && !t.empty()) t += c;
				} else {
					nl = 0;
					t += c;
				}
			}
			while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
			if (!t.empty()) out.push_back(std::move(t));
		}
		return out;
	}

	// the strings language for the game's text ("ru" etc. replace the English files)
	std::string StringsLang()
	{
		const auto code = Lang::GameCode();
		static const std::set<std::string> kGame = { "en", "de", "es", "fr", "it", "ja", "pl", "ptbr", "zhhans" };
		return kGame.contains(code) ? code : std::string("en");
	}

	void BookWorker(std::string a_key, std::string a_plugin, std::uint32_t a_descId, std::string a_lang, std::uint32_t a_id, std::string a_name,
		std::string a_player)
	{
		std::string answer, err, raw;
		bool        ok = false;
		// a worker thread: an exception leaving it (a damaged strings file or archive, a file name the system code
		// page cannot spell) would end the game. The askers are answered either way.
		try {
			{
				std::lock_guard lk(g_bookLock);
				auto            sf = Strings(a_plugin, a_lang, err);
				if (sf && !Lookup(*sf, a_descId, raw)) err = "text " + Hex8(a_descId) + " not in the strings of " + a_plugin;
			}
			if (err.empty()) {
				json pages = json::array();
				for (auto& p : CleanBook(raw, a_player)) pages.push_back(std::move(p));
				answer = Dump({ { "id", Hex8(a_id) }, { "name", a_name }, { "pages", std::move(pages) } });
				ok = true;
			} else {
				answer = err;
			}
		} catch (const std::exception& e) {
			ok = false;
			err = answer = std::string("cannot read this book's text: ") + e.what();
		}
		std::vector<std::pair<int, std::string>> waiting;
		{
			std::lock_guard lk(g_bookLock);
			if (ok) g_books[a_key] = answer;
			waiting = std::move(g_bookWait[a_key]);
			g_bookWait.erase(a_key);
		}
		REX::INFO("extdata: book {:08X} ({}, text {:08X}, {}): {}", a_id, a_plugin, a_descId, a_lang, ok ? "read" : err);
		for (const auto& [app, tag] : waiting) Ui::ExtAnswer(Ui::kExtFetch, app, tag, ok, answer);
	}

	// "book:<id>": answered now from the cache, else by the worker later; false = answered with an error now
	void FetchBook(const Ui::ExtRequest& a_req)
	{
		const auto  id = HexArg(a_req.key.substr(5));
		const auto* form = id ? RE::TESForm::LookupByID(id) : nullptr;
		if (!form || *reinterpret_cast<const std::uint8_t*>(reinterpret_cast<const std::uint8_t*>(form) + 0x2E) != 0x17) {
			Reply(a_req, Ui::kExtFetch, false, "not a book");
			return;
		}
		const auto lang = StringsLang();
		const auto key = lang + "|" + Hex8(id);
		{
			std::lock_guard lk(g_bookLock);
			if (const auto it = g_books.find(key); it != g_books.end()) {
				Reply(a_req, Ui::kExtFetch, true, it->second);
				return;
			}
			auto&      wait = g_bookWait[key];
			const bool busy = !wait.empty();
			wait.insert(wait.end(), a_req.to.begin(), a_req.to.end());
			if (busy) return;  // the worker for this book answers everyone
		}
		// TESDescription at BOOK +0x138, its BGSLocalizedStringDL id at +0x10
		const auto descId = *reinterpret_cast<const std::uint32_t*>(reinterpret_cast<const std::uint8_t*>(form) + 0x148);
		const auto plugin = OwnerFile(form);
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("extdata: first book {:08X} text id {:08X} owner '{}'", id, descId, plugin);
		}
		auto vars = Stats::WebVars();
		if (plugin.empty() || descId == 0) {
			std::vector<std::pair<int, std::string>> waiting;
			{
				std::lock_guard lk(g_bookLock);
				waiting = std::move(g_bookWait[key]);
				g_bookWait.erase(key);
			}
			for (const auto& [app, tag] : waiting) Ui::ExtAnswer(Ui::kExtFetch, app, tag, false, "this book's text is not localized (a mod book)");
			return;
		}
		std::thread(BookWorker, key, plugin, descId, lang, id, Stats::FormName(id), vars["name"]).detach();
	}

	// photo list (disk scan) on a worker thread
	std::mutex g_photoLock;
	bool       g_photoBusy = false;
	std::vector<std::pair<int, std::string>> g_photoWait;

	void FetchPhotos(const Ui::ExtRequest& a_req)
	{
		{
			std::lock_guard lk(g_photoLock);
			g_photoWait.insert(g_photoWait.end(), a_req.to.begin(), a_req.to.end());
			if (g_photoBusy) return;
			g_photoBusy = true;
		}
		std::thread([]() {
			json list = json::array();
			for (const auto& p : Gallery::List()) {
				if (list.size() >= 300) break;
				const auto u8 = fs::path(p.path).u8string();
				json       j{ { "path", std::string(u8.begin(), u8.end()) }, { "source", p.source == Gallery::Source::kPhone ? "phone" : "photo_mode" },
					      { "taken", p.caption }, { "place", Gallery::PlaceTitle(p.geo) }, { "date", p.geo.date } };
				if (p.geo.gps) j["lat"] = p.geo.lat, j["lon"] = p.geo.lon;
				list.push_back(std::move(j));
			}
			const auto text = Dump(list);
			std::vector<std::pair<int, std::string>> waiting;
			{
				std::lock_guard lk(g_photoLock);
				waiting.swap(g_photoWait);
				g_photoBusy = false;
			}
			for (const auto& [app, tag] : waiting) Ui::ExtAnswer(Ui::kExtFetch, app, tag, true, text);
		}).detach();
	}

	std::uint8_t TypeOf(const std::string& a_code)
	{
		static const std::pair<const char*, std::uint8_t> kTypes[] = { { "BOOK", 0x17 }, { "ARMO", 0x22 }, { "MISC", 0x28 }, { "WEAP", 0x30 },
			{ "AMMO", 0x31 }, { "KEYM", 0x35 }, { "ALCH", 0x36 } };
		for (const auto& [code, type] : kTypes) {
			if (a_code == code) return type;
		}
		return 0xFF;  // unknown: nothing matches
	}

	// build a (synchronous) fetch answer on the game thread
	bool Build(const std::string& a_key, std::string& a_out)
	{
		if (a_key == "character") {
			auto v = Stats::WebVars();
			a_out = Dump({ { "name", v["name"] }, { "level", v["level"] }, { "credits", Stats::PlayerCredits() }, { "rows", Rows(Stats::Character()) } });
			return true;
		}
		if (a_key == "ship") {
			a_out = Dump({ { "rows", Rows(Stats::Ship()) } });
			return true;
		}
		if (a_key == "location") {
			const auto g = Gallery::CurrentGeo();
			json       j{ { "system", g.system }, { "planet", g.planet }, { "place", g.place }, { "gps", g.gps }, { "location_id", Hex8(Stats::CurrentLocationId()) },
				      { "rows", Rows(Stats::Location()) } };
			if (g.gps) j["lat"] = g.lat, j["lon"] = g.lon;
			a_out = Dump(j);
			return true;
		}
		if (a_key == "planet") {
			a_out = Dump({ { "rows", BlockRows(Stats::Planet()) } });
			return true;
		}
		if (a_key == "quests" || a_key.rfind("quest:", 0) == 0) {
			const bool one = a_key != "quests";
			const auto want = one ? HexArg(a_key.substr(6)) : 0u;
			json       list = json::array();
			for (const auto& q : Quests::CollectActive(60)) {
				if (one && q.formID != want) continue;
				json j{ { "id", Hex8(q.formID) }, { "name", q.name }, { "group", q.group }, { "tracked", q.tracked }, { "objectives", q.objectives } };
				if (one) {
					json d = json::array();
					for (const auto& o : q.details) d.push_back({ { "text", o.text }, { "state", o.state == 2 ? "done" : o.state == 3 ? "failed" : "active" } });
					j["details"] = std::move(d);
					a_out = Dump(j);
					return true;
				}
				list.push_back(std::move(j));
			}
			if (one) {
				a_out = "quest not active";
				return false;
			}
			a_out = Dump(list);
			return true;
		}
		if (a_key == "crew") {
			json list = json::array();
			for (const auto& c : Stats::Contacts()) {
				json j{ { "id", Hex8(c.formID) }, { "name", c.name }, { "where", c.where }, { "dead", c.dead } };
				if (c.distance >= 0) j["distance"] = c.distance;
				list.push_back(std::move(j));
			}
			a_out = Dump(list);
			return true;
		}
		if (a_key == "outposts") {
			a_out = Dump({ { "rows", Rows(Stats::Outposts()) } });
			return true;
		}
		if (a_key == "nearby" || a_key.rfind("nearby:", 0) == 0) {
			const float range = a_key == "nearby" ? 100.0f : std::clamp(float(std::atof(a_key.c_str() + 7)), 5.0f, 500.0f);
			static const char* const kKinds[] = { "neutral", "hostile", "crew", "dead" };
			json                     list = json::array();
			for (const auto& b : Stats::Radar(range)) {
				list.push_back({ { "name", b.name }, { "right", b.right }, { "forward", b.forward }, { "distance", b.distance },
					{ "kind", kKinds[std::clamp(b.kind, 0, 3)] } });
			}
			a_out = Dump(list);
			return true;
		}
		if (a_key == "bank" || a_key.rfind("ledger:", 0) == 0) {
			if (!Ledger::IsOpen()) {
				a_out = "no character loaded";
				return false;
			}
			if (a_key == "bank") {
				const auto t = Ledger::Sum();
				a_out = Dump({ { "credits", Stats::PlayerCredits() }, { "in", t.in }, { "out", t.out }, { "entries", t.count } });
				return true;
			}
			const auto page = std::size_t(std::max(0, std::atoi(a_key.c_str() + 7)));
			json       list = json::array();
			for (const auto& e : Ledger::Recent(page * 30, 30)) {
				list.push_back({ { "delta", e.delta }, { "balance", e.balance }, { "date", e.date }, { "place", e.place }, { "what", e.what }, { "load", e.load } });
			}
			a_out = Dump(list);
			return true;
		}
		if (a_key == "inventory" || a_key.rfind("inventory:", 0) == 0) {
			const std::uint8_t type = a_key == "inventory" ? 0 : TypeOf(a_key.substr(10));
			json               list = json::array();
			if (type != 0xFF) {
				for (const auto& it : Stats::Items(type)) {
					if (it.formID == 0x0000000F) continue;  // credits: see "character" / "bank"
					list.push_back({ { "id", Hex8(it.formID) }, { "name", Stats::FormName(it.formID) }, { "type", Stats::TypeCode(it.type) },
						{ "count", it.count }, { "quest", it.quest } });
				}
			}
			static bool logged = false;
			if (!logged && type == 0x17) {
				logged = true;
				REX::INFO("extdata: first book list: {} books", list.size());
			}
			a_out = Dump(list);
			return true;
		}
		a_out = "unknown key";
		return false;
	}

	void Fetch(const Ui::ExtRequest& a_req, int& a_budget)
	{
		const auto now = clock::now();
		if (const auto it = g_cache.find(a_req.key); it != g_cache.end() && now < it->second.until) {
			Reply(a_req, Ui::kExtFetch, it->second.ok, it->second.text);
			return;
		}
		if (a_req.key.rfind("book:", 0) == 0) return FetchBook(a_req);
		if (a_req.key == "photos") return FetchPhotos(a_req);
		if (a_budget <= 0) {
			g_pending.push_back(a_req);
			return;
		}
		--a_budget;
		Cached c;
		c.ok = Build(a_req.key, c.text);
		c.until = now + std::chrono::milliseconds(TtlMs(a_req.key));
		Reply(a_req, Ui::kExtFetch, c.ok, c.text);
		g_cache[a_req.key] = std::move(c);
	}

	// ---- actions (sensitive ones were allowed by the player in apps/ext.cpp) ----
	bool IsItemType(std::uint8_t a_type) { return a_type == 0x17 || a_type == 0x22 || a_type == 0x28 || a_type == 0x30 || a_type == 0x31 || a_type == 0x36; }

	void Act(const Ui::ExtRequest& a_req)
	{
		const auto args = json::parse(a_req.args, nullptr, false);
		auto       num = [&](const char* a_key, long long a_default) {
            const auto it = args.find(a_key);
            return it != args.end() && it->is_number() ? it->get<long long>() : a_default;
		};
		auto str = [&](const char* a_key) {
			const auto it = args.find(a_key);
			return it != args.end() && it->is_string() ? it->get<std::string>() : std::string{};
		};
		bool        ok = false;
		std::string result;
		const auto& a = a_req.key;
		if (a == "track_quest") {
			const auto it = args.find("on");
			ok = Quests::SetTracked(HexArg(str("id")), it == args.end() || (it->is_boolean() && it->get<bool>()));
			result = ok ? "{}" : "not an active quest";
		} else if (a == "call_companion") {
			const auto id = HexArg(str("id"));
			const auto crew = Stats::Contacts();
			const bool known = std::any_of(crew.begin(), crew.end(), [&](const Ui::Contact& c) { return c.formID == id && !c.dead; });
			ok = known && Stats::Summon(id);
			result = ok ? "{}" : known ? "could not call" : "not a living crew member";
		} else if (a == "pay") {
			const long long amount = num("amount", 0);
			if (amount == 0 || amount > 1000000 || amount < -1000000) {
				result = "amount must be -1000000 .. 1000000, not 0";
			} else if (amount < 0 && Stats::PlayerCredits() < -amount) {
				result = "not enough credits";
			} else {
				Stats::Console(std::string("player.") + (amount > 0 ? "additem" : "removeitem") + " 0000000F " + std::to_string(amount > 0 ? amount : -amount));
				ok = true;
				result = Dump({ { "credits", Stats::PlayerCredits() } });
			}
		} else if (a == "give_item" || a == "take_item") {
			const auto  id = HexArg(str("id"));
			const auto  count = num("count", 1);
			const auto* form = id ? RE::TESForm::LookupByID(id) : nullptr;
			const auto  type = form ? *reinterpret_cast<const std::uint8_t*>(reinterpret_cast<const std::uint8_t*>(form) + 0x2E) : std::uint8_t(0);
			if (!form || !IsItemType(type) || id == 0x0000000F) {
				result = "not an item (credits: use pay)";
			} else if (count < 1 || count > 1000) {
				result = "count must be 1 .. 1000";
			} else {
				int have = 0;
				if (a == "take_item") {
					for (const auto& it : Stats::Items(type)) {
						if (it.formID == id) have = it.count - (it.quest ? it.count : 0);
					}
				}
				if (a == "take_item" && have < count) {
					result = "the player does not have that many (quest items are left alone)";
				} else {
					Stats::Console(std::string("player.") + (a == "give_item" ? "additem " : "removeitem ") + Hex8(id) + " " + std::to_string(count));
					ok = true;
					result = "{}";
				}
			}
		} else {
			result = "unknown action";
		}
		REX::INFO("app api: '{}' {} {} -> {}", a_req.appId, a, a_req.args, ok ? "done" : result);
		Reply(a_req, Ui::kExtAction, ok, result);
	}

	// ---- topics: checked only while subscribed ----
	struct TopicState
	{
		clock::time_point                    next{};
		bool                                 primed = false;
		std::uint32_t                        location = 0;
		int                                  weapon = -1;
		int                                  credits = -1;
		std::unordered_map<std::uint32_t, int> items;
	};
	TopicState g_topics;

	void Topics()
	{
		const auto now = clock::now();
		if (now < g_topics.next) return;
		g_topics.next = now + std::chrono::milliseconds(250);
		static int slow = 0;
		const bool second = ++slow % 4 == 0;  // the costlier checks once a second
		const auto topics = Ui::ExtTopics();
		if (topics.empty()) {
			g_topics = {};
			g_topics.next = now + std::chrono::milliseconds(250);
			return;
		}
		auto has = [&](const char* a_t) { return std::find(topics.begin(), topics.end(), a_t) != topics.end(); };
		if (has("location_change") && second) {
			const auto id = Stats::CurrentLocationId();
			if (g_topics.primed && id != g_topics.location) {
				const auto g = Gallery::CurrentGeo();
				Ui::ExtPublish("location_change", Dump({ { "location_id", Hex8(id) }, { "system", g.system }, { "planet", g.planet }, { "place", g.place } }));
			}
			g_topics.location = id;
		}
		if (has("weapon_drawn")) {
			const int w = Stats::WeaponState() == 3 ? 1 : 0;
			if (g_topics.weapon >= 0 && w != g_topics.weapon) Ui::ExtPublish("weapon_drawn", Dump({ { "drawn", w == 1 } }));
			g_topics.weapon = w;
		}
		if (has("credits_change") && second) {
			const int c = int(Stats::PlayerCredits());
			if (g_topics.credits >= 0 && c != g_topics.credits) Ui::ExtPublish("credits_change", Dump({ { "credits", c }, { "delta", c - g_topics.credits } }));
			g_topics.credits = c;
		}
		if (has("item_added") && second) {
			std::unordered_map<std::uint32_t, int> now2;
			json                                   added = json::array();
			for (const auto& it : Stats::Items(0)) {
				if (it.formID == 0x0000000F) continue;
				now2[it.formID] = it.count;
				const auto before = g_topics.items.find(it.formID);
				const int  delta = it.count - (before == g_topics.items.end() ? 0 : before->second);
				if (g_topics.primed && delta > 0) {
					added.push_back({ { "id", Hex8(it.formID) }, { "name", Stats::FormName(it.formID) }, { "type", Stats::TypeCode(it.type) }, { "count", delta } });
				}
			}
			g_topics.items = std::move(now2);
			if (!added.empty() && added.size() <= 50) Ui::ExtPublish("item_added", Dump(added));  // more at once: a container moved
		}
		if (second) g_topics.primed = true;
	}
}

namespace ExtData
{
	void Tick()
	{
		int  budget = kBuildsPerTick;
		auto reqs = Ui::ExtTakeRequests();
		// waiting builds first, in order
		std::deque<Ui::ExtRequest> waiting;
		waiting.swap(g_pending);
		for (auto& r : waiting) Fetch(r, budget);
		for (auto& r : reqs) {
			if (r.action) Act(r);
			else Fetch(r, budget);
		}
		Topics();
		// forget old answers and strings files (few keys; once in a while)
		static auto nextSweep = clock::now();
		if (clock::now() >= nextSweep) {
			nextSweep = clock::now() + std::chrono::seconds(30);
			const auto now = clock::now();
			std::erase_if(g_cache, [&](const auto& a_kv) { return now >= a_kv.second.until; });
			std::lock_guard lk(g_bookLock);
			std::erase_if(g_strings, [&](const auto& a_kv) { return now - a_kv.second->used > std::chrono::minutes(2); });
		}
	}

	void QuestChange(int a_kind, const std::string& a_quest, const std::string& a_goal)
	{
		if (!Ui::ExtWants("quest_update")) return;
		static const char* const kKinds[] = { "update", "new", "done", "failed" };
		Ui::ExtPublish("quest_update", Dump({ { "kind", kKinds[std::clamp(a_kind, 0, 3)] }, { "quest", a_quest }, { "goal", a_goal } }));
	}

	void LevelUp(int a_level)
	{
		if (Ui::ExtWants("level_up")) Ui::ExtPublish("level_up", Dump({ { "level", a_level } }));
	}

	void PhotoTaken(const std::string& a_source)
	{
		if (Ui::ExtWants("photo_taken")) Ui::ExtPublish("photo_taken", Dump({ { "source", a_source } }));
	}
}
