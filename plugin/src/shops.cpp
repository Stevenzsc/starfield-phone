// StarSpot game side, Starfield.exe 1.16.244. Natives and layouts (also used by stats.cpp, see its header):
//   TESObjectREFR      +0x8C position, +0xB0 parent cell, +0xA0 inventory list (null when not loaded)
//   BGSLocation        +0xC0 parent location
//   ProcessLists       ID 937584 (pointer): +0x60 u32 count, +0x68 u32* high-process actor handles
//   handle -> ref      ID 35638 (ref** out, const u32*), released with ID 38742
//   Actor.IsDead       ID 116726 bool (vm, stack, actor)
//   Actor.IsHostileToActor ID 116842 bool (vm, stack, actor, target)
//   GetCurrentLocation ID 63412  BGSLocation* (ref)
//   Actor.GetGoldAmount ID 116821 int (vm, stack, ref): adds the ref's credit stacks (any reference with an inventory)
//   Quest stage done   ID 68530  bool (quest, u16)
//   Debug.Notification ID 117311 (vm, stack, unused, BSFixedString*)
// Other plugins' form IDs ("MyMod.esm:000801") are resolved through TESDataHandler's compiled file collection
// (CommonLibSF layout, +0x1580; read under SEH and only trusted when Starfield.esm is found there as full file 0).

#include "pch.h"
#include "shops.h"

#include "apps/apps.h"
#include "hudcard.h"
#include "lang.h"
#include "os/svc/settings.h"
#include "reviews.h"
#include "stats.h"
#include "ui.h"

#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>

namespace
{
	constexpr REL::ID kProcessLists{ 937584 };
	constexpr REL::ID kLookupHandle{ 35638 };
	constexpr REL::ID kReleaseRef{ 38742 };
	constexpr REL::ID kIsDead{ 116726 };
	constexpr REL::ID kIsHostile{ 116842 };
	constexpr REL::ID kGetCurrentLocation{ 63412 };
	constexpr REL::ID kGetGoldAmount{ 116821 };
	constexpr REL::ID kIsStageDone{ 68530 };
	constexpr REL::ID kNotification{ 117311 };

	constexpr std::uint8_t kTypeACHR = 0x4B;
	constexpr std::uint8_t kTypeQUST = 0x5B;
	constexpr float        kInShop = 12.0f;     // metres from a merchant in the same cell
	constexpr float        kStayInShop = 20.0f;  // ... to stay recognised once in
	constexpr float        kNear = 250.0f;      // a loaded merchant this close: the shop is "near"
	constexpr float        kCrimeRange = 30.0f;  // the people around the player a crime is told from

	template <class T>
	T At(const void* a_base, std::ptrdiff_t a_off)
	{
		return *reinterpret_cast<const T*>(reinterpret_cast<std::uintptr_t>(a_base) + a_off);
	}

	struct Pos
	{
		float x, y, z;
	};
	Pos   PosOf(const void* a_ref) { return { At<float>(a_ref, 0x8C), At<float>(a_ref, 0x90), At<float>(a_ref, 0x94) }; }
	float Distance(const Pos& a, const Pos& b)
	{
		const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}
	std::uint32_t FormID(const void* a_form) { return a_form ? reinterpret_cast<const RE::TESForm*>(a_form)->GetFormID() : 0; }
	void*         Player() { return RE::PlayerCharacter::GetSingleton(); }

	struct RefPtr
	{
		void* ref = nullptr;
		explicit RefPtr(std::uint32_t a_handle)
		{
			using fn_t = void** (*)(void**, const std::uint32_t*);
			reinterpret_cast<fn_t>(kLookupHandle.address())(&ref, &a_handle);
		}
		~RefPtr()
		{
			if (ref) {
				using fn_t = void (*)(void*);
				reinterpret_cast<fn_t>(kReleaseRef.address())(ref);
			}
		}
		RefPtr(const RefPtr&) = delete;
		RefPtr& operator=(const RefPtr&) = delete;
	};

	std::vector<std::uint32_t> HighActors()
	{
		std::vector<std::uint32_t> out;
		const auto* pl = *reinterpret_cast<const std::uint8_t* const*>(kProcessLists.address());
		if (!pl) return out;
		const auto  n = At<std::uint32_t>(pl, 0x60);
		const auto* h = At<const std::uint32_t*>(pl, 0x68);
		for (std::uint32_t i = 0; h && i < n && i < 4096; ++i) out.push_back(h[i]);
		return out;
	}

	bool IsDead(void* a_actor)
	{
		using fn_t = bool (*)(void*, std::uint32_t, void*);
		return reinterpret_cast<fn_t>(kIsDead.address())(nullptr, 0, a_actor);
	}

	bool IsHostile(void* a_actor, void* a_target)
	{
		using fn_t = bool (*)(void*, std::uint32_t, void*, void*);
		return reinterpret_cast<fn_t>(kIsHostile.address())(nullptr, 0, a_actor, a_target);
	}

	// Form.HasKeyword (ID 117988): bool (vm, stack, form, keyword); the VM is only used to report a None keyword
	bool HasKeyword(void* a_form, std::uint32_t a_keyword)
	{
		auto* kw = RE::TESForm::LookupByID(a_keyword);
		if (!a_form || !kw) return false;
		using fn_t = bool (*)(void*, std::uint32_t, void*, void*);
		return reinterpret_cast<fn_t>(REL::ID(117988).address())(nullptr, 0, a_form, kw);
	}

	// a location that covers a whole planet, moon, orbit or star system (Starfield.esm LocType keywords: Planet 000014A0,
	// Moon 00016010, StarSystem 0000149F, Orbit 00016504, Surface 00016503, MajorOrbital 00070A54): a shop's area stops
	// below it, so the wilds of Jemison are not "near" New Atlantis
	bool WideLocation(void* a_loc)
	{
		for (const std::uint32_t kw : { 0x000014A0u, 0x00016010u, 0x0000149Fu, 0x00016504u, 0x00016503u, 0x00070A54u }) {
			if (HasKeyword(a_loc, kw)) return true;
		}
		return false;
	}

	// the shop's location and its parents up to (without) the first wide one
	std::vector<std::uint32_t> ShopArea(void* a_loc)
	{
		std::vector<std::uint32_t> out;
		for (int i = 0; a_loc && i < 12 && !WideLocation(a_loc); ++i, a_loc = At<void*>(a_loc, 0xC0)) out.push_back(FormID(a_loc));
		return out;
	}

	// the reference's location and its parents (form IDs)
	std::vector<std::uint32_t> LocationChain(void* a_loc)
	{
		std::vector<std::uint32_t> out;
		for (int i = 0; a_loc && i < 12; ++i, a_loc = At<void*>(a_loc, 0xC0)) out.push_back(FormID(a_loc));
		return out;
	}

	// ---- other plugins' form IDs ----
	struct FileSlot
	{
		char          name[64];
		std::uint8_t  kind;  // 0 full, 1 medium, 2 small
		std::uint16_t index;
	};

	int ReadFilesSeh(FileSlot* a_out, int a_max)
	{
		__try {
			auto* dh = RE::TESDataHandler::GetSingleton();
			if (!dh) return 0;
			int                                     n = 0;
			const RE::BSTArray<RE::TESFile*>* lists[3] = { &dh->compiledFileCollection.files, &dh->compiledFileCollection.mediumFiles,
				&dh->compiledFileCollection.smallFiles };
			for (std::uint8_t kind = 0; kind < 3; ++kind) {
				const auto& list = *lists[kind];
				const auto  size = list.size();
				if (size > 4096) return -1;
				for (std::uint32_t i = 0; i < size && n < a_max; ++i) {
					const RE::TESFile* f = list[i];
					if (!f) continue;
					auto& s = a_out[n++];
					std::size_t k = 0;
					for (; k + 1 < sizeof(s.name) && f->fileName[k]; ++k) s.name[k] = f->fileName[k];
					s.name[k] = 0;
					s.kind = kind;
					s.index = kind == 0 ? f->fileIndex.fullIndex : kind == 1 ? f->fileIndex.mediumIndex : f->fileIndex.smallIndex;
				}
			}
			return n;
		} __except (1) {
			return -1;
		}
	}

	std::string Lower(std::string a_s)
	{
		for (auto& ch : a_s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
		return a_s;
	}

	std::map<std::string, FileSlot> g_files;  // lower-case file name -> slot (empty: unknown, only Starfield.esm IDs work)

	void ReadFiles()
	{
		static FileSlot slots[2048];
		const int       n = ReadFilesSeh(slots, 2048);
		g_files.clear();
		bool ok = false;
		for (int i = 0; i < n; ++i) {
			const auto low = Lower(slots[i].name);
			if (low == "starfield.esm" && slots[i].kind == 0 && slots[i].index == 0) ok = true;
			g_files[low] = slots[i];
		}
		if (!ok) g_files.clear();
		REX::INFO("starspot: plugin list {} ({} files)", ok ? "read" : "NOT readable: only Starfield.esm IDs work", n);
	}

	// "0022ED89" / "MyMod.esm:000801" -> runtime form ID, 0 when unknown
	std::uint32_t Resolve(const std::string& a_text)
	{
		std::string plugin;
		unsigned    id = 0;
		if (!Reviews::SplitId(a_text, plugin, id)) return 0;
		if (plugin.empty()) return id;
		const auto it = g_files.find(Lower(plugin));
		if (it == g_files.end()) return 0;
		const auto& f = it->second;
		if (f.kind == 0) return (std::uint32_t(f.index) << 24) | (id & 0xFFFFFF);
		if (f.kind == 1) return 0xFD000000u | (std::uint32_t(f.index & 0xFF) << 16) | (id & 0xFFFF);
		return 0xFE000000u | (std::uint32_t(f.index & 0xFFF) << 12) | (id & 0xFFF);
	}

	// ---- shops ----
	struct Place
	{
		std::vector<std::uint32_t> refs, cells;
		std::uint32_t              chest = 0;
		std::set<std::uint32_t>    area;  // the shop's location and its parents below the planet / orbit (ShopArea)
	};
	std::vector<Place>                   g_places;  // by shop index
	std::unordered_map<std::uint32_t, int> g_byRef;   // merchant reference -> shop
	std::unordered_map<std::uint32_t, int> g_byCell;  // cell -> shop, -2 when several shops share it
	std::vector<std::uint32_t>           g_atomQuest;  // per Reviews::Atoms()
	std::vector<std::uint16_t>           g_atomStage;

	int                       g_here = -1;
	std::vector<int>          g_near;
	std::atomic_bool          g_forget{ false };
	std::map<int, std::chrono::steady_clock::time_point> g_lastBanner;

	void Notify(const std::string& a_text)
	{
		RE::BSFixedString text{ a_text.c_str() };
		using fn_t = void (*)(void*, std::uint32_t, void*, const RE::BSFixedString*);
		reinterpret_cast<fn_t>(kNotification.address())(nullptr, 0, nullptr, &text);
	}

	// ---- StarSpot's story for this character (Apps::StarSpotState): <character dir>\starspot.tsv ----
	//   min <minutes played>
	//   G <shop key> <template id, hex> <date> <game hours>   a review written from a template when something happened
	//   W <shop key> <stars> <phrase index> <date> <game hours> <told>
	//                                                 the player's own review; told: its answers announced (1 owner, 2 other)
	//   X <shop key>                                  the shop's merchants are dead
	//   D <merchant reference, hex>                   a merchant found dead
	//   L <event>:<shop key> <game hours>             when that event last wrote a review there
	//   V <shop key> <found> <last> <seen>            game hours of the first and the last visit (-1 none); new ones seen
	//   N <shop key> <date> <game hours>              a review that came in then (in order, oldest first)
	//   B <batches> <game hours> <minutes played>     the reviews' batches so far, the last one's time
	// game hours: days since 1970 (Reviews::DayNumber) * 24 + the hour. The file belongs to the character, not to a
	// save: what is later than the loaded game's time is hidden (an earlier save), and goes once the game goes on
	// from there (Prune). Older files: S lines (visited 1/0), N and G lines without hours (noon of their day).
	struct Story
	{
		std::filesystem::path dir;
		double                minutes = 0;
		double                clock = -1;  // game hours at the last tick: play time counts only while they run
		struct Gen
		{
			std::string   shop;
			std::uint32_t tmpl = 0;
			std::string   date;
			double        hours = 0;
		};
		struct Mine
		{
			std::string shop;
			int         stars = 5, phrase = -1;
			std::string date;
			double      at = -1;  // game hours it was posted
			int         told = 0;
		};
		struct Arrival
		{
			std::string date;
			double      hours = 0;
		};
		struct Shop
		{
			std::vector<Arrival> got;  // the reviews after the first ones, as they came in
			double               found = -1, last = -1;  // game hours of the first and the last visit
			int                  seen = 0;  // of got, how many the player has seen in the app
		};
		std::vector<Gen>              gens;
		std::vector<Mine>             mine;
		std::map<std::string, Shop>   shops;  // by shop key
		std::set<std::string>         closed;
		std::set<std::uint32_t>       dead;
		std::map<std::string, double> last;
		int                           batches = 0;
		double                        batchAt = -1, batchMin = 0;  // the last batch: game hours, minutes played
		double                        hiddenFrom = -1;  // the earliest hidden entry (game hours), -1 none
		bool                          dirty = false;   // to save
		bool                          publish = true;  // to hand to the app
		std::chrono::steady_clock::time_point savedAt{}, tickAt{};
	};
	Story g_story;

	std::mutex               g_cmdLock;
	std::vector<std::string> g_cmds;  // from the app (Shops::Command), applied by StoryTick

	// reviews without conditions: 15% of each shop's show at first (at least 2). A first visit finds the shop and brings
	// 2-3 at once; after that, in batches (3 game days and half an hour played since the last), a few of the shops
	// found get 1-2 more each, oldest first, dated the day they come. Shops not found stay as they are
	constexpr int    kVisitReviews = 2;  // 2 or 3
	constexpr double kBatchHours = 72.0, kBatchMinutes = 30.0;
	constexpr double kSlack = 0.01;  // game hours: later than now + this is hidden

	std::uint32_t Fnv(std::string_view a_s)
	{
		std::uint32_t h = 2166136261u;
		for (const char c : a_s) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
		return h;
	}

	double GameHours()
	{
		auto* cal = RE::Calendar::GetSingleton();
		if (!cal) return 0.0;
		// the GameYear global holds 330 for the year the game shows as 2330 (as Svc::Time)
		const auto year = cal->GetYear() < 1000 ? cal->GetYear() + 2000 : cal->GetYear();
		return double(Reviews::DayNumber(int(year), unsigned(cal->GetMonth()) + 1, unsigned(cal->GetDay()))) * 24.0 + cal->GetHour();
	}

	std::string DateAt(double a_hours) { return Reviews::DateOf((long long)std::floor(a_hours / 24.0)); }

	std::string GameDate() { return RE::Calendar::GetSingleton() ? DateAt(GameHours()) : std::string("2330-01-01"); }

	double NoonOf(const std::string& a_date) { return double(Reviews::DayNumber(a_date)) * 24.0 + 12.0; }

	const std::string& KeyOf(int a_shop) { return Reviews::Shops()[std::size_t(a_shop)].key; }

	bool Found(const Story::Shop& a_s, double a_now) { return a_s.found >= 0 && a_s.found <= a_now + kSlack; }

	// the reviews that came in by a_now (an earlier save: not the later ones)
	int Got(const Story::Shop& a_s, double a_now)
	{
		int n = 0;
		for (const auto& a : a_s.got) n += a.hours <= a_now + kSlack;
		return n;
	}

	// the game went on from an earlier save: what was later than a_now is gone (that other future did not happen)
	void Prune(double a_now)
	{
		const double cut = a_now + kSlack;
		std::size_t  gone = 0;
		for (auto& [key, s] : g_story.shops) {
			const auto before = s.got.size();
			std::erase_if(s.got, [&](const Story::Arrival& a) { return a.hours > cut; });
			gone += before - s.got.size();
			s.seen = std::min(s.seen, int(s.got.size()));
			if (s.found > cut) s.found = s.last = -1, ++gone;
			else if (s.last > cut) s.last = s.found;
		}
		gone += std::erase_if(g_story.gens, [&](const Story::Gen& g) { return g.hours > cut; });
		gone += std::erase_if(g_story.mine, [&](const Story::Mine& m) { return m.at > cut; });
		std::erase_if(g_story.last, [&](const auto& kv) { return kv.second > cut; });
		if (g_story.batchAt > cut) g_story.batchAt = a_now, g_story.batchMin = g_story.minutes;
		g_story.hiddenFrom = -1;
		if (gone) {
			REX::INFO("starspot: the game went on from an earlier save: {} later entries dropped", gone);
			g_story.dirty = g_story.publish = true;
		}
	}

	void StorySave()
	{
		if (g_story.dir.empty()) return;
		std::ofstream out(g_story.dir / L"starspot.tsv", std::ios::binary | std::ios::trunc);
		if (!out) return;
		char num[32], num2[32];
		std::snprintf(num, sizeof(num), "%.2f", g_story.minutes);
		out << "# StarSpot for this character (written by the phone)\nmin\t" << num << "\n";
		std::snprintf(num, sizeof(num), "%.2f", g_story.batchAt);
		std::snprintf(num2, sizeof(num2), "%.2f", g_story.batchMin);
		out << "B\t" << g_story.batches << "\t" << num << "\t" << num2 << "\n";
		for (const auto& g : g_story.gens) {
			std::snprintf(num, sizeof(num), "%08X", g.tmpl);
			std::snprintf(num2, sizeof(num2), "%.2f", g.hours);
			out << "G\t" << g.shop << "\t" << num << "\t" << g.date << "\t" << num2 << "\n";
		}
		for (const auto& m : g_story.mine) {
			std::snprintf(num, sizeof(num), "%.2f", m.at);
			out << "W\t" << m.shop << "\t" << m.stars << "\t" << m.phrase << "\t" << m.date << "\t" << num << "\t" << m.told << "\n";
		}
		for (const auto& c : g_story.closed) out << "X\t" << c << "\n";
		for (const auto& [key, s] : g_story.shops) {
			std::snprintf(num, sizeof(num), "%.2f", s.found);
			std::snprintf(num2, sizeof(num2), "%.2f", s.last);
			out << "V\t" << key << "\t" << num << "\t" << num2 << "\t" << s.seen << "\n";
			for (const auto& a : s.got) {
				std::snprintf(num, sizeof(num), "%.2f", a.hours);
				out << "N\t" << key << "\t" << a.date << "\t" << num << "\n";
			}
		}
		for (const auto d : g_story.dead) {
			std::snprintf(num, sizeof(num), "%08X", d);
			out << "D\t" << num << "\n";
		}
		for (const auto& [k, h] : g_story.last) {
			std::snprintf(num, sizeof(num), "%.1f", h);
			out << "L\t" << k << "\t" << num << "\n";
		}
		g_story.dirty = false;
		g_story.savedAt = std::chrono::steady_clock::now();
	}

	void StoryLoad(const std::filesystem::path& a_dir)
	{
		if (g_story.dirty) StorySave();
		g_story = {};
		g_story.dir = a_dir;
		std::ifstream in(a_dir / L"starspot.tsv", std::ios::binary);
		std::string   line;
		while (std::getline(in, line)) {
			while (!line.empty() && line.back() == '\r') line.pop_back();
			std::vector<std::string> p;
			for (std::size_t at = 0;;) {
				const auto tab = line.find('\t', at);
				p.push_back(line.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
				if (tab == std::string::npos) break;
				at = tab + 1;
			}
			const auto hoursOr = [&](std::size_t a_i, const std::string& a_date) { return p.size() > a_i ? std::atof(p[a_i].c_str()) : NoonOf(a_date); };
			if (p[0] == "min" && p.size() >= 2) g_story.minutes = std::atof(p[1].c_str());
			else if (p[0] == "B" && p.size() >= 4) {
				g_story.batches = std::atoi(p[1].c_str());
				g_story.batchAt = std::atof(p[2].c_str());
				g_story.batchMin = std::atof(p[3].c_str());
			} else if (p[0] == "G" && p.size() >= 4) {
				g_story.gens.push_back({ p[1], std::uint32_t(std::strtoul(p[2].c_str(), nullptr, 16)), p[3], hoursOr(4, p[3]) });
			} else if (p[0] == "W" && p.size() >= 5) {
				// (an older file: no time; its answers are not announced)
				g_story.mine.push_back({ p[1], std::atoi(p[2].c_str()), std::atoi(p[3].c_str()), p[4], p.size() >= 7 ? std::atof(p[5].c_str()) : -1.0,
					p.size() >= 7 ? std::atoi(p[6].c_str()) : 3 });
			} else if (p[0] == "X" && p.size() >= 2) g_story.closed.insert(p[1]);
			else if (p[0] == "V" && p.size() >= 5) {
				auto& s = g_story.shops[p[1]];
				s.found = std::atof(p[2].c_str());
				s.last = std::atof(p[3].c_str());
				s.seen = std::atoi(p[4].c_str());
			} else if (p[0] == "S" && p.size() >= 5) {  // older: next, visited, seen
				auto& s = g_story.shops[p[1]];
				if (p[3] == "1") s.found = s.last = 0;
				s.seen = std::atoi(p[4].c_str());
			} else if (p[0] == "N" && p.size() >= 3) g_story.shops[p[1]].got.push_back({ p[2], hoursOr(3, p[2]) });
			else if (p[0] == "D" && p.size() >= 2) g_story.dead.insert(std::uint32_t(std::strtoul(p[1].c_str(), nullptr, 16)));
			else if (p[0] == "L" && p.size() >= 3) g_story.last[p[1]] = std::atof(p[2].c_str());
		}
		// written while the game hours missed the year's 2000 (cb7bb35..15b5028: dates "0331-..", hours below zero): moved
		// 2000 years on (730485 days, five 400-year cycles); a shop then found again every second keeps only its first 3
		{
			constexpr double kShift = 730485.0 * 24.0;
			bool             broken = false;
			const auto       date = [&](std::string& a_d) {
				if (a_d.size() == 10 && a_d[0] == '0') a_d[0] = '2', broken = true;
			};
			const auto hours = [&](double& a_h) {
				if (a_h < -1000.0) a_h += kShift, broken = true;
			};
			for (auto& g : g_story.gens) date(g.date), hours(g.hours);
			for (auto& m : g_story.mine) date(m.date), hours(m.at);
			for (auto& [key, s] : g_story.shops) {
				for (auto& a : s.got) date(a.date), hours(a.hours);
				hours(s.found), hours(s.last);
			}
			for (auto& [key, h] : g_story.last) hours(h);
			hours(g_story.batchAt);
			if (broken) {
				for (auto& [key, s] : g_story.shops) {
					if (s.got.size() > 3) s.got.resize(3);
					s.seen = std::min(s.seen, int(s.got.size()));
				}
				REX::INFO("starspot: story times repaired (written with the year 2000 short)");
				g_story.dirty = true;
			}
		}
		// no shop keeps more than it has
		for (auto& [key, s] : g_story.shops) {
			if (const int shop = Reviews::FindShop(key); shop >= 0) {
				const int plain = Reviews::Shops()[std::size_t(shop)].plain;
				const auto room = std::size_t(std::max(0, plain - Reviews::ShownAt(plain, Reviews::kFirstShare)));
				if (s.got.size() > room) s.got.resize(room);
			}
		}
		// shops the player traded or did something at, or reviewed, were visited (files from before visits were kept)
		const auto visited = [&](const std::string& a_key, double a_hours) {
			auto& s = g_story.shops[a_key];
			if (s.found < 0 || s.found > a_hours) s.found = a_hours;
			s.last = std::max(s.last, a_hours);
		};
		for (const auto& g : g_story.gens) {
			const int t = Reviews::FindTemplate(g.tmpl);
			if (t >= 0 && Reviews::Templates()[std::size_t(t)].event != "closed") visited(g.shop, g.hours);
		}
		for (const auto& m : g_story.mine) visited(m.shop, m.at >= 0 ? m.at : NoonOf(m.date));
		int found = 0;
		for (const auto& [key, s] : g_story.shops) found += s.found >= 0;
		g_story.savedAt = g_story.tickAt = std::chrono::steady_clock::now();
		REX::INFO("starspot: story of this character: {:.0f} minutes played, {} shops found, {} batches, {} written reviews, {} own, {} closed",
			g_story.minutes, found, g_story.batches, g_story.gens.size(), g_story.mine.size(), g_story.closed.size());
	}

	// to the app: what happened by the loaded game's time
	void StoryPublish()
	{
		const double now = GameHours(), cut = now + kSlack;
		double       hidden = -1;
		const auto   hide = [&](double a_hours) {
			if (a_hours > cut && (hidden < 0 || a_hours < hidden)) hidden = a_hours;
			return a_hours > cut;
		};
		Apps::StarSpotState st;
		st.known = true;
		const auto& shops = Reviews::Shops();
		st.shops.resize(shops.size());
		for (std::size_t i = 0; i < shops.size(); ++i) {
			const int first = Reviews::ShownAt(shops[i].plain, Reviews::kFirstShare);
			auto&     out = st.shops[i];
			out.shown = first;
			if (const auto it = g_story.shops.find(shops[i].key); it != g_story.shops.end()) {
				const auto room = std::size_t(std::max(0, shops[i].plain - first));
				for (const auto& a : it->second.got) {
					if (!hide(a.hours) && out.dates.size() < room) out.dates.push_back(a.date);
				}
				out.shown = first + int(out.dates.size());
				out.seen = std::min(it->second.seen, int(out.dates.size()));
			}
		}
		for (const auto& g : g_story.gens) {
			const int shop = Reviews::FindShop(g.shop), tmpl = Reviews::FindTemplate(g.tmpl);
			if (shop >= 0 && tmpl >= 0 && !hide(g.hours)) st.gens.push_back({ shop, tmpl, g.date });
		}
		for (const auto& m : g_story.mine) {
			const int shop = Reviews::FindShop(m.shop);
			if (shop >= 0 && m.phrase >= 0 && m.phrase < int(Reviews::Phrases().size()) && !hide(m.at)) {
				st.mine.push_back({ shop, m.stars, m.phrase, m.date, m.at });
			}
		}
		for (const auto& c : g_story.closed) {
			if (const int shop = Reviews::FindShop(c); shop >= 0) st.closed.push_back(shop);
		}
		if (hidden >= 0 && g_story.hiddenFrom < 0) REX::INFO("starspot: an earlier save: what came later is hidden");
		g_story.hiddenFrom = hidden;
		st.player = Stats::PlayerName();
		g_story.publish = false;
		Apps::ReviewsSetState(std::move(st));
	}

	bool Closed(int a_shop) { return a_shop >= 0 && g_story.closed.count(KeyOf(a_shop)) > 0; }

	// a note about the shop: the phone's messages while it is out, else a card on the HUD (the HUD note without a HUD)
	void Mention(int a_shop, const std::string& a_tag, const std::string& a_quote, bool a_phoneOut)
	{
		const auto st = Ui::GetSettings();
		if (st.shopBanner == 0 || (st.shopBanner == 2 && !a_phoneOut) || (st.shopBanner == 3 && a_phoneOut) || Stats::NetSignal().bars <= 0) return;
		const auto& s = Reviews::Shops()[std::size_t(a_shop)];
		REX::INFO("starspot: {} at {} ({})", a_tag, s.key, a_phoneOut ? "message" : "HUD");
		if (a_phoneOut) {
			Ui::PushMessage(Tr("星点评"), s.name.Get() + " · " + a_tag + "\n" + a_quote);
			return;
		}
		HudCard::Card card;
		card.head = Tr("星点评");
		card.tag = a_tag;
		card.name = s.name.Get();
		if (!a_quote.empty()) card.quote = "“" + a_quote + "”";
		if (HudCard::Show(std::move(card), 6500)) return;
		Notify(std::string(Tr("星点评")) + ": " + s.name.Get() + " · " + a_tag);
	}

	std::string TemplateLine(const Reviews::Template& a_t, int a_shop)
	{
		const auto& t = a_t.text;
		return Reviews::Fill(Lang::Chinese() ? (t.zh.empty() ? t.en : t.zh) : (t.en.empty() ? t.zh : t.en), a_shop, Lang::Chinese());
	}

	// something happened at a shop: write a_count reviews from its templates, once every a_every game hours (0: once
	// ever; a_group: events that share the wait, else the event's own); the text of the first one ("" none)
	std::string StoryEvent(int a_shop, const char* a_event, double a_every, int a_count = 1, const char* a_group = nullptr)
	{
		if (a_shop < 0 || g_story.dir.empty()) return {};
		const auto key = std::string(a_group ? a_group : a_event) + ":" + KeyOf(a_shop);
		const auto now = GameHours();
		Prune(now);  // it happened: the game goes on from here
		if (const auto it = g_story.last.find(key); it != g_story.last.end() && (a_every <= 0 || now - it->second < a_every)) {
			return {};
		}
		auto list = Reviews::TemplatesFor(a_event, a_shop);
		std::erase_if(list, [&](int t) {  // not one the shop already has
			const auto id = Reviews::Templates()[std::size_t(t)].id;
			return std::any_of(g_story.gens.begin(), g_story.gens.end(), [&](const Story::Gen& g) { return g.shop == KeyOf(a_shop) && g.tmpl == id; });
		});
		if (list.empty()) return {};
		g_story.last[key] = now;
		const auto  date = GameDate();
		std::string first;
		int         written = 0;
		std::uint32_t seed = std::uint32_t(std::hash<std::string>{}(key + date + std::to_string(g_story.gens.size())));
		for (int i = 0; i < a_count && !list.empty(); ++i) {
			const std::size_t pick = seed % list.size();
			const auto&       t = Reviews::Templates()[std::size_t(list[pick])];
			g_story.gens.push_back({ KeyOf(a_shop), t.id, date, now });
			if (first.empty()) first = TemplateLine(t, a_shop);
			list.erase(list.begin() + std::ptrdiff_t(pick));
			++written;
			seed = seed * 1103515245u + 12345u;
		}
		REX::INFO("starspot: {} at {}: {} review(s) written", a_event, KeyOf(a_shop), written);
		g_story.dirty = g_story.publish = true;
		return first;
	}

	// a merchant found dead: when all of a shop's are, it has closed
	void StoryDead(std::uint32_t a_ref, int a_shop, const std::vector<std::uint32_t>& a_refs)
	{
		if (g_story.dir.empty() || !g_story.dead.insert(a_ref).second) return;
		g_story.dirty = true;
		for (const auto r : a_refs) {
			if (!g_story.dead.count(r)) return;
		}
		if (!g_story.closed.insert(KeyOf(a_shop)).second) return;
		REX::INFO("starspot: {} closed (its merchants are dead)", KeyOf(a_shop));
		StoryEvent(a_shop, "closed", 0, 2);
		g_story.publish = true;
	}

	// a merchant found alive again (an earlier save loaded): the shop is open again, its closing reviews go
	void StoryAlive(std::uint32_t a_ref, int a_shop)
	{
		if (g_story.dir.empty() || !g_story.dead.erase(a_ref)) return;
		g_story.dirty = true;
		const auto& key = KeyOf(a_shop);
		if (!g_story.closed.erase(key)) return;
		std::erase_if(g_story.gens, [&](const Story::Gen& g) {
			const int t = Reviews::FindTemplate(g.tmpl);
			return g.shop == key && t >= 0 && Reviews::Templates()[std::size_t(t)].event == "closed";
		});
		g_story.last.erase("closed:" + key);
		REX::INFO("starspot: {} open again (a merchant is alive)", key);
		g_story.publish = true;
	}

	// trading and crime at the shop the player is in (or was in a moment ago); quest reviews that just came up
	struct Watch
	{
		bool                                  barter = false;
		int                                   barterShop = -1;
		long long                             barterCredits = 0;
		int                                   bounty = -1;  // -1: take the next value as it is
		int                                   recentShop = -1;
		std::chrono::steady_clock::time_point recentAt{};
		std::vector<signed char>              holds;  // per review with conditions, as last seen; empty: take as it is
		int                                   tick = 0;
		// a crime: the bounty went up at crimeShop (-1 none) at crimeAt; told apart over the next seconds
		std::set<std::uint32_t>               around;  // the people alive within kCrimeRange at the last look
		std::chrono::steady_clock::time_point deathAt{};  // one of them found dead
		int                                   crimeShop = -1, crimeGold = 0;
		bool                                  crimeHostile = false;
		std::chrono::steady_clock::time_point crimeAt{};
	};
	Watch g_watch;

	// the character: its folder, its story (before anything is written to it)
	void StoryCharacter()
	{
		if (const auto dir = Stats::CharacterDir(); !dir.empty() && dir != g_story.dir) {
			StoryLoad(dir);
			g_watch = {};
		}
	}

	// the people around the player (within kCrimeRange): deathAt when one alive at the last look is dead; true when
	// one is hostile to the player
	bool LookAround(std::chrono::steady_clock::time_point a_now)
	{
		auto* p = Player();
		if (!p) return false;
		const auto              me = PosOf(p);
		std::set<std::uint32_t> alive;
		bool                    hostile = false;
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR || !(Distance(PosOf(a.ref), me) <= kCrimeRange)) continue;
			const auto id = FormID(a.ref);
			if (IsDead(a.ref)) {
				if (g_watch.around.count(id)) g_watch.deathAt = a_now;
				continue;
			}
			alive.insert(id);
			hostile = hostile || IsHostile(a.ref, p);
		}
		g_watch.around = std::move(alive);
		return hostile;
	}

	// the reviews that come in by a_now (kBatchHours), and a_here found on its first visit, with 2-3 at once: their
	// count, -1 when a_here was found before (or is none)
	int Arrivals(double a_now, int a_here)
	{
		const auto& shops = Reviews::Shops();
		const auto  room = [&](std::size_t a_i, const Story::Shop& a_s) {
			const int plain = shops[a_i].plain;
			return std::max(0, plain - Reviews::ShownAt(plain, Reviews::kFirstShare) - Got(a_s, a_now));
		};
		int found = -1;
		if (a_here >= 0 && !g_story.closed.count(KeyOf(a_here))) {
			auto& s = g_story.shops[KeyOf(a_here)];
			if (!Found(s, a_now)) {
				Prune(a_now);
				s.found = s.last = a_now;
				found = std::min(room(std::size_t(a_here), s), kVisitReviews + int(Fnv(KeyOf(a_here)) % 2));
				for (int n = 0; n < found; ++n) s.got.push_back({ DateAt(a_now), a_now });
				REX::INFO("starspot: {} found (first visit): {} review(s)", KeyOf(a_here), found);
				g_story.dirty = g_story.publish = true;
			} else if (a_now - s.last >= 1.0 || s.last > a_now + kSlack) {
				s.last = a_now;
				g_story.dirty = true;
			}
		}

		// a batch: some of the shops found, more likely a hot one or one visited this week
		if (g_story.batchAt < 0 || g_story.batchAt > a_now + kSlack) {  // the first, or an earlier save: count from here
			g_story.batchAt = a_now, g_story.batchMin = g_story.minutes;
			g_story.dirty = true;
		}
		if (a_now - g_story.batchAt < kBatchHours || g_story.minutes - g_story.batchMin < kBatchMinutes) return found;
		Prune(a_now);
		struct Pick
		{
			std::size_t shop;
			int         weight;
		};
		std::vector<Pick> list;
		int			   total = 0;
		for (std::size_t i = 0; i < shops.size(); ++i) {
			const auto it = g_story.shops.find(shops[i].key);
			if (it == g_story.shops.end() || g_story.closed.count(shops[i].key) || !Found(it->second, a_now) || !room(i, it->second)) continue;
			const int w = 1 + (shops[i].hot ? 1 : 0) + (a_now - it->second.last < 24.0 * 7 ? 1 : 0);
			list.push_back({ i, w });
			total += w;
		}
		const int     k = std::min(int(list.size()), std::clamp(int(std::lround(double(list.size()) * 0.2)), 2, 6));
		std::uint32_t seed = Fnv(std::to_string(g_story.batches) + DateAt(a_now));
		int           count = 0;
		std::string   names;
		for (int n = 0; n < k; ++n) {
			seed = seed * 1103515245u + 12345u;
			int         r = int((seed >> 8) % unsigned(total));
			std::size_t j = 0;
			while (r >= list[j].weight) r -= list[j++].weight;
			const auto i = list[j].shop;
			auto&      s = g_story.shops[shops[i].key];
			const int  add = std::min(room(i, s), shops[i].hot && (seed >> 4) % 2 ? 2 : 1);
			for (int a = 0; a < add; ++a) s.got.push_back({ DateAt(a_now), a_now });
			count += add;
			names += " " + shops[i].key;
			total -= list[j].weight;
			list.erase(list.begin() + std::ptrdiff_t(j));
		}
		++g_story.batches;
		g_story.batchAt = a_now, g_story.batchMin = g_story.minutes;
		g_story.dirty = g_story.publish = true;
		REX::INFO("starspot: batch {}: {} review(s) at {} shop(s):{}", g_story.batches, count, k, names);
		return found;
	}

	// the story's tick: the reviews that came in, the app's commands, trading, crime, answers, quest reviews. The
	// number of reviews a_here brought when it was found just now (Arrivals), else -1. Silent: nothing is found
	int StoryTick(int a_here, bool a_phoneOut, bool a_silent)
	{
		const auto now = std::chrono::steady_clock::now();
		if (g_story.dir.empty()) return -1;
		// play time: only while the game clock runs (not paused, not in the menus that stop it); a jump counts nothing
		const double secs = std::chrono::duration<double>(now - g_story.tickAt).count();
		g_story.tickAt = now;
		const double hours = GameHours();
		const bool   running = g_story.clock >= 0 && hours > g_story.clock && hours - g_story.clock < 0.05;
		g_story.clock = hours;
		if (running && secs > 0 && secs < 5) g_story.minutes += secs / 60.0;
		const int found = Arrivals(hours, a_silent ? -1 : a_here);
		if (g_story.hiddenFrom >= 0 && hours + kSlack >= g_story.hiddenFrom) g_story.publish = true;  // hidden, and now its time
		if (a_here >= 0) g_watch.recentShop = a_here, g_watch.recentAt = now;
		const int recent = a_here >= 0 ? a_here : now - g_watch.recentAt < std::chrono::seconds(30) ? g_watch.recentShop : -1;

		// the app's commands: the player's review, the new reviews seen
		std::vector<std::string> cmds;
		{
			std::lock_guard lk(g_cmdLock);
			cmds.swap(g_cmds);
		}
		const int count = int(Reviews::Shops().size());
		for (const auto& c : cmds) {
			int shop = -1, a = 0, b = -1;
			if (std::sscanf(c.c_str(), "starspot:post:%d:%d:%d", &shop, &a, &b) == 3 && shop >= 0 && shop < count && a >= 1 && a <= 5) {
				Prune(hours);
				std::erase_if(g_story.mine, [&](const Story::Mine& m) { return m.shop == KeyOf(shop); });
				g_story.mine.push_back({ KeyOf(shop), a, b, GameDate(), hours, 0 });
				REX::INFO("starspot: the player reviewed {} ({} stars)", KeyOf(shop), a);
				g_story.dirty = g_story.publish = true;
			} else if (std::sscanf(c.c_str(), "starspot:seen:%d:%d", &shop, &a) == 2 && shop >= 0 && shop < count) {
				auto& s = g_story.shops[KeyOf(shop)];
				if (a > s.seen) {
					s.seen = std::min(a, int(s.got.size()));
					g_story.dirty = g_story.publish = true;
				}
			}
		}

		// trading: the barter menu opened in a shop and closed with the credits changed
		static const RE::BSFixedString kBarter{ "BarterMenu" };
		auto*      ui = RE::UI::GetSingleton();
		const bool barter = ui && ui->IsMenuOpen(kBarter);
		if (barter && !g_watch.barter) {
			g_watch.barterShop = recent;
			g_watch.barterCredits = Stats::PlayerCredits();
		} else if (!barter && g_watch.barter && g_watch.barterShop >= 0 && !a_silent) {
			const int       shop = g_watch.barterShop;
			const long long credits = Stats::PlayerCredits(), delta = credits - g_watch.barterCredits;
			if (credits >= 0 && g_watch.barterCredits >= 0 && std::llabs(delta) >= 300) {
				const auto text = StoryEvent(shop, delta < 0 ? "buy" : "sell", 72.0);
				if (!text.empty()) Mention(shop, Tr("有人在点评里提到了你"), text, a_phoneOut);
			}
			const long long left = Shops::Credits(shop);
			if (left >= 0 && left < 1000) StoryEvent(shop, "broke", 48.0);
		}
		g_watch.barter = barter;

		// crime: the bounty went up in or just outside a shop. What it was shows over the next 3 seconds: someone around
		// found dead (murder), someone around hostile (assault), else theft (10 credits of bounty or more) or another
		const bool hostile = recent >= 0 && LookAround(now);
		if (recent < 0) g_watch.around.clear();
		const int bounty = Stats::TotalBounty();
		if (g_watch.bounty >= 0 && bounty > g_watch.bounty && recent >= 0 && !a_silent) {
			if (g_watch.crimeShop < 0) g_watch.crimeShop = recent, g_watch.crimeAt = now, g_watch.crimeGold = 0, g_watch.crimeHostile = false;
			g_watch.crimeGold += bounty - g_watch.bounty;
		}
		g_watch.bounty = bounty;
		if (g_watch.crimeShop >= 0) {
			g_watch.crimeHostile = g_watch.crimeHostile || hostile;
			if (now - g_watch.crimeAt >= std::chrono::seconds(3)) {
				const int   shop = g_watch.crimeShop;
				const char* kind = g_watch.deathAt + std::chrono::seconds(5) >= g_watch.crimeAt ? "murder" :
				                   g_watch.crimeHostile                                         ? "assault" :
				                   g_watch.crimeGold >= 10                                      ? "theft" :
				                                                                                  "crime";
				REX::INFO("starspot: crime at {}: {} (bounty +{})", KeyOf(shop), kind, g_watch.crimeGold);
				g_watch.crimeShop = -1;
				auto text = StoryEvent(shop, kind, 72.0, 1, "crime");
				if (text.empty() && Reviews::TemplatesFor(kind, shop).empty()) text = StoryEvent(shop, "crime", 72.0);  // none for that kind
				if (!text.empty()) Mention(shop, Tr("有人在点评里提到了你"), text, a_phoneOut);
			}
		}

		// answers to the player's reviews: a note when one comes (not for one long due: an earlier save, an older file)
		for (auto& m : g_story.mine) {
			const int shop = Reviews::FindShop(m.shop);
			if (shop < 0) continue;
			for (const auto& ans : Reviews::Answers(shop, m.stars, m.phrase, m.date, m.at)) {
				const int bit = ans.owner ? 1 : 2;
				if ((m.told & bit) || hours < ans.at || (ans.owner && Closed(shop))) continue;
				m.told |= bit;
				g_story.dirty = true;
				if (a_silent || hours - ans.at > 24.0) continue;
				REX::INFO("starspot: {} answered the player's review of {}", ans.owner ? "the owner" : "a customer", m.shop);
				Mention(shop, Tr(ans.owner ? "店主回复了你的点评" : "有人回复了你的点评"), TemplateLine(Reviews::Templates()[std::size_t(ans.tmpl)], shop),
					a_phoneOut);
			}
		}

		// reviews that came up with quest progress, every 5 seconds
		if (++g_watch.tick % 5 == 0) {
			const auto  conds = Shops::Conditions();
			const auto& atoms = Reviews::Atoms();
			const auto& all = Reviews::All();
			std::vector<signed char> holds;
			for (const auto& r : all) {
				if (r.conds.empty()) continue;
				bool ok = true;
				for (const auto& c : r.conds) {
					bool done = false;
					for (const auto& atom : c.any) {
						const auto it = std::lower_bound(atoms.begin(), atoms.end(), atom);
						done = done || (it != atoms.end() && *it == atom && conds[std::size_t(it - atoms.begin())] > 0);
					}
					ok = ok && done != c.negate;
				}
				holds.push_back(ok ? 1 : 0);
			}
			if (!a_silent && holds.size() == g_watch.holds.size() && Ui::GetSettings().shopQuestReviews) {
				std::size_t k = 0;
				for (const auto& r : all) {
					if (r.conds.empty()) continue;
					if (holds[k] && !g_watch.holds[k] && !Closed(r.shop)) {
						const auto& t = r.text;
						Mention(r.shop, Tr("有新点评"), Lang::Chinese() ? (t.zh.empty() ? t.en : t.zh) : (t.en.empty() ? t.zh : t.en), a_phoneOut);
						break;  // one note at a time; the others are in the app
					}
					++k;
				}
			}
			g_watch.holds = std::move(holds);
		}

		if (g_story.publish) StoryPublish();
		if (g_story.dirty || now - g_story.savedAt > std::chrono::minutes(1)) StorySave();
		return found;
	}

	// StarSpot's options: shopBanner 1 always, 2 only with the phone out (banner), 3 only with it away (HUD note).
	// a_found: the shop was just found (its first visit), with the reviews that brought (after StoryTick: they count)
	void Arrive(int a_shop, bool a_phoneOut, bool a_found)
	{
		if (Closed(a_shop)) return;  // nobody behind the counter any more
		const auto st = Ui::GetSettings();
		if (st.shopBanner == 0 || (st.shopBanner == 2 && !a_phoneOut) || (st.shopBanner == 3 && a_phoneOut)) return;
		if (Stats::NetSignal().bars <= 0) return;  // a SolNet service: no signal, no note (it comes again next time)
		const auto now = std::chrono::steady_clock::now();
		const auto again = std::chrono::minutes(Svc::Settings::kShopRepeatMinutes[std::size_t(st.shopRepeat)]);
		if (auto it = g_lastBanner.find(a_shop); !a_found && it != g_lastBanner.end() && now - it->second < again) return;
		g_lastBanner[a_shop] = now;
		const auto summary = Apps::ReviewsSummary(a_shop);
		if (summary.empty()) return;
		REX::INFO("starspot: arrived at {}{} ({})", Reviews::Shops()[std::size_t(a_shop)].key, a_found ? ", found" : "", a_phoneOut ? "banner" : "HUD");
		if (a_phoneOut) {
			Ui::FlashBanner(Tr("星点评"), a_found ? std::string(Tr("发现新店")) + " · " + summary : summary);
			return;
		}
		// phone away: a card on the HUD; the HUD note if there is no HUD to draw on
		Apps::ShopCard info;
		if (Apps::ReviewsShopCard(a_shop, info)) {
			HudCard::Card card;
			card.head = Tr("星点评");
			card.tag = std::string(Tr(a_found ? "发现新店" : "你已到达")) + " · " + info.type;
			card.name = info.name;
			if (info.count > 0) {
				char buf[96];
				std::snprintf(buf, sizeof(buf), Tr("%.1f · %d 条点评"), info.avg, info.count);
				card.score = buf;
				card.stars = float(info.avg);
			} else {
				card.score = Tr("暂无点评");
			}
			if (!info.quote.empty()) card.quote = "“" + info.quote + "”";
			if (HudCard::Show(std::move(card), 6500)) return;
		}
		Notify(std::string(Tr("星点评")) + ": " + summary);
	}
}

namespace Shops
{
	void Init()
	{
		ReadFiles();
		const auto& shops = Reviews::Shops();
		g_places.assign(shops.size(), {});
		g_byRef.clear();
		g_byCell.clear();
		int unresolved = 0, located = 0;
		for (std::size_t i = 0; i < shops.size(); ++i) {
			const auto& s = shops[i];
			auto&       p = g_places[i];
			for (const auto& r : s.refs) {
				if (const auto id = Resolve(r)) p.refs.push_back(id), g_byRef[id] = int(i);
				else ++unresolved;
			}
			for (const auto& c : s.cells) {
				const auto id = Resolve(c);
				if (!id) {
					++unresolved;
					continue;
				}
				p.cells.push_back(id);
				auto [it, fresh] = g_byCell.try_emplace(id, int(i));
				if (!fresh && it->second != int(i)) it->second = -2;
			}
			p.chest = s.chest.empty() ? 0 : Resolve(s.chest);
			if (!s.location.empty()) {
				for (const auto loc : ShopArea(RE::TESForm::LookupByID(Resolve(s.location)))) p.area.insert(loc);
				located += !p.area.empty();
			}
		}
		const auto& atoms = Reviews::Atoms();
		g_atomQuest.assign(atoms.size(), 0);
		g_atomStage.assign(atoms.size(), 0);
		for (std::size_t i = 0; i < atoms.size(); ++i) {
			const auto colon = atoms[i].rfind(':');
			g_atomQuest[i] = Resolve(atoms[i].substr(0, colon));
			g_atomStage[i] = std::uint16_t(std::atoi(atoms[i].c_str() + colon + 1));
		}
		REX::INFO("starspot: {} shops, {} merchants, {} cells, {} with a location, {} IDs not resolved", shops.size(), g_byRef.size(), g_byCell.size(),
			located, unresolved);
	}

	void Forget()
	{
		g_forget = true;
		{
			std::lock_guard lk(g_cmdLock);
			g_cmds.clear();
		}
		Apps::ReviewsSetState({});  // the app shows none of this character's story until the loaded game publishes
	}

	void Flush()
	{
		if (g_story.dirty) StorySave();
	}

	void ForgetCharacter()
	{
		g_story.dirty = false;
		g_story.dir.clear();  // StoryCharacter loads the folder again at the next tick
	}

	void Command(const std::string& a_command)
	{
		std::lock_guard lk(g_cmdLock);
		if (g_cmds.size() < 256) g_cmds.push_back(a_command);
	}

	void Tick(bool a_phoneOut, bool a_silent, bool a_afterLoadScreen)
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0) || g_places.empty()) {
			if (g_forget) {
				g_here = -1;
				g_near.clear();
				Apps::ReviewsSetNear(-1, {});
				g_watch.bounty = -1, g_watch.barter = false, g_watch.holds.clear();
			}
			return;
		}
		if (g_forget) {
			g_here = -1;
			if (!a_afterLoadScreen) return;  // the save load has begun, its loading screen not shown yet: the old world
			// the first tick in the world the save load made records the shop the game starts in, without a banner
			g_forget = false;
			a_silent = true;
			g_story.publish = true;  // Forget cleared the app's copy
			g_watch.bounty = -1, g_watch.barter = false, g_watch.holds.clear(), g_watch.crimeShop = -1, g_watch.around.clear();
		}
		StoryCharacter();
		const auto cell = FormID(At<void*>(p, 0xB0));
		const auto me = PosOf(p);
		int        best = -1;
		float      bestD = kInShop;
		float      hereD = 1e9f;
		std::set<int> near;
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR) continue;
			const auto it = g_byRef.find(FormID(a.ref));
			if (it == g_byRef.end()) continue;
			if (IsDead(a.ref)) {
				StoryDead(FormID(a.ref), it->second, g_places[std::size_t(it->second)].refs);
				continue;
			}
			if (g_story.dead.count(FormID(a.ref))) StoryAlive(FormID(a.ref), it->second);
			const float d = Distance(PosOf(a.ref), me);
			if (d < kNear) near.insert(it->second);
			if (FormID(At<void*>(a.ref, 0xB0)) != cell) continue;
			if (it->second == g_here) hereD = std::min(hereD, d);
			if (d < bestD) best = it->second, bestD = d;
		}
		int here = best;
		if (here < 0 && g_here >= 0 && hereD < kStayInShop) here = g_here;  // still at its counter
		if (here < 0) {
			const auto it = g_byCell.find(cell);
			if (it != g_byCell.end() && it->second >= 0) here = it->second;  // inside a shop that has its own cell
		}
		// the shops of the location the player is in (city, station), merchants loaded or not
		using fn_t = void* (*)(void*);
		const auto chain = LocationChain(reinterpret_cast<fn_t>(kGetCurrentLocation.address())(p));
		for (std::size_t i = 0; i < g_places.size(); ++i) {
			for (const auto loc : chain) {
				if (g_places[i].area.count(loc)) {
					near.insert(int(i));
					break;
				}
			}
		}
		if (here >= 0) near.insert(here);
		std::vector<int> nearList(near.begin(), near.end());
		const bool       arrived = here >= 0 && here != g_here;
		g_here = here;
		g_near = nearList;
		Apps::ReviewsSetNear(here, std::move(nearList));
		// the story first: a shop found now brings its reviews, then the note counts them
		const int found = StoryTick(here, a_phoneOut, a_silent);
		if ((arrived || found >= 0) && !a_silent) Arrive(here, a_phoneOut, found >= 0);
	}

	int              Here() { return g_here; }
	std::vector<int> Near() { return g_near; }

	long long Credits(int a_shop)
	{
		if (a_shop < 0 || a_shop >= int(g_places.size()) || !g_places[std::size_t(a_shop)].chest) return -1;
		void* chest = RE::TESForm::LookupByID(g_places[std::size_t(a_shop)].chest);
		const auto type = chest ? At<std::uint8_t>(chest, 0x2E) : 0;
		if (!chest || (type != 0x4A && type != kTypeACHR) || !At<void*>(chest, 0xA0)) return -1;  // not loaded: no list to read
		using fn_t = int (*)(void*, std::uint32_t, void*);
		return reinterpret_cast<fn_t>(kGetGoldAmount.address())(nullptr, 0, chest);
	}

	std::vector<signed char> Conditions()
	{
		std::vector<signed char> out(g_atomQuest.size(), 0);
		for (std::size_t i = 0; i < out.size(); ++i) {
			auto* q = g_atomQuest[i] ? RE::TESForm::LookupByID(g_atomQuest[i]) : nullptr;
			if (!q || At<std::uint8_t>(q, 0x2E) != kTypeQUST) continue;
			using fn_t = bool (*)(const void*, std::uint16_t);
			out[i] = reinterpret_cast<fn_t>(kIsStageDone.address())(q, g_atomStage[i]) ? 1 : 0;
		}
		return out;
	}
}
