// StarSpot game side, Starfield.exe 1.16.244. Natives and layouts (also used by stats.cpp, see its header):
//   TESObjectREFR      +0x8C position, +0xB0 parent cell, +0xA0 inventory list (null when not loaded)
//   BGSLocation        +0xC0 parent location
//   ProcessLists       ID 937584 (pointer): +0x60 u32 count, +0x68 u32* high-process actor handles
//   handle -> ref      ID 35638 (ref** out, const u32*), released with ID 38742
//   Actor.IsDead       ID 116726 bool (vm, stack, actor)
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
#include <map>
#include <set>
#include <unordered_map>

namespace
{
	constexpr REL::ID kProcessLists{ 937584 };
	constexpr REL::ID kLookupHandle{ 35638 };
	constexpr REL::ID kReleaseRef{ 38742 };
	constexpr REL::ID kIsDead{ 116726 };
	constexpr REL::ID kGetCurrentLocation{ 63412 };
	constexpr REL::ID kGetGoldAmount{ 116821 };
	constexpr REL::ID kIsStageDone{ 68530 };
	constexpr REL::ID kNotification{ 117311 };

	constexpr std::uint8_t kTypeACHR = 0x4B;
	constexpr std::uint8_t kTypeQUST = 0x5B;
	constexpr float        kInShop = 12.0f;     // metres from a merchant in the same cell
	constexpr float        kStayInShop = 20.0f;  // ... to stay recognised once in
	constexpr float        kNear = 250.0f;      // a loaded merchant this close: the shop is "near"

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

	// StarSpot's options: shopBanner 1 always, 2 only with the phone out (banner), 3 only with it away (HUD note)
	void Arrive(int a_shop, bool a_phoneOut)
	{
		const auto st = Ui::GetSettings();
		if (st.shopBanner == 0 || (st.shopBanner == 2 && !a_phoneOut) || (st.shopBanner == 3 && a_phoneOut)) return;
		if (Stats::NetSignal().bars <= 0) return;  // a SolNet service: no signal, no note (it comes again next time)
		const auto now = std::chrono::steady_clock::now();
		const auto again = std::chrono::minutes(Svc::Settings::kShopRepeatMinutes[std::size_t(st.shopRepeat)]);
		if (auto it = g_lastBanner.find(a_shop); it != g_lastBanner.end() && now - it->second < again) return;
		g_lastBanner[a_shop] = now;
		const auto summary = Apps::ReviewsSummary(a_shop);
		if (summary.empty()) return;
		REX::INFO("starspot: arrived at {} ({})", Reviews::Shops()[std::size_t(a_shop)].key, a_phoneOut ? "banner" : "HUD");
		if (a_phoneOut) {
			Ui::FlashBanner(Tr("星点评"), summary);
			return;
		}
		// phone away: a card on the HUD; the HUD note if there is no HUD to draw on
		Apps::ShopCard info;
		if (Apps::ReviewsShopCard(a_shop, info)) {
			HudCard::Card card;
			card.head = Tr("星点评");
			card.tag = std::string(Tr("你已到达")) + " · " + info.type;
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

	void Forget() { g_forget = true; }

	void Tick(bool a_phoneOut, bool a_silent, bool a_afterLoadScreen)
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0) || g_places.empty()) {
			if (g_forget) {
				g_here = -1;
				g_near.clear();
				Apps::ReviewsSetNear(-1, {});
			}
			return;
		}
		if (g_forget) {
			g_here = -1;
			if (!a_afterLoadScreen) return;  // the save load has begun, its loading screen not shown yet: the old world
			// the first tick in the world the save load made records the shop the game starts in, without a banner
			g_forget = false;
			a_silent = true;
		}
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
			if (it == g_byRef.end() || IsDead(a.ref)) continue;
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
		if (arrived && !a_silent) Arrive(here, a_phoneOut);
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
