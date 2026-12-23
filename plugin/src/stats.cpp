// Player / ship / location data, Starfield.exe 1.16.244 (Ghidra; Papyrus natives found by their registration
// strings, see tools/re/ghidra/NativeFind.java). Every native below ignores its VM and stack-ID arguments.
//   ObjectReference.GetValue      ID 118329  float (vm, stack, ref, AVIF)  -> ActorValueOwner (ref+0x70) slot 1
//   ObjectReference.GetBaseValue  ID 118296  float (vm, stack, ref, AVIF)  -> slot 3
//   ObjectReference.GetCurrentPlanet ID 118491  PNDT* (vm, stack, ref)     (form type 0xBA)
//   Actor.GetLevel                ID 116823  u16 (vm, stack, actor)         (base NPC +0xE8)
//   Actor.GetGoldAmount           ID 116821  int (vm, stack, actor)         (credits)
//   ObjectReference.GetCurrentLocation -> TESObjectREFR::GetCurrentLocation ID 63412  BGSLocation* (ref)
//   Game.GetPlayerHomeSpaceShip   -> FUN_141A6BD50 ID 102957 (player, ref** out): out holds a reference,
//                                    released with FUN_140384600 ID 38742
//   TESObjectREFR::GetSpaceship   ID 119881  ref* (ref, true): the ship the ref is in (no reference added)
//   SpaceshipReference.GetGravJumpRange ID 115013  float (vm, stack, ref**): computed from the ship parts (the
//                                    SpaceshipGravJumpMaxDistance AV stays 0), in light years
//   XP needed for a level         FUN_140D83030 ID 69497  float (level)   (Game.GetXPForLevel)
//   GetFullName                   ID 47496   const char* (form)            ("" when the form has no name)

#include "pch.h"
#include "lang.h"
#include "stats.h"
#include "call.h"
#include "chatter.h"
#include "courier.h"
#include "dial.h"
#include "ledger.h"
#include "feed.h"
#include "ssnn.h"
#include "net.h"
#include "quests.h"
#include "ui.h"
#include "wem.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <iterator>
#include <mutex>
#include <set>
#include <utility>

namespace
{
	constexpr REL::ID kGetValue{ 118329 };
	constexpr REL::ID kGetBaseValue{ 118296 };
	constexpr REL::ID kGetCurrentPlanet{ 118491 };
	constexpr REL::ID kGetLevel{ 116823 };
	constexpr REL::ID kGetGoldAmount{ 116821 };
	constexpr REL::ID kGetCurrentLocation{ 63412 };
	constexpr REL::ID kGetHomeShip{ 102957 };
	constexpr REL::ID kReleaseRef{ 38742 };
	constexpr REL::ID kGetSpaceship{ 119881 };
	constexpr REL::ID kXPForLevel{ 69497 };
	constexpr REL::ID kGravJumpRange{ 115013 };
	constexpr REL::ID kGetFullName{ 47496 };

	// Starfield.esm AVIF form IDs
	constexpr std::uint32_t kAvHealth = 0x000002D4;
	constexpr std::uint32_t kAvOxygen = 0x000002D5;
	constexpr std::uint32_t kAvCarryWeight = 0x000002DC;
	constexpr std::uint32_t kAvExperience = 0x000002C9;
	constexpr std::uint32_t kAvShieldHealth = 0x0024A05F;
	constexpr std::uint32_t kAvShieldMaxHealth = 0x0005BFA8;
	constexpr std::uint32_t kAvGravJumpFuel = 0x0000854F;
	constexpr std::uint32_t kAvMaxPower = 0x00001018;
	constexpr std::uint32_t kAvCrew = 0x00040CE0;
	constexpr std::uint32_t kAvPassengerSlots = 0x0001E7DE;

	void* Player() { return RE::PlayerCharacter::GetSingleton(); }

	float Value(void* a_ref, std::uint32_t a_av, bool a_base = false)
	{
		auto* av = RE::TESForm::LookupByID(a_av);
		if (!a_ref || !av) {
			return NAN;
		}
		using fn_t = float (*)(void*, std::uint32_t, void*, RE::TESForm*);
		return reinterpret_cast<fn_t>((a_base ? kGetBaseValue : kGetValue).address())(nullptr, 0, a_ref, av);
	}

	// the native takes the ship as a ref** (SpaceshipReference self argument)
	float JumpRange(void* a_ship)
	{
		if (!a_ship) {
			return NAN;
		}
		using fn_t = float (*)(void*, std::uint32_t, void**);
		return reinterpret_cast<fn_t>(kGravJumpRange.address())(nullptr, 0, &a_ship);
	}

	std::string Name(const void* a_form)
	{
		if (!a_form) {
			return {};
		}
		using fn_t = const char* (*)(const void*);
		const char* s = reinterpret_cast<fn_t>(kGetFullName.address())(a_form);
		return s ? s : "";
	}

	// a reference's display name, else its base object's (+0x98)
	std::string RefName(const void* a_ref)
	{
		auto n = Name(a_ref);
		if (n.empty() && a_ref) {
			n = Name(*reinterpret_cast<void* const*>(reinterpret_cast<std::uintptr_t>(a_ref) + 0x98));
		}
		return n;
	}

	std::string PlanetName(void* a_ref)
	{
		using fn_t = void* (*)(void*, std::uint32_t, void*);
		return a_ref ? Name(reinterpret_cast<fn_t>(kGetCurrentPlanet.address())(nullptr, 0, a_ref)) : std::string{};
	}

	std::string LocationName(void* a_ref)
	{
		using fn_t = void* (*)(void*);
		return a_ref ? Name(reinterpret_cast<fn_t>(kGetCurrentLocation.address())(a_ref)) : std::string{};
	}

	std::string Fmt(const char* a_fmt, double a_v)
	{
		char buf[64];
		std::snprintf(buf, sizeof(buf), a_fmt, a_v);
		return buf;
	}

	std::string Num(float a_v) { return std::isfinite(a_v) ? Fmt("%.0f", std::round(a_v)) : "—"; }

	// "cur / max" with a bar
	Ui::InfoRow Gauge(const char* a_label, float a_cur, float a_max)
	{
		Ui::InfoRow r{ a_label, Num(a_cur) + " / " + Num(a_max) };
		if (std::isfinite(a_cur) && std::isfinite(a_max) && a_max > 0) {
			r.fraction = std::clamp(a_cur / a_max, 0.0f, 1.0f);
		}
		return r;
	}

	Ui::InfoRow Header(const char* a_label) { return { a_label, "", -1.0f, true }; }

	// holds the home ship for one call and releases it
	struct HomeShip
	{
		void* ref = nullptr;
		HomeShip()
		{
			if (auto* p = Player()) {
				using fn_t = void** (*)(void*, void**);
				reinterpret_cast<fn_t>(kGetHomeShip.address())(p, &ref);
			}
		}
		~HomeShip()
		{
			if (ref) {
				using fn_t = void (*)(void*);
				reinterpret_cast<fn_t>(kReleaseRef.address())(ref);
			}
		}
		HomeShip(const HomeShip&) = delete;
		HomeShip& operator=(const HomeShip&) = delete;
	};

	std::string Place(void* a_ref)
	{
		const auto planet = PlanetName(a_ref);
		const auto loc = LocationName(a_ref);
		if (planet.empty()) return loc.empty() ? "—" : loc;
		if (loc.empty() || loc == planet) return planet;
		return loc + Tr("，") + planet;
	}
}

namespace Stats
{
	int PlayerLevel()
	{
		auto* p = Player();
		// the native reads the base NPC (+0x98) without a check; it can be missing before a save is loaded
		if (!p || !*reinterpret_cast<void* const*>(reinterpret_cast<std::uintptr_t>(p) + 0x98)) {
			return 0;
		}
		using fn_t = std::uint16_t (*)(void*, std::uint32_t, void*);
		return reinterpret_cast<fn_t>(kGetLevel.address())(nullptr, 0, p);
	}

	std::vector<Ui::InfoRow> Character()
	{
		std::vector<Ui::InfoRow> rows;
		auto*                    p = Player();
		if (!p) {
			return rows;
		}
		const int level = PlayerLevel();
		using gold_t = int (*)(void*, std::uint32_t, void*);
		const int credits = reinterpret_cast<gold_t>(kGetGoldAmount.address())(nullptr, 0, p);
		using xp_t = float (*)(std::uint32_t);
		const auto  xpFor = reinterpret_cast<xp_t>(kXPForLevel.address());
		const float xp = Value(p, kAvExperience);
		const float xpThis = xpFor(std::uint32_t(level));
		const float xpNext = xpFor(std::uint32_t(level + 1));

		const auto name = RefName(p);
		rows.push_back({ Tr("姓名"), name.empty() ? "—" : name });
		rows.push_back({ Tr("等级"), std::to_string(level) });
		// Experience may be the running total (>= the level's threshold) or the progress inside the level
		Ui::InfoRow xpRow{ Tr("经验") };
		if (std::isfinite(xp) && xpNext > xpThis) {
			const float into = xp >= xpThis ? xp - xpThis : xp;
			xpRow.value = Num(into) + " / " + Num(xpNext - xpThis);
			xpRow.fraction = std::clamp(into / (xpNext - xpThis), 0.0f, 1.0f);
		} else {
			xpRow.value = Num(xp);
		}
		rows.push_back(xpRow);
		rows.push_back({ Tr("信用币"), std::to_string(credits) });
		rows.push_back(Header(Tr("状态")));
		rows.push_back(Gauge(Tr("生命"), Value(p, kAvHealth), Value(p, kAvHealth, true)));
		rows.push_back(Gauge(Tr("氧气"), Value(p, kAvOxygen), Value(p, kAvOxygen, true)));
		rows.push_back({ Tr("负重上限"), Num(Value(p, kAvCarryWeight)) + " kg" });

		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("stats: player '{}' level {} xp {} (level {} at {}, {} at {}) credits {} health {}/{} o2 {}/{} carry {}",
				name, level, xp, level, xpThis, level + 1, xpNext, credits, Value(p, kAvHealth), Value(p, kAvHealth, true),
				Value(p, kAvOxygen), Value(p, kAvOxygen, true), Value(p, kAvCarryWeight));
		}
		return rows;
	}

	std::vector<Ui::InfoRow> Ship()
	{
		std::vector<Ui::InfoRow> rows;
		HomeShip                 ship;
		if (!ship.ref) {
			return rows;
		}
		void*      s = ship.ref;
		const auto name = RefName(s);
		rows.push_back({ Tr("名称"), name.empty() ? "—" : name });
		rows.push_back({ Tr("位置"), Place(s) });
		rows.push_back(Header(Tr("状态")));
		rows.push_back(Gauge(Tr("船体"), Value(s, kAvHealth), Value(s, kAvHealth, true)));
		const float shieldMax = Value(s, kAvShieldMaxHealth);
		rows.push_back(Gauge(Tr("护盾"), Value(s, kAvShieldHealth), shieldMax));
		rows.push_back(Gauge(Tr("跃迁燃料"), Value(s, kAvGravJumpFuel), Value(s, kAvGravJumpFuel, true)));
		rows.push_back(Header(Tr("性能")));
		rows.push_back({ Tr("跃迁距离"), Num(JumpRange(s)) + Tr(" 光年") });
		rows.push_back({ Tr("货舱容量"), Num(Value(s, kAvCarryWeight)) + " kg" });
		rows.push_back({ Tr("反应堆"), Num(Value(s, kAvMaxPower)) });
		rows.push_back({ Tr("船员"), Num(Value(s, kAvCrew)) });
		rows.push_back({ Tr("乘客舱位"), Num(Value(s, kAvPassengerSlots)) });

		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("stats: ship {:08X} '{}' hull {}/{} shield {}/{} fuel {}/{} jump {} cargo {} power {} crew {}",
				reinterpret_cast<RE::TESForm*>(s)->GetFormID(), name, Value(s, kAvHealth), Value(s, kAvHealth, true),
				Value(s, kAvShieldHealth), shieldMax, Value(s, kAvGravJumpFuel), Value(s, kAvGravJumpFuel, true),
				JumpRange(s), Value(s, kAvCarryWeight), Value(s, kAvMaxPower), Value(s, kAvCrew));
		}
		return rows;
	}

	std::vector<Ui::InfoRow> Location()
	{
		std::vector<Ui::InfoRow> rows;
		auto*                    p = Player();
		if (!p) {
			return rows;
		}
		const auto planet = PlanetName(p);
		const auto loc = LocationName(p);
		using ship_t = void* (*)(void*, bool);
		void* aboard = reinterpret_cast<ship_t>(kGetSpaceship.address())(p, true);
		const auto geo = CurrentGeo();
		rows.push_back(Header(Tr("当前位置")));
		rows.push_back({ Tr("星系"), geo.system.empty() ? "—" : geo.system });
		rows.push_back({ Tr("星球"), planet.empty() ? Tr("太空") : planet });
		rows.push_back({ Tr("地点"), loc.empty() ? "—" : loc });
		rows.push_back({ Tr("状态"), aboard ? Tr("在飞船上") : (planet.empty() ? Tr("太空中") : Tr("地面")) });
		rows.push_back({ "GPS", geo.gps ? Gallery::GpsText(geo) : Tr("无信号") });
		rows.push_back(Header(Tr("家园飞船")));
		{
			HomeShip ship;
			if (ship.ref) {
				const auto name = RefName(ship.ref);
				rows.push_back({ Tr("飞船"), name.empty() ? "—" : name });
				rows.push_back({ Tr("停靠"), Place(ship.ref) });
			} else {
				rows.push_back({ Tr("飞船"), "—" });
			}
		}
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("stats: player planet '{}' location '{}' system '{}' aboard {} gps {} {} {}", planet, loc, geo.system, aboard,
				geo.gps, geo.lat, geo.lon);
		}
		return rows;
	}
}

// ---- location / GPS, crew, scanner, outposts ----
//   BGSPlanet::Manager            ID 945580 (static object): +0x80 planet form ID, +0x98 lon, +0xA0 lat (radians,
//                                 landing-zone centre), +0x100 radius km; local positions are metres from that centre,
//                                 +X east, +Y north (outpost-backup project, verified in game)
//   BGSLocation                   +0xC0 parent location (Papyrus Location.GetParentLocations, FUN_141FE9F40)
//   TESObjectREFR                 +0x88 heading (radians, 0 = north, clockwise), +0x8C position, +0xB0 parent cell,
//                                 +0xC8 extra data list
//   TESObjectCELL                 +0x48 bit 0 interior (Papyrus Cell.IsInterior, ID 118114; CommonLibSF says +0x40)
//   ProcessLists                  ID 937584 (pointer): +0x60 u32 count, +0x68 u32* high-process actor handles
//   handle -> reference           ID 35638 (ref** out, const u32* handle), reference released with ID 38742
//   FindExtra                     ID 37878 (extra list, type); type 0xE2 on a ship = its crew: +0x18 u32 count,
//                                 +0x20 u32* actor handles (ObjectReference.GetAllCrewMembers, FUN_14206F3B0)
//   Actor.IsDead                  ID 116726 bool (vm, stack, actor)
//   Actor.IsHostileToActor        ID 116842 bool (vm, stack, actor, target)
//   Debug.ExecuteConsole          ID 117306 void (vm, stack, unused, BSFixedString*) -> runs a console line
//   Debug.Notification            ID 117311 void (vm, stack, unused, BSFixedString*)
//   Outpost beacons: references whose base is OutpostBeaconActivator (ACTI 002C60E9)

namespace
{
	constexpr REL::ID kPlanetManager{ 945580 };
	constexpr REL::ID kProcessLists{ 937584 };
	constexpr REL::ID kLookupHandle{ 35638 };
	constexpr REL::ID kFindExtra{ 37878 };
	constexpr REL::ID kIsDead{ 116726 };
	constexpr REL::ID kIsHostile{ 116842 };
	constexpr REL::ID kPlayIdle{ 116743 };    // Actor.PlayIdle; the VM is only used to report a missing actor, idle or AI process (+0x228)
	constexpr REL::ID kGetSitState{ 116731 };
	constexpr REL::ID kExecuteConsole{ 117306 };
	constexpr REL::ID kNotification{ 117311 };
	constexpr REL::ID kPlayMenuSound{ 114814 };   // WwiseEvent.PlayMenuSound(string) global, Starfield.exe+0x1F0AB40
	constexpr REL::ID kShakeController{ 117449 }; // Game.ShakeController(float, float, float), Starfield.exe+0x200FCA0
	constexpr REL::ID kAllForms{ 883341 };
	// Outpost beacon data (ExtraData type 0xBC; MatchOutpostName FUN_142077350 writes the name at +0x70, a
	// BSFixedString). FUN_140F51350(ref, create): with create = false a plain lookup, nullptr when not a beacon or none.
	constexpr REL::ID kOutpostData{ 73983 };
	// Actor.SheatheWeapon (FUN_141FCA870): actor->vfunc[0x9B0 / 8](actor, false). Actor.IsWeaponDrawn (ID 116861) is
	// (actor +0xFC & 7) >= 3: the weapon state (0 sheathed, 1-2 drawing, 3 drawn, 4+ sheathing).
	constexpr REL::ID kSheatheWeapon{ 116779 };

	constexpr std::uint32_t kBeaconBase = 0x002C60E9;
	constexpr std::uint8_t  kTypeREFR = 0x4A;
	constexpr std::uint8_t  kTypeACHR = 0x4B;

	template <class T>
	T At(const void* a_base, std::ptrdiff_t a_off)
	{
		return *reinterpret_cast<const T*>(reinterpret_cast<std::uintptr_t>(a_base) + a_off);
	}

	struct Pos
	{
		float x, y, z;
	};
	Pos PosOf(const void* a_ref) { return { At<float>(a_ref, 0x8C), At<float>(a_ref, 0x90), At<float>(a_ref, 0x94) }; }

	std::uint32_t FormID(const void* a_form) { return a_form ? reinterpret_cast<const RE::TESForm*>(a_form)->GetFormID() : 0; }

	bool Interior(const void* a_ref)
	{
		const void* cell = At<const void*>(a_ref, 0xB0);
		return cell && (At<std::uint8_t>(cell, 0x48) & 1);
	}

	void* PlanetOf(void* a_ref)
	{
		using fn_t = void* (*)(void*, std::uint32_t, void*);
		return a_ref ? reinterpret_cast<fn_t>(kGetCurrentPlanet.address())(nullptr, 0, a_ref) : nullptr;
	}

	// holds a reference resolved from a handle and releases it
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

	// high-process (loaded, near) actor handles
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

	// crew handles of a ship (extra data 0xE2)
	std::vector<std::uint32_t> CrewHandles(void* a_ship)
	{
		std::vector<std::uint32_t> out;
		void* list = a_ship ? At<void*>(a_ship, 0xC8) : nullptr;
		if (!list) return out;
		using fn_t = void* (*)(void*, std::uint8_t);
		void* extra = reinterpret_cast<fn_t>(kFindExtra.address())(list, 0xE2);
		if (!extra) return out;
		const auto  n = At<std::uint32_t>(extra, 0x18);
		const auto* h = At<const std::uint32_t*>(extra, 0x20);
		for (std::uint32_t i = 0; h && i < n && i < 256; ++i) out.push_back(h[i]);
		return out;
	}

	bool IsDead(void* a_actor)
	{
		using fn_t = bool (*)(void*, std::uint32_t, void*);
		return reinterpret_cast<fn_t>(kIsDead.address())(nullptr, 0, a_actor);
	}

	// Actor.IsPlayerTeammate (native ID 116853): actor +0x208 bit 26 (companions following the player)
	bool IsTeammate(const void* a_actor)
	{
		return At<std::uint8_t>(a_actor, 0x2E) == kTypeACHR && ((At<std::uint32_t>(a_actor, 0x208) >> 26) & 1);
	}

	bool IsHostile(void* a_actor, void* a_target)
	{
		using fn_t = bool (*)(void*, std::uint32_t, void*, void*);
		return reinterpret_cast<fn_t>(kIsHostile.address())(nullptr, 0, a_actor, a_target);
	}

	void RunNative(const REL::ID& a_id, const std::string& a_text)
	{
		RE::BSFixedString text{ a_text.c_str() };
		using fn_t = void (*)(void*, std::uint32_t, void*, const RE::BSFixedString*);
		reinterpret_cast<fn_t>(a_id.address())(nullptr, 0, nullptr, &text);
	}

	float Distance(const Pos& a, const Pos& b)
	{
		const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}

	std::string Meters(float a_m)
	{
		char buf[32];
		if (a_m >= 1000.0f) std::snprintf(buf, sizeof(buf), "%.1f km", a_m / 1000.0f);
		else std::snprintf(buf, sizeof(buf), "%.0f m", a_m);
		return buf;
	}

	// location names from the ref's location up to the root
	std::vector<std::string> LocationChain(void* a_ref)
	{
		std::vector<std::string> out;
		using fn_t = void* (*)(void*);
		void* loc = a_ref ? reinterpret_cast<fn_t>(kGetCurrentLocation.address())(a_ref) : nullptr;
		for (int i = 0; loc && i < 12; ++i, loc = At<void*>(loc, 0xC0)) {
			out.push_back(Name(loc));
		}
		return out;
	}

	// outpost beacon references (form IDs), from the all-forms map
	std::vector<std::uint32_t> ScanBeacons()
	{
		std::vector<std::uint32_t> out;
		auto*                      base = RE::TESForm::LookupByID(kBeaconBase);
		auto*                      map = *reinterpret_cast<std::uint8_t**>(kAllForms.address());
		if (!base || !map) return out;
		auto* lock = reinterpret_cast<RE::BSReadWriteLock*>(map + 0x30);
		lock->LockRead();
		const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(map + 0x10);
		const auto  capacity = *reinterpret_cast<const std::uint64_t*>(map + 0x18);
		for (std::uint64_t i = 0; entries && i < capacity && i < (1ull << 26); ++i) {
			const auto* e = entries + i * 0x18;
			// empty slot (next index -1): its pointer may be a removed form, see ScanQuests in quests.cpp
			if (*reinterpret_cast<const std::int32_t*>(e + 0x10) == -1) continue;
			const auto* form = *reinterpret_cast<const RE::TESForm* const*>(e + 8);
			if (!form || *reinterpret_cast<const std::uint32_t*>(e) != form->GetFormID()) continue;
			if (At<std::uint8_t>(form, 0x2E) == kTypeREFR && At<const void*>(form, 0x98) == base) {
				out.push_back(form->GetFormID());
			}
		}
		lock->UnlockRead();
		return out;
	}

	bool IsHuman(void* a_actor);  // below, with the other keyword checks

	// what a call to them needs: their base NPC, whether the phone knows their conversation, and whether they wait to
	// say something in person (the companion quest's "talk to" objective)
	// within a_range metres of the player and in the same place (an interior has coordinates of its own)
	bool NextToPlayer(void* a_ref, float a_range)
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0) || !At<void*>(a_ref, 0xB0)) return false;
		if ((Interior(p) || Interior(a_ref)) && At<void*>(p, 0xB0) != At<void*>(a_ref, 0xB0)) return false;
		if (!(Distance(PosOf(a_ref), PosOf(p)) <= a_range) || PlanetOf(a_ref) != PlanetOf(p)) return false;
		const auto high = HighActors();
		return std::any_of(high.begin(), high.end(), [&](std::uint32_t h) { return RefPtr(h).ref == a_ref; });
	}

	// Nothing is faster than light in this world, so only people close enough for a live talk can be phoned: aboard the
	// same ship or in the same place, or on / around the same planet. A place the game does not know counts as far.
	bool InReach(void* a_ref)
	{
		auto* p = Player();
		if (!p || !a_ref || !At<void*>(p, 0xB0)) return false;
		if (At<void*>(p, 0xB0) == At<void*>(a_ref, 0xB0)) return true;
		const void* mine = PlanetOf(p);
		return mine && PlanetOf(a_ref) == mine;
	}

	bool        HasKeyword(void* a_form, std::uint32_t a_keyword);  // these three below
	std::string Hex8(std::uint32_t a_id);
	double      GameHours();

	// ---- star systems ----
	struct PlaceStar
	{
		std::uint32_t form, star;
	};
	constexpr PlaceStar kStars[] = {
#include "stars.inc"
	};

	// what stands for the star a planet or a star system's location belongs to, 0 = not in the table
	std::uint32_t StarOfForm(std::uint32_t a_form)
	{
		const auto it = std::lower_bound(std::begin(kStars), std::end(kStars), a_form, [](const PlaceStar& s, std::uint32_t f) { return s.form < f; });
		return it != std::end(kStars) && it->form == a_form ? it->star + 1 : 0;  // the Sun's ID is 0
	}

	// the star system a reference is in, 0 = unknown. Worlds of other plugins are not in the table: the star system
	// among the locations around it stands for them
	std::uint32_t StarOf(void* a_ref)
	{
		if (!a_ref) return 0;
		if (const auto star = StarOfForm(FormID(PlanetOf(a_ref)))) return star;
		using fn_t = void* (*)(void*);
		void* loc = reinterpret_cast<fn_t>(kGetCurrentLocation.address())(a_ref);
		for (int i = 0; loc && i < 12; ++i, loc = At<void*>(loc, 0xC0)) {
			if (const auto star = StarOfForm(FormID(loc))) return star;
			if (HasKeyword(loc, 0x0000149F)) return FormID(loc) | 0x80000000u;  // LocTypeStarSystem
		}
		return 0;
	}

	// known to be in another star system than the player
	bool OtherSystem(std::uint32_t a_star)
	{
		const auto mine = a_star ? StarOf(Player()) : 0;
		return mine && mine != a_star;
	}

	// ---- couriers (courier.h) ----
	std::string CrewId(void* a_ref) { return "crew:" + Hex8(FormID(a_ref)); }

	// what the lists say about somebody in another star system: where they are only after a courier brought it
	std::string FarText(const std::string& a_who, std::uint32_t a_place, const std::string& a_where)
	{
		if (Courier::OnWay(a_who)) return Tr("不在本星系，信使在途中");
		return Courier::Knows(a_who, a_place) ? Tr("不在本星系：") + a_where : std::string(Tr("不在本星系，位置未知"));
	}

	// a call to them: what happens instead of it, for the call screen
	std::string FarCall(const std::string& a_who, std::uint32_t a_place, const std::string& a_where)
	{
		if (Courier::Knows(a_who, a_place)) return Tr("对方在") + a_where + Tr("。飞到那里再打。");
		if (Courier::OnWay(a_who)) return Tr("信使飞船还在途中。对方的位置一到，手机会通知你。");
		if (!Courier::Send(a_who, GameHours())) return {};
		REX::INFO("courier: sent to {}", a_who);
		return Tr("信使飞船已带着你的位置出发，约 30 分钟后带回对方的位置。");
	}

	// a person takes out a slate, reads and puts it away (the game's own idle, about 6 seconds, which removes the slate
	// itself). Not while they sit, hold a weapon, or just did it
	void LookAtSlate(void* a_ref)
	{
		static std::map<std::uint32_t, std::chrono::steady_clock::time_point> last;
		const auto now = std::chrono::steady_clock::now();
		auto&      at = last[FormID(a_ref)];
		using sit_t = int (*)(void*, std::uint32_t, void*);
		const bool busy = !IsHuman(a_ref) || (At<std::uint32_t>(a_ref, 0xFC) & 7) != 0 ||
		                  reinterpret_cast<sit_t>(kGetSitState.address())(nullptr, 0, a_ref) != 0;
		if (busy || !At<void*>(a_ref, 0x228) || (at.time_since_epoch().count() && now - at < std::chrono::seconds(8))) return;
		const auto* npc = At<const void*>(a_ref, 0x98);
		const bool  female = npc && Call::Voice(FormID(npc)).starts_with("npcf");
		auto*       idle = static_cast<void*>(RE::TESForm::LookupByID(female ? 0x00344FCF : 0x0003225B));  // ReadDataSlate_S01(_Female)
		if (!idle) return;
		at = now;
		using fn_t = bool (*)(void*, std::uint32_t, void*, void*);
		const bool ok = reinterpret_cast<fn_t>(kPlayIdle.address())(nullptr, 0, a_ref, idle);
		REX::INFO("call: {:08X} looks at a slate: {}", FormID(a_ref), ok);
	}

	void CallInfo(void* a_ref, Ui::Contact& a_c)
	{
		struct Wants
		{
			std::uint32_t npc, quest;
			std::uint16_t objective;
		};
		constexpr Wants kWants[] = { { 0x5983, 0x9E99, 10 }, { 0x5999, 0x26C5ED, 10 }, { 0x59A7, 0x23DF2A, 10 }, { 0x5787, 0x1C7187, 900 } };
		const auto* npc = At<const void*>(a_ref, 0x98);
		if (!npc) return;
		a_c.npc = FormID(npc);
		a_c.talk = Call::Has(a_c.npc);
		a_c.reach = InReach(a_ref);
		if (a_c.talk && !a_c.reach && OtherSystem(StarOf(a_ref))) {
			a_c.far = true;
			a_c.where = FarText(CrewId(a_ref), FormID(PlanetOf(a_ref)), Place(a_ref));
		}
		for (const auto& w : kWants) {
			if (w.npc == a_c.npc) a_c.wants = Quests::ObjectiveOpen(w.quest, w.objective);
		}
	}
}

namespace Stats
{
	// a_pos: position for lat / lon (the photo mode camera), else the player's
	Gallery::Geo GeoWith(const Pos* a_pos)
	{
		Gallery::Geo g;
		auto*        p = Player();
		if (!p || !At<void*>(p, 0xB0)) return g;  // no parent cell: no save loaded yet
		void* planet = PlanetOf(p);
		g.planet = Name(planet);
		const auto chain = LocationChain(p);
		if (!chain.empty() && chain[0] != g.planet) g.place = chain[0];
		// the star system: the first parent above the planet's location(s) with another name (the chain can hold the
		// planet name twice, e.g. 着陆区域 -> 霍金I -> 霍金I -> 霍金)
		bool seenPlanet = false;
		for (const auto& n : chain) {
			if (!g.planet.empty() && n == g.planet) {
				seenPlanet = true;
			} else if (seenPlanet && !n.empty()) {
				g.system = n;
				break;
			}
		}
		const auto* pm = reinterpret_cast<const std::uint8_t*>(kPlanetManager.address());
		const float radiusKm = At<float>(pm, 0x100);
		if (planet && At<std::uint32_t>(pm, 0x80) == FormID(planet) && radiusKm > 1.0f && !Interior(p)) {
			constexpr double toDeg = 180.0 / 3.14159265358979323846;
			const double     lon0 = At<double>(pm, 0x98) * toDeg, lat0 = At<double>(pm, 0xA0) * toDeg;
			const double     R = double(radiusKm) * 1000.0;
			const auto       pos = a_pos ? *a_pos : PosOf(p);
			g.lat = std::clamp(lat0 + pos.y / R * toDeg, -90.0, 90.0);
			g.lon = lon0 + pos.x / (R * std::max(0.01, std::cos(lat0 / toDeg))) * toDeg;
			while (g.lon > 180) g.lon -= 360;
			while (g.lon < -180) g.lon += 360;
			g.gps = std::isfinite(g.lat) && std::isfinite(g.lon);
		}
		if (auto* cal = RE::Calendar::GetSingleton()) {
			const float    h = cal->GetHour();
			const unsigned y = cal->GetYear() < 1000 ? cal->GetYear() + 2000 : cal->GetYear();
			char           buf[64];
			std::snprintf(buf, sizeof(buf), " %02d:%02d", int(h) % 24, int((h - std::floor(h)) * 60.0f) % 60);
			g.date = Lang::Date(y, unsigned(cal->GetMonth()), unsigned(cal->GetDay())) + buf;
		}
		return g;
	}

	Gallery::Geo CurrentGeo() { return GeoWith(nullptr); }

	std::vector<Ui::Contact> CompanionsWaiting()
	{
		std::vector<Ui::Contact> out;
		auto*                    p = Player();
		if (!p) return out;
		for (const std::uint32_t id : { 0x5986u, 0x29D488u, 0x59A9u, 0x5788u }) {  // Sarah, Sam, Andreja, Barrett
			auto* ref = static_cast<void*>(RE::TESForm::LookupByID(id));
			if (!ref || At<std::uint8_t>(ref, 0x2E) != kTypeACHR) continue;
			Ui::Contact c;
			c.formID = id;
			CallInfo(ref, c);
			if (!c.wants || !c.talk || IsDead(ref)) continue;
			c.name = RefName(ref);
			// next to the player they say it themselves; a follower who fell behind is still with them
			if (NextToPlayer(ref, IsTeammate(ref) ? 100.0f : 30.0f)) c.distance = Distance(PosOf(ref), PosOf(p));
			if (!c.far) c.where = c.distance >= 0 ? Tr("附近 ") + Meters(c.distance) : Place(ref);
			out.push_back(std::move(c));
		}
		return out;
	}

	std::vector<Ui::Contact> Contacts()
	{
		std::vector<Ui::Contact> out;
		auto*                    p = Player();
		if (!p) return out;
		HomeShip   ship;
		const auto me = PosOf(p);
		const auto high = HighActors();
		void*      myPlanet = PlanetOf(p);
		// ship crew (extra data 0xE2) plus companions following the player (loaded teammates)
		auto handles = CrewHandles(ship.ref);
		for (const auto h : high) {
			RefPtr a(h);
			if (a.ref && a.ref != p && IsTeammate(a.ref) && std::find(handles.begin(), handles.end(), h) == handles.end()) {
				handles.push_back(h);
			}
		}
		for (const auto h : handles) {
			RefPtr a(h);
			if (!a.ref || a.ref == p) continue;
			Ui::Contact c;
			c.formID = FormID(a.ref);
			c.name = RefName(a.ref);
			if (c.name.empty() || c.name == "Crew" || c.name == "船员") continue;  // unnamed (generic or temporary) followers
			c.dead = IsDead(a.ref);
			CallInfo(a.ref, c);
			const bool loaded = std::find(high.begin(), high.end(), h) != high.end();
			if (loaded && PlanetOf(a.ref) == myPlanet) {
				c.distance = Distance(PosOf(a.ref), me);
				c.where = Tr("附近 ") + Meters(c.distance);
			} else if (!c.far) {
				c.where = Place(a.ref);
			}
			out.push_back(std::move(c));
		}
		std::stable_sort(out.begin(), out.end(), [](const Ui::Contact& a, const Ui::Contact& b) {
			if ((a.distance >= 0) != (b.distance >= 0)) return a.distance >= 0;
			return a.name < b.name;
		});
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("stats: {} contacts (ship crew + following companions)", out.size());
			for (const auto& c : out) REX::INFO("stats:   {:08X} '{}' {} dead {}", c.formID, c.name, c.where, c.dead);
		}
		return out;
	}

	bool Summon(std::uint32_t a_formID)
	{
		if (!a_formID) return false;
		char cmd[48];
		std::snprintf(cmd, sizeof(cmd), "%08X.moveto player", a_formID);
		REX::INFO("contacts: console '{}'", cmd);
		RunNative(kExecuteConsole, cmd);
		return true;
	}

	std::vector<Ui::Blip> Radar(float a_range)
	{
		std::vector<Ui::Blip> out;
		auto*                 p = Player();
		if (!p) return out;
		const auto  me = PosOf(p);
		const float heading = At<float>(p, 0x88);
		const float s = std::sin(heading), c = std::cos(heading);
		HomeShip    ship;
		const auto  crew = CrewHandles(ship.ref);
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR) continue;
			const auto  pos = PosOf(a.ref);
			const float dx = pos.x - me.x, dy = pos.y - me.y;
			const float d = Distance(pos, me);
			if (!(d <= a_range)) continue;
			Ui::Blip b;
			b.name = RefName(a.ref);
			if (b.name.empty()) b.name = Tr("未知");
			b.right = dx * c - dy * s;
			b.forward = dx * s + dy * c;
			b.distance = d;
			if (IsDead(a.ref)) b.kind = 3;
			else if (IsTeammate(a.ref) || std::find(crew.begin(), crew.end(), h) != crew.end()) b.kind = 2;
			else if (IsHostile(a.ref, p)) b.kind = 1;
			out.push_back(std::move(b));
		}
		std::sort(out.begin(), out.end(), [](const Ui::Blip& a, const Ui::Blip& b) { return a.distance < b.distance; });
		if (out.size() > 60) out.resize(60);
		return out;
	}

	// the outpost's own name (what the player named it in build mode); "" if it has none
	std::string OutpostName(void* a_beacon)
	{
		using fn_t = void* (*)(void*, bool);
		const auto* data = static_cast<const std::uint8_t*>(reinterpret_cast<fn_t>(kOutpostData.address())(a_beacon, false));
		if (!data || !At<const void*>(data, 0x70)) return {};
		const char* s = reinterpret_cast<const RE::BSFixedString*>(data + 0x70)->c_str();
		return s ? s : "";
	}

	std::vector<Ui::InfoRow> Outposts()
	{
		static std::vector<std::uint32_t>            beacons;
		static std::chrono::steady_clock::time_point scanned{};
		const auto                                   now = std::chrono::steady_clock::now();
		bool                                         logNames = false;
		if (scanned == std::chrono::steady_clock::time_point{} || now - scanned > std::chrono::seconds(30)) {
			beacons = ScanBeacons();
			scanned = now;
			logNames = true;
			REX::INFO("stats: {} outpost beacons", beacons.size());
		}
		std::vector<Ui::InfoRow> rows;
		auto*                    p = Player();
		void*                    myPlanet = p ? PlanetOf(p) : nullptr;
		int                      n = 0;
		for (const auto id : beacons) {
			auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
			if (!ref) continue;
			// the outpost's name lives in its beacon data; the reference's own name is the beacon object's
			const auto  outpost = OutpostName(ref);
			// the player's outposts are references made in play (FF......) and always get a name; beacons placed by the
			// game or a mod (quest / fleet locations, templates) have neither: not the player's
			if ((id >> 24) != 0xFF && outpost.empty()) {
				if (logNames) REX::INFO("outpost {:08X}: skipped (placed by a plugin, no outpost name)", id);
				continue;
			}
			const char* dn = ref->GetDisplayFullName();
			const auto  refName = dn && *dn ? std::string(dn) : RefName(ref);
			std::string name = !outpost.empty() ? outpost : refName;
			++n;
			if (name.empty()) name = Tr("哨站 ") + std::to_string(n);
			void*      planet = PlanetOf(ref);
			const auto planetName = Name(planet);
			const auto chain = LocationChain(ref);
			if (logNames) {
				REX::INFO("outpost {:08X}: name '{}' ref name '{}' location '{}'", id, outpost, refName, chain.empty() ? "" : chain[0]);
			}
			rows.push_back({ name, "", -1.0f, true });
			rows.push_back({ Tr("星球"), planetName.empty() ? "—" : planetName });
			if (!chain.empty() && !chain[0].empty() && chain[0] != planetName) rows.push_back({ Tr("地点"), chain[0] });
			if (p && planet && planet == myPlanet && !Interior(p)) {
				rows.push_back({ Tr("距离"), Meters(Distance(PosOf(ref), PosOf(p))) });
			}
		}
		return rows;
	}

	Signal NetSignal()
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0)) return {};
		Signal sig = LocationNetwork();  // city, station, outpost, settled planet
		using ship_t = void* (*)(void*, bool);
		if (reinterpret_cast<ship_t>(kGetSpaceship.address())(p, true)) {
			return sig.bars >= 3 ? sig : Signal{ 3, "飞船中继" };
		}
		// friendly living people within 150 m: humans only (ActorTypeHuman, a keyword of HumanRace and
		// HumanCrowdRace), not creatures or robots
		const auto me = PosOf(p);
		int        people = 0, actors = 0;
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR) continue;
			if (!(Distance(PosOf(a.ref), me) <= 150.0f) || IsDead(a.ref) || IsHostile(a.ref, p)) continue;
			++actors;
			if (IsHuman(a.ref)) ++people;
		}
		static int lastLogged = -1;
		if (actors >= 3 && people * 100 + actors != lastLogged) {
			lastLogged = people * 100 + actors;
			REX::INFO("web: {} friendly actors within 150 m, {} of them human", actors, people);
		}
		const Signal mesh = people >= 12 ? Signal{ 4, "城市网络" } : people >= 5 ? Signal{ 3, "定居点网络" } : people >= 2 ? Signal{ 1, "附近设备" } : Signal{};
		if (mesh.bars > sig.bars) sig = mesh;
		// the home ship's relay, outside on the same planet
		if (!Interior(p)) {
			HomeShip ship;
			void*    planet = PlanetOf(p);
			if (ship.ref && planet && PlanetOf(ship.ref) == planet) {
				const float d = Distance(PosOf(ship.ref), me);
				const int   bars = d < 200.0f ? 3 : d < 400.0f ? 2 : d < 800.0f ? 1 : 0;  // 600..800 m: still one bar
				if (bars > sig.bars) sig = { bars, "飞船中继" };
			}
		}
		return sig;
	}

	std::map<std::string, std::string> WebVars()
	{
		std::map<std::string, std::string> v;
		auto*                               p = Player();
		if (!p || !At<void*>(p, 0xB0)) return v;
		const auto name = RefName(p);
		v["name"] = name.empty() ? Tr("旅行者") : name;
		v["level"] = std::to_string(PlayerLevel());
		using gold_t = int (*)(void*, std::uint32_t, void*);
		v["credits"] = std::to_string(reinterpret_cast<gold_t>(kGetGoldAmount.address())(nullptr, 0, p));
		const auto geo = CurrentGeo();
		v["system"] = geo.system.empty() ? "—" : geo.system;
		v["planet"] = geo.planet.empty() ? Tr("太空") : geo.planet;
		v["place"] = !geo.place.empty() ? geo.place : !geo.planet.empty() ? geo.planet : Tr("太空");
		v["date"] = geo.date;
		return v;
	}

	std::vector<Web::Block> Blocks(const std::vector<Ui::InfoRow>& a_rows)
	{
		std::vector<Web::Block> out;
		for (const auto& r : a_rows) {
			out.push_back(r.header ? Web::Heading(r.label) : Web::Pair(r.label, r.value, r.fraction));
		}
		return out;
	}

	void HudNotify(const std::string& a_utf8) { RunNative(kNotification, a_utf8); }

	void Console(const std::string& a_line, bool a_log)
	{
		if (a_log) REX::INFO("console: {}", a_line);
		RunNative(kExecuteConsole, a_line);
	}

	std::uint32_t CurrentLocationId()
	{
		auto* p = Player();
		using fn_t = void* (*)(void*);
		return p ? FormID(reinterpret_cast<fn_t>(kGetCurrentLocation.address())(p)) : 0;
	}

	int WeaponState()
	{
		const auto* p = Player();
		return p ? (At<std::uint8_t>(p, 0xFC) & 7) : 0;
	}

	// Actor.IsSneaking (native FUN_141FD1420) -> FUN_1418E7660 (ID 100547)(actor)
	bool IsSneaking()
	{
		auto* p = Player();
		if (!p) return false;
		using fn_t = bool (*)(void*);
		static const REL::Relocation<fn_t> isSneaking{ REL::ID(100547) };
		return isSneaking(p);
	}

	void SheatheWeapon()
	{
		auto* p = Player();
		if (!p) return;
		using fn_t = void (*)(void*, std::uint32_t, void*);
		reinterpret_cast<fn_t>(kSheatheWeapon.address())(nullptr, 0, p);
	}

	// The native returns early while the audio system is not up, and only touches the VM argument to log an empty
	// name, so callers must pass a non-empty ID.
	void PlayUiSound(const char* a_id)
	{
		if (a_id && *a_id) RunNative(kPlayMenuSound, a_id);
	}

	// the native clamps both strengths to 0..1 and starts both motors (small = high frequency)
	void Rumble(float a_small, float a_big, float a_seconds)
	{
		using fn_t = void (*)(void*, std::uint32_t, void*, float, float, float);
		reinterpret_cast<fn_t>(kShakeController.address())(nullptr, 0, nullptr, a_small, a_big, a_seconds);
	}
}

// ---- SolNet: location-keyword signal, bank ledger, shop, companion feed ----
//   Form.HasKeyword          ID 117988 (FUN_14204D6F0) bool (vm, stack, form, keyword); the VM is only used to report
//                            a None keyword
//   Starfield.esm keywords   LocTypeSettlement 00022611 (47 locations: cities, towns and their buildings),
//                            LocTypeStarstation 0001674D, LocTypeOutpost 000234F1, LocTypePlayerHouse 002EF272,
//                            LocTypeSettledPlanet 00062F2F (11 planets). Not LocTypeMajorOrbital 00070A54: every
//                            planet and moon has it (1692), so it gave a full signal anywhere on a planet.
//   Companion affinity       AVIF COM_Affinity 000A1B80 (story gates at 100 .. 800), COM_AffinityLevel 002B5EC8
//                            (0 neutral, 1 friendship, 2 affection, 3 commitment)
//   Purchases                ObjectReference.AddItem / RemoveItem are latent natives (they queue a functor that
//                            answers the VM), so the shop uses the console: "player.removeitem 0000000F <price>",
//                            "<ship>.additem <item> <count>"

namespace
{
	constexpr REL::ID       kHasKeyword{ 117988 };
	constexpr std::uint32_t kKwSettlement = 0x00022611, kKwStarstation = 0x0001674D, kKwOutpost = 0x000234F1, kKwPlayerHouse = 0x002EF272, kKwSettledPlanet = 0x00062F2F;
	constexpr std::uint32_t kAvAffinity = 0x000A1B80, kAvAffinityLevel = 0x002B5EC8;

	bool HasKeyword(void* a_form, std::uint32_t a_keyword)
	{
		auto* kw = RE::TESForm::LookupByID(a_keyword);
		if (!a_form || !kw) return false;
		using fn_t = bool (*)(void*, std::uint32_t, void*, void*);
		return reinterpret_cast<fn_t>(kHasKeyword.address())(nullptr, 0, a_form, kw);
	}

	// ActorTypeHuman (0025E194) is on HumanRace and HumanCrowdRace; an actor reference answers for its race's
	// keywords like Papyrus "akActor.HasKeyword(ActorTypeHuman)"
	bool IsHuman(void* a_actor) { return HasKeyword(a_actor, 0x0025E194); }
	// ActorTypeRobot (002702C9) is on every robot race: Model A / S / T, mini bots, the DLC and Creations ones
	bool IsRobot(void* a_actor) { return HasKeyword(a_actor, 0x002702C9); }

	// the best network the player's location chain offers
	Stats::Signal LocationSignal(void* a_player)
	{
		Stats::Signal best;
		using fn_t = void* (*)(void*);
		void* loc = reinterpret_cast<fn_t>(kGetCurrentLocation.address())(a_player);
		for (int i = 0; loc && i < 12; ++i, loc = At<void*>(loc, 0xC0)) {
			Stats::Signal s;
			if (HasKeyword(loc, kKwSettlement)) s = { 4, "城市网络" };
			else if (HasKeyword(loc, kKwStarstation)) s = { 3, "空间站网络" };
			else if (HasKeyword(loc, kKwOutpost) || HasKeyword(loc, kKwPlayerHouse)) s = { 2, "哨站中继" };
			else if (HasKeyword(loc, kKwSettledPlanet)) s = { 1, "行星网络" };
			if (s.bars > best.bars) best = s;
		}
		return best;
	}

	int Credits(void* a_player)
	{
		using gold_t = int (*)(void*, std::uint32_t, void*);
		return a_player ? reinterpret_cast<gold_t>(kGetGoldAmount.address())(nullptr, 0, a_player) : 0;
	}

	// Credits for the ledger, -1 when the balance can't be read now. GetGoldAmount (FUN_140B7D430) read-locks the
	// reference's inventory list (ref+0xA0, lock at +0xA8) and adds up the stacks of form 0000000F; when the list is
	// not there (a load, a cell or ship transition) it falls back to the base form's container, which reads 0 for the
	// player. That is no balance: skip it.
	long long LedgerCredits(void* a_player)
	{
		if (!a_player || !At<void*>(a_player, 0xA0)) return -1;
		return Credits(a_player);
	}

	// 12345 -> "12,345"
	std::string Grouped(long long a_v)
	{
		std::string d = std::to_string(a_v < 0 ? -a_v : a_v);
		for (int i = int(d.size()) - 3; i > 0; i -= 3) d.insert(std::size_t(i), ",");
		return (a_v < 0 ? "-" : "") + d;
	}

	std::string Hex8(std::uint32_t a_id)
	{
		char buf[16];
		std::snprintf(buf, sizeof(buf), "%08X", a_id);
		return buf;
	}

	// ---- bank ledger (ledger.cpp): Documents\My Games\Starfield\PhoneBank\<character ID>\ ----
	// BGSSaveLoadManager (singleton ID 883588) +0x108: the current character's ID, the 8 hex digits in save names
	// ("Save12_2CE2B0E9_0_..."). Found in the save name builder FUN_14184EEC0: sprintf("%s%u_%08X%s%s_...", kind,
	// number, *(u32*)(manager + 0x108), flags, name in hex, ...). Loading a save sets it to that save's character.
	constexpr REL::ID kSaveLoadManager{ 883588 };

	std::string g_bankKey;        // folder of the open ledger
	long long   g_seenCredits = -1;  // balance at the last BankTick
	std::string g_pendingWhat;    // label for the next drop of g_pendingAmount (a shop purchase)
	long long   g_pendingAmount = 0;  // the expected drop (a payment), negative for a rise (a sale)
	std::chrono::steady_clock::time_point g_pendingUntil{};  // the label is dropped after this
	// a new balance waits here until it holds: menus and loads briefly read 0 credits and then the old balance again
	long long                             g_candCredits = -1;  // balance seen but not in the ledger yet
	double                                g_candHours = -1;    // game time when it was first seen
	std::chrono::steady_clock::time_point g_candSince{};       // real time when it was first seen
	constexpr auto                        kSettle = std::chrono::seconds(2);

	std::uint32_t CharacterId()
	{
		const auto* mgr = *reinterpret_cast<const std::uint8_t* const*>(kSaveLoadManager.address());
		return mgr ? At<std::uint32_t>(mgr, 0x108) : 0;
	}

	// game time in hours (months counted as 31 days: only the order matters)
	double GameHours()
	{
		auto* cal = RE::Calendar::GetSingleton();
		return cal ? ((double(cal->GetYear()) * 12 + cal->GetMonth()) * 31 + cal->GetDay()) * 24 + cal->GetHour() : -1;
	}

	std::filesystem::path BankRoot()
	{
		const auto dir = Gallery::Dir();  // ...\My Games\Starfield\PhoneCamera
		return dir.empty() ? std::filesystem::path{} : std::filesystem::path(dir).parent_path();
	}

	// "2330年11月28日 14:30 · 网购：…" / "= 12,450" rows of the ledger
	Web::Block LedgerRow(const Ledger::Entry& a_e)
	{
		std::string       label = a_e.date;
		const std::string what = a_e.load ? std::string(Tr("读取存档")) : !a_e.what.empty() ? std::string(Tr(a_e.what.c_str())) : a_e.place;
		if (!what.empty()) label += (label.empty() ? "" : " · ") + what;
		std::string value = a_e.load ? "= " + Grouped(a_e.balance) : (a_e.delta > 0 ? "+" : "") + Grouped(a_e.delta);
		return Web::Pair(std::move(label), std::move(value));
	}

	// ---- shop ----
	std::uint32_t                                    g_payToken = 0;
	std::map<std::uint32_t, std::vector<Web::Block>> g_receipts;  // token -> receipt (a token pays once)

	struct Order
	{
		std::uint32_t item = 0;
		int           count = 0, price = 0;
		std::uint32_t token = 0;
	};
	// "@buy:0000ABF9:5:400" / "@pay:0000ABF9:5:400:7"
	Order ParseOrder(const std::string& a_id)
	{
		Order       o;
		const auto  colon = a_id.find(':');
		const char* p = colon == std::string::npos ? "" : a_id.c_str() + colon + 1;
		char*       end = nullptr;
		o.item = std::uint32_t(std::strtoul(p, &end, 16));
		if (end && *end == ':') o.count = int(std::strtol(end + 1, &end, 10));
		if (end && *end == ':') o.price = int(std::strtol(end + 1, &end, 10));
		if (end && *end == ':') o.token = std::uint32_t(std::strtoul(end + 1, &end, 10));
		return o;
	}

	// a sellable order: a real item other than credits, 1..1000 of it, for at least 1 credit
	constexpr std::uint32_t kCredits = 0x0000000F;
	bool ValidOrder(const Order& a_o, const RE::TESForm* a_item, const std::string& a_name)
	{
		return a_item && !a_name.empty() && a_o.item != kCredits && a_o.count >= 1 && a_o.count <= 1000 && a_o.price >= 1;
	}
	std::uint32_t g_minToken = 1;  // tokens below this were dropped from g_receipts: expired

	// ---- Crewline (feed.cpp): posts by the people the player knows ----
	const char* LevelName(int a_level)
	{
		switch (a_level) {
		case 1: return "友谊";
		case 2: return "好感";
		case 3: return "承诺";
		default: return "中立";
		}
	}

	struct Mate
	{
		Feed::Person person;
		float        affinity = 0;
		int          level = 0;
		bool         hasAffinity = false;
		bool         dead = false;
		std::uint32_t npc = 0;  // base NPC: whose lines they say (chatter.h)
	};

	Mate MateOf(const Feed::Person& a_p)
	{
		Mate m;
		m.person = a_p;
		if (auto* ref = RE::TESForm::LookupByID(a_p.id); ref && At<std::uint8_t>(ref, 0x2E) == kTypeACHR) {
			const float a = Value(ref, kAvAffinity), l = Value(ref, kAvAffinityLevel);
			m.hasAffinity = std::isfinite(a) && (a > 0 || (std::isfinite(l) && l > 0));
			m.affinity = std::isfinite(a) ? a : 0;
			m.level = std::isfinite(l) ? std::clamp(int(l), 0, 3) : 0;
			m.dead = IsDead(ref);
			if (const auto* npc = At<const void*>(ref, 0x98)) m.npc = FormID(npc);
			m.person.robot = m.person.robot || IsRobot(ref);
		}
		return m;
	}

	std::uint32_t Mix(std::uint64_t a_a, std::uint64_t a_b)
	{
		std::uint64_t h = (a_a + 0x9E3779B97F4A7C15ull) ^ (a_b * 0xBF58476D1CE4E5B9ull);
		h ^= h >> 31;
		h *= 0x94D049BB133111EBull;
		h ^= h >> 29;
		return std::uint32_t(h);
	}

	// post templates (Chinese source text, Tr() for English). {name} {planet} {place} are filled by the browser;
	// {quest} {goal} {at} {item} {level} {who} {headline} {where} here.
	const std::vector<const char*>& Templates(const std::string& a_kind)
	{
		static const std::map<std::string, std::vector<const char*>> t = {
			{ "quest_new", { "听说{name}接手了「{quest}」。需要人手的话，算我一个。", "「{quest}」？这活可不轻松。{name}，小心点。",
							   "刚看到{name}的新目标：{goal}。祝顺利。", "又有新麻烦找上{name}了——「{quest}」。我们什么时候出发？",
							   "{name}最近在忙「{quest}」。我帮忙查了点资料。", "「{quest}」……我有种预感，这事没那么简单。" } },
			{ "quest_done", { "「{quest}」这一步搞定了：{goal}。干得漂亮，{name}。", "{name}又办成了一件事。{goal}——这事我能吹好几天。",
								"听说「{quest}」有进展了。今晚请大家喝一杯？", "看到{name}完成了「{quest}」的目标，我就知道没跟错人。",
								"{goal}。就这么简单？{name}从不让人失望。", "「{quest}」又往前推了一步。继续！" } },
			{ "quest_fail", { "「{quest}」没成……没关系，{name}，下次一定。", "失败也是经验。{goal}这一步，我们换个办法。",
								"有时候事情就是不顺。{name}，别太往心里去。" } },
			{ "level", { "{name}升到 {level} 级了！我就说这人有前途。", "{level} 级的{name}。下次出任务我可以少操点心了。",
						   "又变强了，{name}。{level} 级，恭喜。", "庆祝{name}达到 {level} 级——这次我请客。" } },
			{ "arrive", { "到{at}了。空气闻起来不一样。", "{name}带我们来了{at}。先找个地方补给。", "来过{at}吗？我有个老朋友在这儿。",
							"{at}的风景不错，拍了张照。", "降落在{at}。有人想先去酒吧吗？", "{at}……希望这次一切顺利。" } },
			{ "buy", { "{name}又在星网商城下单了：{item}。钱包还好吗？", "收到一批货：{item}。货舱快满了，{name}。", "{item}到了。有备无患。" } },
			// a photo: by someone who was there (FeedEvent); "photo_in" when they stood in front of the camera
			{ "photo", { "{name}在{at}拍了张照片。构图不错嘛。", "{name}又停下来拍照了。我等着就是。", "{at}确实值得拍一张。" } },
			{ "photo_in", { "又被{name}拍进照片里了。下次提前说一声！", "{name}刚才是在拍我吗？给我看看。", "拍我之前能不能先让我准备一下？" } },
			{ "mission", { "接了个新活：「{quest}」。报酬应该不错。", "{name}从任务板上挑了「{quest}」。我去准备装备。",
							 "「{quest}」……听起来有点意思。", "又一单生意：「{quest}」。出发！" } },
			{ "meet", { "{name}认识了{who}。人脉越来越广了。", "听说{name}和{who}聊上了。新朋友？", "{who}？我听说过这个人。" } },
			{ "ssnn", { "刚在 SSNN 上看到：{headline}", "SSNN 报道了：{headline} 这事你们怎么看？", "{headline}——星系里总有新鲜事。",
						  "有人看到这条新闻了吗？{headline}" } },
			// daily posts: crew and companions by affinity level, people the player met elsewhere
			{ "daily0", { "在{place}待了一天。还算安静。", "又一次跃迁。希望这次的目的地值得。", "修好了船上一块松动的面板。小事一桩。",
							"又是普通的一天。检查装备，吃饭，睡觉。", "在{place}附近转了转。" } },
			{ "daily1", { "和{name}一起在{planet}跑了一圈，靴子里全是土。", "{name}今天的判断不错。记下了。",
							"有人问我为什么跟着{name}。我说：总比坐办公室强。", "和{name}一起出任务总有意外收获。" } },
			{ "daily2", { "看着{planet}的地平线，突然觉得这一路很值。", "{name}，下次着陆前记得吃点东西。", "今天有点想多说几句。算了，回船上再说。",
							"有{name}在，我睡得踏实多了。" } },
			{ "daily3", { "不管去哪个星系，只要和{name}一起就好。", "把今天的星空拍了下来。留给{name}。", "{name}，谢谢你。", "{name}，今天也辛苦了。" } },
			{ "daily_acq", { "{where}今天很热闹。", "还记得在{where}遇到的那个旅行者吗？就是{name}。", "{where}的物价又涨了。",
								  "今天在{where}值班，平安无事。", "好久没见到{name}了，下次来{where}找我。", "听说外面不太平。还是{where}待着舒服。" } },
		};
		static const std::vector<const char*> none;
		const auto it = t.find(a_kind);
		return it == t.end() ? none : it->second;
	}

	std::string Fill(std::string a_text, std::initializer_list<std::pair<const char*, std::string>> a_vars)
	{
		for (const auto& [key, value] : a_vars) {
			const std::string tag = std::string("{") + key + "}";
			for (auto at = a_text.find(tag); at != std::string::npos; at = a_text.find(tag, at + value.size())) a_text.replace(at, tag.size(), value);
		}
		return a_text;
	}

	// ---- SSNN ----
	constexpr REL::ID kIsStageDone{ 68530 };  // FUN_140D0DBD0 (quest, u16 stage) -> bool: Quest.IsStageDone's core

	bool StageDone(std::uint32_t a_quest, std::uint32_t a_stage)
	{
		auto* q = RE::TESForm::LookupByID(a_quest);
		if (!q || At<std::uint8_t>(q, 0x2E) != 0x5B || a_stage > 0xFFFF) return false;
		using fn_t = bool (*)(const void*, std::uint16_t);
		return reinterpret_cast<fn_t>(kIsStageDone.address())(q, std::uint16_t(a_stage));
	}

	constexpr const char* kWebFolder = "Data\\SFSE\\Plugins\\PhoneTest\\web";
	constexpr const char* kLocalization = "Data\\Starfield - Localization.ba2";

	// SSNN text languages to try, in order: the phone's language when the game has strings for it, then the game's
	// text language, then English
	std::vector<std::string> NewsLangs()
	{
		std::vector<std::string> langs;
		auto add = [&](const std::string& a_code) {
			if (std::find(langs.begin(), langs.end(), a_code) == langs.end()) langs.push_back(a_code);
		};
		if (Lang::IsGameStringsCode(Lang::Code())) add(Lang::Code());
		add(Lang::StringsCode());
		add("en");
		return langs;
	}

	// ---- phone calls (call.h) ----
	// the audio codebooks of the voice files, copied out of the game once: 599 pointers (the last = the end) to about
	// 72 KB of constant data, one codebook after another. Without them a call has text only.
	constexpr REL::ID kCodebooks{ 772530 };

	void LoadCodebooks()
	{
		static bool tried = false;
		if (std::exchange(tried, true)) return;
		const auto  base = kCodebooks.address() - kCodebooks.offset();
		const auto  size = std::uintptr_t(At<std::uint32_t>(reinterpret_cast<const void*>(base + At<std::uint32_t>(reinterpret_cast<const void*>(base), 0x3C)), 0x50));
		const auto* at = reinterpret_cast<const std::uintptr_t*>(kCodebooks.address());
		bool        ok = true;
		for (std::size_t i = 0; ok && i <= Wem::kCodebooks; ++i) {
			ok = at[i] >= base && at[i] < base + size && (i == 0 || at[i] > at[i - 1]) && at[i] - at[0] < 100000;
		}
		if (ok) {
			std::vector<std::uint32_t> starts;
			for (std::size_t i = 0; i <= Wem::kCodebooks; ++i) starts.push_back(std::uint32_t(at[i] - at[0]));
			const auto* data = reinterpret_cast<const std::uint8_t*>(at[0]);
			ok = Wem::SetCodebooks({ data, data + starts.back() }, starts);
		}
		REX::INFO("call: voice codebooks {}", ok ? "read" : "not found; calls have text only");
	}

	// is a call condition (call.h, Terms) true now?
	bool CallTerm(void* a_ref, const std::string& a_term)
	{
		char*      end = nullptr;
		const auto id = std::uint32_t(std::strtoul(a_term.c_str() + 1, &end, 16));
		if (a_term[0] == 's' && *end == ':') {
			const auto stage = std::uint32_t(std::strtoul(end + 1, &end, 10));
			return *end == '=' && StageDone(id, stage) == (end[1] == '1');
		}
		if (a_term[0] == 'q' && *end == '=') {
			const auto* q = RE::TESForm::LookupByID(id);
			const bool  done = q && At<std::uint8_t>(q, 0x2E) == 0x5B && ((At<std::uint32_t>(q, 0x114) >> 1) & 1);
			return done == (end[1] == '1');
		}
		if (a_term[0] != 'a' || !*end) return false;
		const char  op = *end++;
		const float have = Value(a_ref, id);
		const auto* cal = RE::Calendar::GetSingleton();
		const float want = *end == 'D' ? (cal ? cal->GetDaysPassedExact() : 0.0f) : float(std::atof(end));
		if (!std::isfinite(have)) return false;
		switch (op) {
		case '=': return have == want;
		case '!': return have != want;
		case '>': return have > want;
		case '}': return have >= want;
		case '<': return have < want;
		case '{': return have <= want;
		default: return false;
		}
	}

	// stories seen unlocked, with the game date they were first seen (PhoneBank\<character>\ssnn.tsv)
	struct Seen
	{
		std::string date;
		double      hours = -1;
		int         order = 0;
	};
	std::map<std::uint32_t, Seen> g_seen;
	bool                          g_seenBaseline = false;  // the first check of a character records silently
	std::filesystem::path         g_charDir;

	void LoadSeen()
	{
		g_seen.clear();
		g_seenBaseline = false;
		std::ifstream in(g_charDir / L"ssnn.tsv", std::ios::binary);
		int           order = 0;
		for (std::string line; std::getline(in, line);) {
			const auto tab1 = line.find('\t'), tab2 = line.find('\t', tab1 + 1);
			if (tab1 == std::string::npos || tab2 == std::string::npos) continue;
			Seen s;
			s.hours = std::atof(line.substr(tab1 + 1, tab2 - tab1 - 1).c_str());
			s.date = line.substr(tab2 + 1);
			if (!s.date.empty() && s.date.back() == '\r') s.date.pop_back();
			s.order = ++order;
			g_seen[std::uint32_t(std::strtoul(line.substr(0, tab1).c_str(), nullptr, 16))] = s;
			g_seenBaseline = true;
		}
	}

	bool TextReady()
	{
		if (!Ssnn::LoadTable(std::filesystem::path(kWebFolder) / "ssnn.tsv")) return false;
		const auto langs = NewsLangs();
		Ssnn::RequestText(kLocalization, langs);
		return Ssnn::Ready(langs);
	}
}

namespace Stats
{
	bool StartCall(std::uint32_t a_formID, bool a_incoming)
	{
		auto* ref = static_cast<void*>(RE::TESForm::LookupByID(a_formID));
		if (!ref || At<std::uint8_t>(ref, 0x2E) != kTypeACHR || IsDead(ref)) return false;
		const auto* npc = At<const void*>(ref, 0x98);
		if (!npc || !Call::Has(FormID(npc))) return false;
		LoadCodebooks();
		Call::Setup s;
		s.id = a_formID;
		s.npc = FormID(npc);
		s.player = PlayerName();
		s.data = "Data";
		s.langs = NewsLangs();
		s.incoming = a_incoming;
		s.declines = !a_incoming && NextToPlayer(ref, 30.0f);
		if (s.declines) LookAtSlate(ref);
		s.tooFar = !InReach(ref);
		if (s.tooFar && a_incoming) return false;
		if (s.tooFar && OtherSystem(StarOf(ref))) s.farNote = FarCall(CrewId(ref), FormID(PlanetOf(ref)), Place(ref));
		Ui::Contact info;
		CallInfo(ref, info);
		s.wants = info.wants;
		const auto terms = Call::Terms(s.npc);
		for (const auto& t : terms) {
			if (CallTerm(ref, t)) s.holds.insert(t);
		}
		REX::INFO("call: {:08X} '{}' npc {:08X}, {} of {} conditions hold{}", a_formID, RefName(ref), s.npc, s.holds.size(), terms.size(), s.tooFar ? ", too far" : "");
		return Call::Start(std::move(s));
	}
}

namespace
{
	// ---- dial pad ----
	struct DialPlace
	{
		const char*   name;
		std::uint32_t planet;
	};
	constexpr DialPlace kDialPlaces[] = { { "jemison", 0x3F5A1 }, { "mars", 0x3F59A }, { "akila", 0x5E2B6 }, { "volii", 0x5E3A5 } };

	// the call that runs: the number and the chapter it tells (-1: nothing that counts)
	std::uint32_t g_dialId = 0;
	int           g_dialChapter = -1;
	std::set<std::string> g_dialFlags;  // set before the call

	std::mutex                                                          g_questLock;  // both
	std::set<std::string>                                               g_questRings;
	std::vector<std::pair<std::string, std::pair<std::string, std::string>>> g_questTexts;  // key, Chinese, English

	// a call of a quest's number is over: tell its script, with the flags the call has set (at most four)
	void QuestEvent(const Dial::Entry& a_e, const std::string& a_call, const char* a_result, const std::vector<std::string>& a_flags)
	{
		Dial::Quest q;
		if (!Dial::QuestOf(a_e.key, q) || q.script.empty()) return;
		std::string line = "cgf \"" + q.script + ".OnStarPhoneCall\"";
		auto        add = [&](std::string a_text) {
			std::erase_if(a_text, [](char ch) { return ch == '"' || ch == '\r' || ch == '\n'; });
			line += " \"" + a_text + "\"";
		};
		add(a_e.key);
		add(a_call);
		add(a_result);
		for (std::size_t i = 0; i < 4; ++i) add(i < a_flags.size() ? a_flags[i] : std::string{});
		if (a_flags.size() > 4) REX::WARN("dial: {} set {} flags in one call, only four are told", a_e.key, a_flags.size());
		REX::INFO("dial: {}", line);
		RunNative(kExecuteConsole, line);
	}

	// a live call needs the player on one of their worlds or around it (see InReach)
	bool DialReach(const Dial::Entry& a_e, void* a_planet)
	{
		const auto id = a_planet ? FormID(a_planet) : 0;
		return std::any_of(a_e.places.begin(), a_e.places.end(), [&](const std::string& p) {
			return p == "*" || std::any_of(std::begin(kDialPlaces), std::end(kDialPlaces), [&](const DialPlace& d) { return p == d.name && id == d.planet; });
		});
	}

	// their worlds are all in other star systems
	bool DialFar(const Dial::Entry& a_e)
	{
		return std::all_of(a_e.places.begin(), a_e.places.end(), [](const std::string& p) {
			return std::any_of(std::begin(kDialPlaces), std::end(kDialPlaces), [&](const DialPlace& d) { return p == d.name && OtherSystem(StarOfForm(d.planet)); });
		});
	}

	std::string DialWhere(const Dial::Entry& a_e)
	{
		std::string out;
		for (const auto& name : a_e.places) {
			for (const auto& place : kDialPlaces) {
				if (name != place.name) continue;
				if (!out.empty()) out += " / ";
				out += Name(RE::TESForm::LookupByID(place.planet));
			}
		}
		return out;
	}

	// couriers that are back: the position is on the phone now
	void CourierTick()
	{
		auto* p = Player();
		if (!Courier::IsOpen() || !p || !At<void*>(p, 0xB0)) return;
		for (const auto& who : Courier::Back(GameHours())) {
			std::string   name, where;
			std::uint32_t place = 0;
			if (who.starts_with("dial:")) {
				if (const auto* e = Dial::Find(who.substr(5)); e && Dial::InService(*e)) name = e->name.Get(), where = DialWhere(*e);
			} else if (who.starts_with("crew:")) {
				auto* ref = static_cast<void*>(RE::TESForm::LookupByID(std::uint32_t(std::strtoul(who.c_str() + 5, nullptr, 16))));
				if (ref && At<std::uint8_t>(ref, 0x2E) == kTypeACHR && !IsDead(ref) && PlanetOf(ref)) {
					name = RefName(ref), where = Place(ref), place = FormID(PlanetOf(ref));
				}
			}
			REX::INFO("courier: back from {}: '{}'", who, where);
			if (name.empty() || where.empty()) continue;  // not to be found now: the next call sends another one
			Courier::Learned(who, place);
			const auto text = Tr("信使带回了位置：") + where + Tr("。到了再打给我。");
			Stats::HudNotify(name + Tr("：") + text);
			Ui::PushMessage(name, text);
		}
	}

	// a chapter that was heard to its last line
	void DialResults()
	{
		for (Call::Result r; Call::TakeResult(r);) {
			if (r.id != g_dialId || g_dialChapter < 0) continue;
			for (const auto& e : Dial::Entries()) {
				if (e.Id() != r.id) continue;
				Dial::Heard(e, g_dialChapter, r.flags, GameHours());
				if (!e.quest) continue;
				const auto&              call = e.chapters[std::size_t(g_dialChapter)].name;
				std::vector<std::string> flags;
				std::set_difference(r.flags.begin(), r.flags.end(), g_dialFlags.begin(), g_dialFlags.end(), std::back_inserter(flags));
				// not a second time before the quest says so (it may in its answer to the event)
				if (Dial::Quest q; Dial::QuestOf(e.key, q) && q.call == call) q.call.clear(), Dial::SetQuest(e.key, std::move(q));
				QuestEvent(e, call, "heard", flags);
			}
			REX::INFO("dial: chapter {} of {:08X} heard", g_dialChapter, r.id);
			g_dialChapter = -1;
		}
	}
}

namespace Stats
{
	std::vector<Ui::DialState> DialStates()
	{
		std::vector<Ui::DialState> out;
		auto*                      p = Player();
		void*                      planet = p && At<void*>(p, 0xB0) ? PlanetOf(p) : nullptr;
		const double               hours = GameHours();
		for (const auto& e : Dial::Entries()) {
			const auto    s = Dial::StateOf(e, hours);
			Ui::DialState d;
			d.key = e.key;
			d.called = s.called;
			d.news = s.news;
			d.reach = DialReach(e, planet);
			d.far = !d.reach && DialFar(e);
			d.where = d.far ? FarText("dial:" + e.key, 0, DialWhere(e)) : DialWhere(e);
			out.push_back(std::move(d));
		}
		return out;
	}

	void DialRing(const std::string& a_key)
	{
		const auto* e = Dial::Find(a_key);
		if (!e || !e->quest) return;
		std::lock_guard lk(g_questLock);
		g_questRings.insert(e->key);
	}

	void DialText(const std::string& a_key, std::string a_zh, std::string a_en)
	{
		const auto* e = Dial::Find(a_key);
		if (!e || !e->quest) return;
		std::lock_guard lk(g_questLock);
		g_questTexts.push_back({ e->key, { std::move(a_zh), std::move(a_en) } });
	}

	bool DialCaller(Ui::Contact& a_out)
	{
		std::set<std::string> rings;
		{
			std::lock_guard lk(g_questLock);
			rings = g_questRings;
		}
		auto* p = Player();
		if (rings.empty() || !p || !At<void*>(p, 0xB0)) return false;
		void* planet = PlanetOf(p);
		for (const auto& key : rings) {
			const auto* e = Dial::Find(key);
			Dial::Quest q;
			if (!e || !Dial::QuestOf(key, q) || q.call.empty()) {  // out of service, or heard in the meantime
				std::lock_guard lk(g_questLock);
				g_questRings.erase(key);
				continue;
			}
			if (!DialReach(*e, planet)) continue;
			a_out = {};
			a_out.name = e->name.Get();
			a_out.where = e->Number() + " · " + e->label.Get();
			a_out.formID = e->Id();
			a_out.talk = true;
			a_out.dial = key;
			return true;
		}
		return false;
	}

	void DialMissed(const std::string& a_key)
	{
		{
			std::lock_guard lk(g_questLock);
			g_questRings.erase(a_key);
		}
		const auto* e = Dial::Find(a_key);
		Dial::Quest q;
		if (e && Dial::QuestOf(a_key, q)) QuestEvent(*e, q.call, "missed", {});
	}

	void DialDropQuests()
	{
		Dial::DropQuests();
		std::lock_guard lk(g_questLock);
		g_questRings.clear();
		g_questTexts.clear();
	}

	bool DialCall(const std::string& a_key, bool a_incoming)
	{
		const auto* e = Dial::Find(a_key);
		auto*       p = Player();
		if (!e || !p || !At<void*>(p, 0xB0) || !Dial::IsOpen() || !Dial::InService(*e)) return false;
		Call::Stop();
		DialResults();  // the call before this one
		int  chapter = -1;
		auto script = Dial::Make(*e, GameHours(), chapter);
		script.tooFar = !DialReach(*e, PlanetOf(p));
		script.incoming = a_incoming;
		if (a_incoming && (script.tooFar || chapter < 0)) return false;
		if (script.tooFar && DialFar(*e)) script.farNote = FarCall("dial:" + a_key, 0, DialWhere(*e));
		if (e->quest && !script.tooFar) {  // whoever calls, the call they wanted to make happens now
			std::lock_guard lk(g_questLock);
			g_questRings.erase(e->key);
		}
		g_dialFlags = script.flags;
		g_dialId = script.id;
		g_dialChapter = script.tooFar ? -1 : chapter;
		REX::INFO("dial: {} ({}), chapter {}{}", e->Number(), a_key, chapter, script.tooFar ? ", too far" : "");
		if (!script.tooFar) Dial::Called(*e);
		return Call::StartScript(std::move(script));
	}

	void DialTick()
	{
		CourierTick();
		if (!Dial::IsOpen()) return;
		DialResults();
		decltype(g_questTexts) texts;
		{
			std::lock_guard lk(g_questLock);
			texts.swap(g_questTexts);
		}
		for (const auto& [key, t] : texts) {
			const auto* e = Dial::Find(key);
			if (!e) continue;
			const auto& text = Lang::Chinese() || t.second.empty() ? t.first : t.second;
			HudNotify(e->name.Get() + Tr("：") + text);
			Ui::PushMessage(e->name.Get(), text);
		}
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0)) return;
		HomeShip ship;
		if (!ship.ref) return;  // no ship: the parcel waits
		for (const auto& d : Dial::Due(GameHours())) {
			const auto to = Hex8(FormID(ship.ref));
			for (const auto& [item, count] : d.what->items) {
				if (!RE::TESForm::LookupByID(item)) {
					REX::WARN("dial: no item {:08X}", item);
					continue;
				}
				RunNative(kExecuteConsole, to + ".additem " + Hex8(item) + " " + std::to_string(count));
			}
			const auto shipName = RefName(ship.ref);
			const auto where = (shipName.empty() ? std::string(Tr("家园飞船")) : shipName) + Tr(" 货舱");
			const auto text = d.what->what.Get() + Tr("，已送到") + where;
			REX::INFO("dial: parcel from {} -> {}", d.from->key, to);
			HudNotify(d.from->name.Get() + Tr("：") + text);
			Ui::PushMessage(d.from->name.Get(), text);
		}
	}

	Signal LocationNetwork()
	{
		auto* p = Player();
		return p && At<void*>(p, 0xB0) ? LocationSignal(p) : Signal{};
	}

	bool CanCharge()
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0)) return false;
		// aboard: only the home ship (not a ship being boarded)
		using ship_t = void* (*)(void*, bool);
		if (void* aboard = reinterpret_cast<ship_t>(kGetSpaceship.address())(p, true)) {
			HomeShip home;
			if (home.ref && aboard == home.ref) return true;
		}
		using fn_t = void* (*)(void*);
		void* loc = reinterpret_cast<fn_t>(kGetCurrentLocation.address())(p);
		for (int i = 0; loc && i < 12; ++i, loc = At<void*>(loc, 0xC0)) {
			if (HasKeyword(loc, kKwOutpost) || HasKeyword(loc, kKwPlayerHouse)) return true;
		}
		return false;
	}

	std::filesystem::path CharacterDir() { return g_charDir; }

	// Game.FadeOutGame(bool abFadingOut, bool abBlackFade, float afSecsBeforeFade, float afFadeDuration,
	// bool abStayFaded), a global native: (vm, stack, unused, args...) like Game.ShakeController.
	// TODO: find its Address Library ID for 1.16.244 (tools/re/ghidra/NativeFind.java "FadeOutGame") and confirm the
	// argument order in the decompile; until then it comes from fade_id= in the ini.
	std::uint64_t g_fadeId = 0;

	void SetFadeNative(std::uint64_t a_id) { g_fadeId = a_id; }

	bool FadeGame(bool a_out)
	{
		if (!g_fadeId) {
			REX::INFO("fade: no fade_id in the ini, skipped ({})", a_out ? "out" : "in");
			return false;
		}
		using fn_t = void (*)(void*, std::uint32_t, void*, bool, bool, float, float, bool);
		reinterpret_cast<fn_t>(REL::ID(g_fadeId).address())(nullptr, 0, nullptr, a_out, true, 0.0f, a_out ? 0.6f : 1.0f, a_out);
		REX::INFO("fade: {} (native ID {})", a_out ? "out" : "in", g_fadeId);
		return true;
	}

	// a balance change still settling (kSettle) is real when the balance still reads it: record it now, so a labelled
	// change that follows (a purchase, a sale, a fine) is measured from it and keeps its label
	void FlushCandidate()
	{
		if (g_candCredits < 0 || g_seenCredits < 0 || !Ledger::IsOpen()) return;
		const long long now = LedgerCredits(Player());
		if (now != g_candCredits || now == g_seenCredits) return;
		const auto geo = CurrentGeo();
		Ledger::Observe(GameHours(), now, false, geo.date, !geo.place.empty() ? geo.place : geo.planet, "");
		g_seenCredits = now;
		g_candCredits = -1;
	}

	void BankTick(bool a_silent)
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0) || !At<void*>(p, 0x98)) return;
		const auto name = RefName(p);
		if (name.empty()) return;
		// while a save loads the player is briefly the default "Player" without a character ID: wait for the ID
		const auto id = CharacterId();
		if (!id) return;
		const auto key = Hex8(id);
		bool       jump = a_silent;
		if (key != g_bankKey) {
			const auto root = BankRoot();
			if (root.empty()) return;
			g_bankKey = key;
			Ledger::Open(root / L"PhoneBank" / std::filesystem::path(key), root / L"PhoneBank.tsv", name);
			g_charDir = root / L"PhoneBank" / std::filesystem::path(key);
			Feed::Open(g_charDir);
			Net::Open(g_charDir);
			Dial::Open(g_charDir);
			Courier::Open(g_charDir);
			{
				const auto u8 = (g_charDir / L"messages.tsv").u8string();
				Ui::SetMessageFile(std::string(u8.begin(), u8.end()));
			}
			LoadSeen();
			REX::INFO("bank: character {} '{}' -> {}", key, name, Ledger::Folder());
			g_seenCredits = -1;
			jump = true;
		}
		if (!Ledger::IsOpen()) return;
		const long long credits = LedgerCredits(p);
		if (credits < 0) return;  // no inventory list right now
		const auto      now = std::chrono::steady_clock::now();
		if (g_seenCredits < 0) jump = true;  // first look this session
		if (g_pendingAmount != 0 && now > g_pendingUntil) {
			g_pendingAmount = 0;  // too late: whatever changes now is something else
		}
		if (!jump) {
			if (credits == g_seenCredits) {
				g_candCredits = -1;  // back to the recorded balance: the change never happened
				return;
			}
			const double hours = GameHours();
			if (credits != g_candCredits) {  // a new value: wait until it holds
				g_candCredits = credits;
				g_candHours = hours;
				g_candSince = now;
				return;
			}
			if (now - g_candSince < kSettle) return;
			const bool labelled = g_pendingAmount != 0 && credits - g_seenCredits == -g_pendingAmount;
			// the game clock stands still (a menu, a load): record nothing until it runs again, unless the phone
			// itself expects this change
			if (!labelled && hours <= g_candHours) return;
		}
		g_candCredits = -1;
		std::string what;
		if (!jump && g_pendingAmount != 0 && credits - g_seenCredits == -g_pendingAmount) {
			what = g_pendingWhat;
			g_pendingAmount = 0;
		}
		const auto geo = CurrentGeo();
		Ledger::Observe(GameHours(), credits, jump, geo.date, !geo.place.empty() ? geo.place : geo.planet, what);
		g_seenCredits = credits;
	}

	std::vector<Web::Block> Bank()
	{
		std::vector<Web::Block> out;
		auto*                   p = Player();
		if (!p || !At<void*>(p, 0xB0) || !Ledger::IsOpen()) {
			out.push_back(Web::Paragraph(Tr("请先读取存档。")));
			return out;
		}
		out.push_back(Web::Heading(Tr("账户")));
		out.push_back(Web::Pair(Tr("户名"), RefName(p)));
		out.push_back(Web::Pair(Tr("账号"), g_bankKey));
		out.push_back(Web::Pair(Tr("余额"), Grouped(Credits(p)) + Tr(" 信用币")));
		const auto recent = Ledger::Recent(0, 40);
		std::vector<float> series;
		for (auto it = recent.rbegin(); it != recent.rend(); ++it) series.push_back(float(it->balance));
		out.push_back(Web::Chart(Tr("余额走势（最近 ") + std::to_string(series.size()) + Tr(" 笔）"), std::move(series)));
		const auto t = Ledger::Sum();
		out.push_back(Web::Pair(Tr("总收入"), "+" + Grouped(t.in)));
		out.push_back(Web::Pair(Tr("总支出"), Grouped(t.out)));
		const auto branches = Ledger::Branches();
		out.push_back(Web::Link(Tr("时间线"), "@timeline",
			Tr("当前：分支 ") + std::to_string(Ledger::CurrentBranch()) + Tr("，共 ") + std::to_string(branches.size()) + Tr(" 条")));
		out.push_back(Web::Heading(Tr("收支明细")));
		for (std::size_t i = 0; i < recent.size() && i < 20; ++i) out.push_back(LedgerRow(recent[i]));
		if (recent.empty()) out.push_back(Web::Paragraph(Tr("还没有记录。")));
		if (t.count > 20) out.push_back(Web::Link(Tr("全部记录"), "@history:0", std::to_string(t.count) + Tr(" 笔")));
		return out;
	}

	std::vector<Web::Block> History(std::size_t a_page)
	{
		constexpr std::size_t   kPage = 30;
		std::vector<Web::Block> out;
		const auto              rows = Ledger::Recent(a_page * kPage, kPage + 1);  // one more: is there a next page
		const auto              total = Ledger::Sum().count;
		char                    head[64];
		std::snprintf(head, sizeof(head), Tr("第 %zu 页 / 共 %zu 页"), a_page + 1, std::max<std::size_t>(1, (total + kPage - 1) / kPage));
		out.push_back(Web::Note(head));
		for (std::size_t i = 0; i < rows.size() && i < kPage; ++i) out.push_back(LedgerRow(rows[i]));
		if (rows.empty()) out.push_back(Web::Paragraph(Tr("还没有记录。")));
		out.push_back(Web::Rule());
		if (rows.size() > kPage) out.push_back(Web::Link(Tr("更早的记录"), "@history:" + std::to_string(a_page + 1)));
		if (a_page > 0) out.push_back(Web::Link(Tr("较新的记录"), "@history:" + std::to_string(a_page - 1)));
		out.push_back(Web::Link(Tr("返回账户"), "bank:"));
		return out;
	}

	std::vector<Web::Block> Timeline()
	{
		std::vector<Web::Block> out;
		if (!Ledger::IsOpen()) {
			out.push_back(Web::Paragraph(Tr("请先读取存档。")));
			return out;
		}
		out.push_back(Web::Paragraph(Tr("读取较早的存档时，余额会回到过去，之后的收支记在新的分支上。当前时间线 = 当前分支 + 它的祖先分支（到分叉点为止）。")));
		const auto branches = Ledger::Branches();
		const auto cur = Ledger::CurrentBranch();
		std::vector<std::uint32_t> line;  // the current branch and its ancestors
		for (std::uint32_t b = cur; b && b <= branches.size() && line.size() < 4096; b = branches[b - 1].parent) line.push_back(b);
		for (auto it = branches.rbegin(); it != branches.rend(); ++it) {
			const auto& b = *it;
			const bool  onLine = std::find(line.begin(), line.end(), b.id) != line.end();
			std::string title = Tr("分支 ") + std::to_string(b.id);
			if (b.id == cur) title += Tr("（当前）");
			else if (onLine) title += Tr("（当前时间线的祖先）");
			out.push_back(Web::Heading(title));
			out.push_back(Web::Pair(Tr("开始于"), b.date.empty() ? "—" : b.date));
			out.push_back(Web::Pair(Tr("来源"), b.parent ? Tr("分支 ") + std::to_string(b.parent) + " #" + std::to_string(b.forkSeq) :
			                                         std::string(Tr(b.note.empty() ? "新游戏" : b.note.c_str()))));
			if (b.parent && !b.note.empty()) out.push_back(Web::Note(Tr(b.note.c_str())));
			const auto tip = Ledger::Tip(b.id);
			out.push_back(Web::Pair(Tr("最后余额"), tip.seq ? Grouped(tip.balance) : Grouped(b.balance)));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回账户"), "bank:"));
		return out;
	}

	std::vector<Web::Block> ShopOrder(const std::string& a_id)
	{
		std::vector<Web::Block> out;
		const auto              o = ParseOrder(a_id);
		auto*                   item = RE::TESForm::LookupByID(o.item);
		const auto              name = Name(item);
		auto*                   p = Player();
		if (!ValidOrder(o, item, name) || !p) {
			out.push_back(Web::Paragraph(Tr("商品已下架。")));
			out.push_back(Web::Link(Tr("返回商城"), "shop:"));
			return out;
		}
		const int credits = Credits(p);
		HomeShip  ship;
		out.push_back(Web::Heading(name));
		out.push_back(Web::Pair(Tr("数量"), "×" + std::to_string(o.count)));
		out.push_back(Web::Pair(Tr("价格"), Grouped(o.price) + Tr(" 信用币")));
		out.push_back(Web::Pair(Tr("你的余额"), Grouped(credits) + Tr(" 信用币")));
		const auto shipName = ship.ref ? RefName(ship.ref) : std::string{};
		out.push_back(Web::Pair(Tr("送货地址"), ship.ref ? (shipName.empty() ? std::string(Tr("家园飞船")) : shipName) + Tr(" 货舱") : std::string(Tr("背包"))));
		out.push_back(Web::Rule());
		if (credits < o.price) {
			out.push_back(Web::Paragraph(Tr("余额不足。")));
		} else {
			char target[64];
			std::snprintf(target, sizeof(target), "@pay:%08X:%d:%d:%u", o.item, o.count, o.price, ++g_payToken);
			out.push_back(Web::Link(Tr("确认付款"), target, Grouped(o.price) + Tr(" 信用币")));
		}
		out.push_back(Web::Link(Tr("返回商城"), "shop:"));
		return out;
	}

	std::vector<Web::Block> ShopPay(const std::string& a_id)
	{
		const auto o = ParseOrder(a_id);
		if (auto it = g_receipts.find(o.token); it != g_receipts.end()) return it->second;  // paid already
		std::vector<Web::Block> out;
		auto*                   item = RE::TESForm::LookupByID(o.item);
		const auto              name = Name(item);
		auto*                   p = Player();
		if (!o.token || o.token > g_payToken || o.token < g_minToken || !ValidOrder(o, item, name) || !p) {
			out.push_back(Web::Paragraph(Tr(o.token && o.token < g_minToken ? "订单已过期。" : "订单无效。")));
			out.push_back(Web::Link(Tr("返回商城"), "shop:"));
			return out;
		}
		// keep the last 50 receipts; older tokens can no longer pay
		while (g_receipts.size() >= 50) {
			g_minToken = g_receipts.begin()->first + 1;
			g_receipts.erase(g_receipts.begin());
		}
		if (Credits(p) < o.price) {
			out.push_back(Web::Paragraph(Tr("余额不足。")));
			out.push_back(Web::Link(Tr("返回商城"), "shop:"));
			g_receipts[o.token] = out;
			return out;
		}
		HomeShip    ship;
		const auto  to = ship.ref ? Hex8(FormID(ship.ref)) : std::string("player");
		const auto  what = Tr("网购：") + name + " ×" + std::to_string(o.count);
		FlushCandidate();
		const long long before = Credits(p);
		RunNative(kExecuteConsole, "player.removeitem 0000000F " + std::to_string(o.price));
		RunNative(kExecuteConsole, to + ".additem " + Hex8(o.item) + " " + std::to_string(o.count));
		const long long after = Credits(p);
		if (after == before - o.price && g_seenCredits == before && Ledger::IsOpen()) {
			// the console ran at once: write the purchase into the ledger here, labelled
			const auto geo = CurrentGeo();
			Ledger::Observe(GameHours(), after, false, geo.date, !geo.place.empty() ? geo.place : geo.planet, what);
			g_seenCredits = after;
		} else {
			// the change shows up later: label the matching drop within the next few seconds
			g_pendingWhat = what;
			g_pendingAmount = o.price;
			g_pendingUntil = std::chrono::steady_clock::now() + std::chrono::seconds(30);  // the ledger waits kSettle first
		}
		REX::INFO("shop: bought {:08X} x{} for {} -> {}", o.item, o.count, o.price, to);
		const auto shipName = ship.ref ? RefName(ship.ref) : std::string{};
		const std::string where = ship.ref ? (shipName.empty() ? std::string(Tr("家园飞船")) : shipName) + Tr(" 货舱") : std::string(Tr("背包"));
		HudNotify(what + Tr("，已送到") + where);
		Stats::FeedEvent("buy", name + " ×" + std::to_string(o.count), "");
		out.push_back(Web::Heading(Tr("付款成功")));
		out.push_back(Web::Pair(Tr("商品"), name + " ×" + std::to_string(o.count)));
		out.push_back(Web::Pair(Tr("已扣除"), Grouped(o.price) + Tr(" 信用币")));
		out.push_back(Web::Pair(Tr("送达"), where));
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("继续购物"), "shop:"));
		out.push_back(Web::Link(Tr("查看账户"), "bank:"));
		g_receipts[o.token] = out;
		return out;
	}
}

namespace
{
	// ---- Crewline ----
	// Posts are fixed when written: who wrote them, which template, about what (Feed::Post). Event posts are written
	// when the event happens, by people the player knows at that moment; daily posts once per game day.
	std::uint64_t g_postSeed = 0;  // varies the picks between posts written in the same instant

	// who can post: people the player knows who are alive, no robots
	std::vector<Mate> Posters()
	{
		std::vector<Mate> out;
		for (const auto& p : Feed::People()) {
			auto m = MateOf(p);
			if (m.person.robot) {
				if (!p.robot) Feed::Meet(m.person);  // people from before 1.5.3 have no robot flag
				continue;
			}
			if (!m.dead) out.push_back(std::move(m));
		}
		return out;
	}

	// people near the player as a photo is taken (loaded actors on the same planet within 25 m), by form ID: true =
	// in the picture (in front of the player within 15 m, about 70 degrees wide; the phone camera looks where the
	// player looks)
	std::map<std::uint32_t, bool> PhotoWitnesses()
	{
		std::map<std::uint32_t, bool> out;
		auto*                         p = Player();
		if (!p) return out;
		const auto  me = PosOf(p);
		const float heading = At<float>(p, 0x88);
		const float s = std::sin(heading), c = std::cos(heading);
		void*       planet = PlanetOf(p);
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR || PlanetOf(a.ref) != planet || IsDead(a.ref)) continue;
			const auto  pos = PosOf(a.ref);
			const float d = Distance(pos, me);
			if (!(d <= 25.0f)) continue;
			const float dx = pos.x - me.x, dy = pos.y - me.y;
			const float forward = dx * s + dy * c, right = dx * c - dy * s;
			out[FormID(a.ref)] = forward > 0.5f && forward < 15.0f && std::abs(right) < forward * 0.7f;
		}
		return out;
	}

	// serious people do not offer rounds of drinks or brag: the next template of the kind instead
	std::uint32_t SoberTemplate(const std::string& a_kind, std::uint32_t a_tmpl)
	{
		static const std::map<std::string, std::set<std::uint32_t>> party = {
			{ "quest_done", { 1, 2 } }, { "level", { 3 } }, { "arrive", { 2, 4 } } };
		const auto n = std::uint32_t(Templates(a_kind).size());
		const auto it = party.find(a_kind);
		if (it == party.end() || n == 0) return a_tmpl;
		auto i = a_tmpl % n;
		while (it->second.contains(i)) i = (i + 1) % n;
		return i;
	}

	void Write(const Mate& a_m, const std::string& a_kind, std::uint32_t a_tmpl, const std::string& a_a, const std::string& a_b,
		const Gallery::Geo& a_geo, double a_hours)
	{
		Feed::Post p;
		p.hours = a_hours;
		p.date = a_geo.date;
		p.place = !a_geo.place.empty() ? a_geo.place : a_geo.planet;
		p.kind = a_kind;
		p.author = a_m.person.id;
		p.authorName = a_m.person.name;
		p.tmpl = Chatter::Serious(a_m.npc) ? SoberTemplate(a_kind, a_tmpl) : a_tmpl;
		p.a = a_a;
		p.b = a_b;
		Feed::Add(std::move(p));
	}

	void FeedEvent(const std::string& a_kind, const std::string& a_a, const std::string& a_b)
	{
		if (Net::IsOpen()) {  // SolNet forum threads and mails
			const auto geo = Stats::CurrentGeo();
			std::string a = a_a;
			if (a_kind == "ssnn") {
				const auto* story = TextReady() ? Ssnn::Find(std::uint32_t(std::strtoul(a_a.c_str(), nullptr, 16))) : nullptr;
				a = story ? Ssnn::Headline(*story) : std::string{};
			}
			Net::OnEvent(a_kind, a, a_b, { GameHours(), geo.date, !geo.place.empty() ? geo.place : geo.planet });
		}
		if (!Feed::IsOpen() || Templates(a_kind).empty()) return;
		auto mates = Posters();
		if (a_kind == "meet") {  // nobody posts about meeting themselves
			std::erase_if(mates, [&](const Mate& a_m) { return a_m.person.name == a_a; });
		}
		// who can know about it: a photo only people who were there (it showed someone far away saying they were in
		// the picture); the player's quests, level, purchases and travels only crew and companions; news anyone
		std::map<std::uint32_t, bool> witnesses;
		if (a_kind == "photo") {
			witnesses = PhotoWitnesses();
			std::erase_if(mates, [&](const Mate& a_m) { return !witnesses.contains(a_m.person.id); });
		} else if (a_kind != "ssnn") {
			std::erase_if(mates, [](const Mate& a_m) { return !a_m.person.crew; });
		}
		if (mates.empty()) return;  // nobody knows about it yet
		const auto   geo = Stats::CurrentGeo();
		const double hours = GameHours();
		const bool   big = a_kind == "quest_done" || a_kind == "level" || a_kind == "ssnn" || a_kind == "mission";
		const auto   seed = ++g_postSeed + std::uint64_t(hours * 3600.0);
		const std::size_t n = mates.size();
		const std::size_t first = Mix(seed, 1) % n;
		if (a_kind == "photo") {  // in the picture: they say so
			Write(mates[first], witnesses[mates[first].person.id] ? "photo_in" : "photo", Mix(seed, 10), a_a, a_b, geo, hours);
			return;
		}
		Write(mates[first], a_kind, Mix(seed, 10), a_a, a_b, geo, hours);
		if (big && n > 1) {  // a second, different person
			Write(mates[(first + 1 + Mix(seed, 2) % (n - 1)) % n], a_kind, Mix(seed, 11), a_a, a_b, geo, hours + 0.01);
		}
	}

	// once per game day: some of the people the player knows post about their day, one of them about the news
	void DailyPosts()
	{
		static std::int64_t lastDay = -2;  // game day of the last daily round (from the posts once per character)
		static std::string  lastKey;
		const double        hours = GameHours();
		if (hours < 0) return;
		const auto day = std::int64_t(hours / 24.0);
		if (lastKey != g_bankKey) {
			lastKey = g_bankKey;
			const double last = Feed::LastHours("daily");
			lastDay = last < 0 ? day - 1 : std::int64_t(last / 24.0);
		}
		if (day < lastDay) lastDay = day - 1;  // an older save was loaded: its days get their own posts
		if (day <= lastDay) return;
		lastDay = day;
		const auto mates = Posters();
		if (mates.empty()) return;
		const auto geo = Stats::CurrentGeo();
		bool       marked = false;
		for (const auto& m : mates) {
			const auto h = Mix(m.person.id, std::uint64_t(day));
			if (h % 3 == 0) continue;  // not everybody posts every day
			// some of them say something of their own instead; not the first, whose "daily" post marks the day as done
			if (marked && (h >> 4) % 2 == 0) {
				if (const int own = Chatter::PickOwn(m.hasAffinity ? m.level : 0, h >> 8, Feed::Used("chat"), m.npc); own >= 0) {
					Write(m, "chat", std::uint32_t(own), m.person.where, "", geo, hours);
					continue;
				}
			}
			marked = true;
			const std::string kind = m.person.crew ? "daily" + std::to_string(m.hasAffinity ? m.level : 0) : "daily_acq";
			Write(m, kind, h >> 8, m.person.where, "", geo, hours);
		}
		if (Ssnn::LoadTable(std::filesystem::path(kWebFolder) / "ssnn.tsv")) {
			std::vector<std::uint32_t> general;
			for (const auto& s : Ssnn::Stories()) {
				if (s.kind == "default") general.push_back(s.scene);
			}
			if (!general.empty()) {
				const auto& m = mates[Mix(std::uint64_t(day), 99) % mates.size()];
				Write(m, "daily_ssnn", Mix(std::uint64_t(day), 98), Hex8(general[std::size_t(day) % general.size()]), "", geo, hours + 0.005);
			}
		}
	}

	std::set<std::uint64_t> g_offered;  // posts whose answers were on screen: only those links answer (not an old favourite)

	// small talk (chatter.cpp): one post every few game hours by somebody the player knows, crew more often than others;
	// after a longer wait or sleep a few at once
	void ChatterPosts()
	{
		constexpr double kEvery = 6.0;  // game hours
		constexpr int    kMost = 3;
		const double     hours = GameHours();
		if (hours < 0) return;
		const double last = Feed::LastHours("chat", hours);  // posts of a later point of the game do not count
		const int    due = last < 0 ? kMost : int(std::min((hours - last) / kEvery, double(kMost)));
		if (due < 1) return;
		const auto                     mates = Posters();
		std::vector<const Mate*>       crew, others;
		for (const auto& m : mates) (m.person.crew ? crew : others).push_back(&m);
		const auto geo = Stats::CurrentGeo();
		for (int i = 0; i < due; ++i) {
			// mixed first: posts of one batch differ only in g_postSeed, and without it they picked alike
			const auto  seed = Mix(++g_postSeed, std::uint64_t(hours * 3600.0));
			const auto& from = others.empty() || (!crew.empty() && Mix(seed, 20) % 3 != 0) ? crew : others;
			if (from.empty()) return;
			const auto& m = *from[Mix(seed, 21) % from.size()];
			const int   line = Chatter::Pick(m.person.crew, m.hasAffinity ? m.level : 0, !m.person.where.empty(), Mix(seed, 22), Feed::Used("chat"), m.npc);
			if (line >= 0) Write(m, "chat", std::uint32_t(line), m.person.where, "", geo, hours - 0.01 * (due - 1 - i));
		}
	}

	const Chatter::Line* ChatLine(const Feed::Post& a_p)
	{
		const auto& lines = Chatter::Lines();
		return a_p.kind == "chat" && a_p.tmpl < lines.size() ? &lines[a_p.tmpl] : nullptr;
	}

	void MeetTalker()
	{
		auto* p = Player();
		if (!p || !Feed::IsOpen()) return;
		const auto me = PosOf(p);
		void*      best = nullptr;
		float      bestD = 6.0f;
		for (const auto h : HighActors()) {
			RefPtr a(h);
			if (!a.ref || a.ref == p || At<std::uint8_t>(a.ref, 0x2E) != kTypeACHR || IsDead(a.ref) || IsHostile(a.ref, p)) continue;
			const float d = Distance(PosOf(a.ref), me);
			if (d < bestD && !RefName(a.ref).empty()) best = a.ref, bestD = d;
		}
		if (!best) return;
		const auto   geo = Stats::CurrentGeo();
		Feed::Person person;
		person.id = FormID(best);
		person.name = RefName(best);
		person.where = !geo.place.empty() ? geo.place : geo.planet;
		person.date = geo.date;
		person.robot = IsRobot(best);
		if (Feed::Meet(person)) FeedEvent("meet", person.name, "");
	}

	// the player's location or one it lies in is a settled planet (LocTypeSettledPlanet: 11 planets with towns)
	bool OnSettledPlanet()
	{
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0)) return false;
		using fn_t = void* (*)(void*);
		void* loc = reinterpret_cast<fn_t>(kGetCurrentLocation.address())(p);
		for (int i = 0; loc && i < 12; ++i, loc = At<void*>(loc, 0xC0)) {
			if (HasKeyword(loc, kKwSettledPlanet)) return true;
		}
		return false;
	}

	void FeedTick(bool a_silent)
	{
		if (!Feed::IsOpen()) return;
		static int tick = 0;
		++tick;
		// crew and companions are people the player knows
		if (tick % 10 == 1) {
			for (const auto& c : Stats::Contacts()) {
				Feed::Person person;
				person.id = c.formID;
				person.name = c.name;
				person.where = Tr("飞船");
				person.crew = true;
				if (auto* ref = RE::TESForm::LookupByID(c.formID); ref && At<std::uint8_t>(ref, 0x2E) == kTypeACHR) person.robot = IsRobot(ref);
				Feed::Meet(person);
			}
		}
		if (tick % 10 == 2 && !a_silent) {
			DailyPosts();
			ChatterPosts();
			const auto geo = Stats::CurrentGeo();
			Net::Daily({ GameHours(), geo.date, !geo.place.empty() ? geo.place : geo.planet });
		}
		// places reached
		static std::string lastPlace;
		if (tick % 5 == 0) {
			const auto geo = Stats::CurrentGeo();
			// a new planet or moon, once the player is outside on it (geo.gps): not every building or district (a villa
			// got its own "welcome" mail), not an orbit after a grav jump
			const auto place = geo.planet;
			// aboard a ship the "planet" is the ship itself (a tourism board mail for "Ship"): not a place reached, and
			// lastPlace stays the real planet, so stepping back out onto it sends nothing either
			using ship_t = void* (*)(void*, bool);
			auto*      p = Player();
			const bool aboard = p && reinterpret_cast<ship_t>(kGetSpaceship.address())(p, true) != nullptr;
			if (geo.gps && !aboard && !place.empty() && place != lastPlace) {
				if (!lastPlace.empty() && !a_silent) FeedEvent("arrive", place, OnSettledPlanet() ? "settled" : "");
				lastPlace = place;
			}
		}
		// SSNN stories that are on the air now
		if (tick % 15 == 0 && Ssnn::LoadTable(std::filesystem::path(kWebFolder) / "ssnn.tsv")) {
			const auto geo = Stats::CurrentGeo();
			const bool silent = !g_seenBaseline || a_silent;
			std::ofstream out;
			int           order = int(g_seen.size());
			for (const auto scene : Ssnn::Unlocked(StageDone)) {
				if (g_seen.count(scene)) continue;
				if (!out.is_open()) out.open(g_charDir / L"ssnn.tsv", std::ios::binary | std::ios::app);
				char line[160];
				std::snprintf(line, sizeof(line), "%08X\t%.4f\t", scene, silent ? -1.0 : GameHours());
				const std::string date = silent ? std::string{} : geo.date;
				out << line << date << '\n';
				g_seen[scene] = { date, silent ? -1.0 : GameHours(), ++order };
				if (!silent) FeedEvent("ssnn", Hex8(scene), "");
			}
			g_seenBaseline = true;
		}
	}

	// a stored post as text, in the current language
	std::string Render(const Feed::Post& a_p)
	{
		if (const auto* line = ChatLine(a_p)) return Fill(Lang::Pick(line->zh, line->en), { { "where", a_p.a } });
		const auto& pool = Templates(a_p.kind == "daily_ssnn" ? std::string("ssnn") : a_p.kind);
		if (pool.empty()) return {};
		std::string headline;
		if (a_p.kind == "ssnn" || a_p.kind == "daily_ssnn") {
			const auto* story = TextReady() ? Ssnn::Find(std::uint32_t(std::strtoul(a_p.a.c_str(), nullptr, 16))) : nullptr;
			if (!story) return {};
			headline = Ssnn::Headline(*story);
		}
		return Fill(Tr(pool[a_p.tmpl % pool.size()]), { { "quest", a_p.a }, { "goal", a_p.b }, { "at", a_p.a.empty() ? a_p.place : a_p.a },
			                                              { "item", a_p.a }, { "level", a_p.a }, { "who", a_p.a }, { "where", a_p.a },
			                                              { "headline", headline } });
	}

	std::string When(const Feed::Post& a_p)
	{
		std::string when = a_p.date;
		const bool  daily = a_p.kind.rfind("daily", 0) == 0 || a_p.kind == "chat";
		if (!daily && !a_p.place.empty() && a_p.kind != "arrive") when += (when.empty() ? "" : " · ") + a_p.place;
		return when;
	}

	// a post in a list: one the player can answer opens its own page and says so, any other opens a_target ("" = no link)
	// the author answers a while after the player's reply (game time, so sleeping passes it)
	bool Answered(const Feed::Post& a_reply) { return GameHours() >= a_reply.hours + Chatter::AnswerDelay(std::strtoull(a_reply.a.c_str(), nullptr, 10)); }

	Web::Block PostRow(const Feed::Post& a_p, const std::string& a_text, const std::string& a_target)
	{
		const auto* line = ChatLine(a_p);
		if (!line || !Chatter::CanReply(*line)) return Web::Link(a_text, a_target, When(a_p));
		const auto* reply = Feed::ReplyTo(a_p.n, GameHours() + 0.1);
		return Web::Link(a_text, "@post:" + std::to_string(a_p.n), When(a_p) + " · " + (!reply ? Tr("可以回复") : Answered(*reply) ? Tr("已回复") : Tr("等对方回复")));
	}
}

namespace Stats
{
	void FeedEvent(const std::string& a_kind, const std::string& a_a, const std::string& a_b) { ::FeedEvent(a_kind, a_a, a_b); }
	void MeetTalker() { ::MeetTalker(); }
	void FeedTick(bool a_silent) { ::FeedTick(a_silent); }

	std::vector<Web::Block> Social()
	{
		std::vector<Web::Block> out;
		if (!Feed::IsOpen()) {
			out.push_back(Web::Paragraph(Tr("请先读取存档。")));
			return out;
		}
		const auto people = Feed::People();
		if (people.empty()) {
			out.push_back(Web::Paragraph(Tr("你还不认识任何人。招募船员、带上同伴，或者和人聊聊天，他们的动态就会出现在这里。")));
			return out;
		}
		out.push_back(Web::Heading(Tr("动态")));
		std::size_t shown = 0;
		for (const auto& p : Feed::Recent(80, 0, GameHours() + 0.1)) {
			auto text = Render(p);
			if (text.empty()) continue;
			out.push_back(PostRow(p, p.authorName + Tr("：") + text, "@friend:" + Hex8(p.author)));
			if (++shown >= 60) break;
		}
		if (!shown) out.push_back(Web::Paragraph(Tr("还没有人发帖。")));
		out.push_back(Web::Heading(Tr("认识的人")));
		for (const auto& person : people) {
			const auto  m = MateOf(person);
			std::string value = m.dead ? std::string(Tr("已阵亡")) : m.hasAffinity ? std::string(Tr(LevelName(m.level))) + " · " + Num(m.affinity) :
			                     person.crew ? std::string(Tr("船员")) : Tr("认识于 ") + person.where;
			out.push_back(Web::Pair(person.name, std::move(value), m.hasAffinity ? std::clamp(m.affinity / 1000.0f, 0.0f, 1.0f) : -1.0f));
		}
		return out;
	}

	std::vector<Web::Block> Friend(std::uint32_t a_formID)
	{
		std::vector<Web::Block> out;
		const auto*             person = Feed::FindPerson(a_formID);
		if (!person) {
			out.push_back(Web::Paragraph(Tr("找不到这个人。")));
			return out;
		}
		const auto m = MateOf(*person);
		out.push_back(Web::Pair(Tr("关系"), m.hasAffinity ? Tr(LevelName(m.level)) : person->crew ? Tr("船员") : Tr("熟人")));
		if (m.hasAffinity) out.push_back(Web::Pair(Tr("亲密度"), Num(m.affinity) + " / 1000", std::clamp(m.affinity / 1000.0f, 0.0f, 1.0f)));
		out.push_back(Web::Pair(Tr("认识于"), person->where.empty() ? "—" : person->where));
		if (!person->date.empty()) out.push_back(Web::Pair(Tr("时间"), person->date));
		out.push_back(Web::Heading(Tr("最近动态")));
		std::size_t shown = 0;
		for (const auto& p : Feed::Recent(40, a_formID, GameHours() + 0.1)) {
			auto text = Render(p);
			if (text.empty()) continue;
			if (const auto* line = ChatLine(p); line && Chatter::CanReply(*line)) {
				out.push_back(PostRow(p, text, {}));
			} else {
				out.push_back(Web::Paragraph(std::move(text)));
				out.push_back(Web::Note(When(p)));
			}
			if (++shown >= 15) break;
		}
		if (!shown) out.push_back(Web::Paragraph(Tr("最近没有发帖。")));
		return out;
	}

	std::vector<Web::Block> FeedPost(std::uint64_t a_n)
	{
		std::vector<Web::Block> out;
		const double            now = GameHours() + 0.1;
		const auto*             p = Feed::IsOpen() ? Feed::FindPost(a_n) : nullptr;
		const auto*             line = p && p->hours <= now ? ChatLine(*p) : nullptr;
		if (!line) {
			out.push_back(Web::Paragraph(Tr("帖子不存在或已被删除。")));
			out.push_back(Web::Link(Tr("返回星友圈"), "social:"));
			return out;
		}
		out.push_back(Web::Heading(p->authorName));
		out.push_back(Web::Paragraph(Render(*p)));
		out.push_back(Web::Note(When(*p)));
		const auto* reply = Feed::ReplyTo(a_n, now);
		const auto* person = Feed::FindPerson(p->author);
		if (reply && Chatter::CanReply(*line)) {
			const auto& r = line->replies[reply->tmpl % 2];
			out.push_back(Web::Heading(Tr("评论")));
			out.push_back(Web::Pair("{name}", Lang::Pick(r.zh, r.en)));
			if (Answered(*reply)) {
				out.push_back(Web::Pair(p->authorName, Lang::Pick(r.answerZh, r.answerEn)));
			} else {
				out.push_back(Web::Note(Tr("对方还没有回复，过一会儿再来看看。")));
				out.push_back(Web::Link(Tr("刷新"), "@post:" + std::to_string(a_n)));  // the @reply page itself is not updated
			}
		} else if (Chatter::CanReply(*line) && !(person && MateOf(*person).dead)) {
			g_offered.insert(a_n);
			out.push_back(Web::Heading(Tr("写评论")));
			for (int i = 0; i < 2; ++i) {
				out.push_back(Web::Link(Lang::Pick(line->replies[i].zh, line->replies[i].en), "@reply:" + std::to_string(a_n) + ":" + std::to_string(i)));
			}
		}
		out.push_back(Web::Rule());
		if (person) out.push_back(Web::Link(Tr("查看此人的主页"), "@friend:" + Hex8(p->author)));
		out.push_back(Web::Link(Tr("返回星友圈"), "social:"));
		return out;
	}

	std::vector<Web::Block> FeedReply(const std::string& a_arg)
	{
		char*      end = nullptr;
		const auto n = std::strtoull(a_arg.c_str(), &end, 10);
		const int  which = end && *end == ':' ? std::atoi(end + 1) : 0;
		const auto* p = Feed::IsOpen() ? Feed::FindPost(n) : nullptr;
		if (g_offered.erase(n) && p && ChatLine(*p) && !Feed::ReplyTo(n, GameHours() + 0.1)) {
			const auto geo = CurrentGeo();
			Feed::Post r;
			r.hours = GameHours();
			r.date = geo.date;
			r.place = !geo.place.empty() ? geo.place : geo.planet;
			r.kind = "reply";
			r.author = p->author;
			r.authorName = p->authorName;
			r.tmpl = which == 1 ? 1 : 0;
			r.a = std::to_string(n);
			Feed::Add(std::move(r));  // p is no longer valid
		}
		return FeedPost(n);
	}

	// a_list: "" = the front page (a few of each section), "top" = all headlines, "news" = all general news
	std::vector<Web::Block> News(const std::string& a_list)
	{
		constexpr std::size_t   kFront = 4;  // stories per section on the front page
		std::vector<Web::Block> out;
		if (!Ssnn::LoadTable(std::filesystem::path(kWebFolder) / "ssnn.tsv")) {
			out.push_back(Web::Paragraph(Tr("没有找到 SSNN 数据（ssnn.tsv）。")));
			return out;
		}
		if (!TextReady()) {
			const auto failed = Ssnn::Failed();
			out.push_back(Web::Note(failed.empty() ? Tr("正在连接 SSNN…") : Tr("无法读取游戏的本地化文件：") + failed));
			return out;
		}
		const bool front = a_list.empty();
		const auto day = std::uint64_t(std::max(0.0, GameHours()) / 24.0);
		if (front && Ssnn::IntroCount()) out.push_back(Web::Note(Ssnn::Intro(std::size_t(day))));
		if (front || a_list == "top") {
			// headlines: stories on the air, the latest seen first (before the first check of a save: "earlier")
			std::vector<std::pair<int, std::uint32_t>> on;
			for (const auto scene : Ssnn::Unlocked(StageDone)) {
				const auto it = g_seen.find(scene);
				on.emplace_back(it == g_seen.end() ? 1 << 30 : it->second.order, scene);
			}
			std::sort(on.begin(), on.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
			if (front) out.push_back(Web::Heading(Tr("头条")));
			std::size_t n = 0;
			for (const auto& [order, scene] : on) {
				const auto* st = Ssnn::Find(scene);
				if (!st) continue;
				if (front && n >= kFront) break;
				++n;
				const auto it = g_seen.find(scene);
				const auto date = it != g_seen.end() && !it->second.date.empty() ? it->second.date : std::string(Tr("早前"));
				out.push_back(Web::Link(Ssnn::Headline(*st), "@ssnn:" + Hex8(scene), "SSNN · " + date));
			}
			if (on.empty()) out.push_back(Web::Paragraph(Tr("暂时没有头条。")));
			if (front && on.size() > kFront) {
				out.push_back(Web::Link(Tr("查看全部头条"), "@ssnnlist:top", std::to_string(on.size()) + Tr(" 条")));
			}
		}
		if (front || a_list == "news") {
			// the general news, a different order every game day; the sponsor in between
			std::vector<const Ssnn::Story*> general, sponsor;
			for (const auto& st : Ssnn::Stories()) {
				if (st.kind == "default") general.push_back(&st);
				else if (st.kind == "sponsor") sponsor.push_back(&st);
			}
			if (front) out.push_back(Web::Heading(Tr("滚动新闻")));
			const std::size_t n = front ? std::min(kFront, general.size()) : general.size();
			for (std::size_t i = 0; i < n; ++i) {
				const auto* st = general[(i + day) % general.size()];
				out.push_back(Web::Link(Ssnn::Headline(*st), "@ssnn:" + Hex8(st->scene), "SSNN"));
				if (i == 2) {
					for (const auto* sp : sponsor) out.push_back(Web::Link(Ssnn::Headline(*sp), "@ssnn:" + Hex8(sp->scene), Tr("赞助")));
				}
			}
			if (front && general.size() > n) {
				out.push_back(Web::Link(Tr("查看全部滚动新闻"), "@ssnnlist:news", std::to_string(general.size()) + Tr(" 条")));
			}
		}
		if (!front) {
			out.push_back(Web::Rule());
			out.push_back(Web::Link(Tr("返回 SSNN"), "news:"));
		}
		return out;
	}

	std::vector<Web::Block> NewsStory(std::uint32_t a_scene)
	{
		std::vector<Web::Block> out;
		const auto*             s = TextReady() ? Ssnn::Find(a_scene) : nullptr;
		if (!s) {
			out.push_back(Web::Paragraph(Tr("正在连接 SSNN…")));
			return out;
		}
		if (s->kind == "story") {
			const auto on = Ssnn::Unlocked(StageDone);
			if (std::find(on.begin(), on.end(), a_scene) == on.end()) {
				out.push_back(Web::Paragraph(Tr("这条新闻还没有播出。")));
				return out;
			}
		}
		const auto it = g_seen.find(a_scene);
		out.push_back(Web::Note("SSNN" + (it != g_seen.end() && !it->second.date.empty() ? " · " + it->second.date : std::string{})));
		for (const auto id : s->lines) {
			if (auto line = Ssnn::Line(id); !line.empty()) out.push_back(Web::Paragraph(std::move(line)));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回 SSNN"), "news:"));
		return out;
	}
}

// ---- photo mode shutter ----
// PhotoModeMenu handles the UI event PhotoMode_TakeSnapshot in its BSTEventSink<PhotoMode_TakeSnapshot> part (menu
// +0x160, RTTI). That sub-vtable is ID 443439 (Starfield.exe+0x4C85BC8, COL offset 0x160); slot 1 = ProcessEvent
// FUN_1416000D0, which sets the menu's "take snapshot" flag. The slot is replaced to record the location first.
// The photo mode camera: world holder (ID 936470) +0x80 = "World Camera" NiCamera, world translate at +0xB0.
namespace
{
	constexpr REL::ID kSnapshotSinkVtbl{ 443439 };
	constexpr REL::ID kWorldHolder{ 936470 };

	using ProcessEvent_t = std::uint32_t (*)(void*, const void*, void*);
	ProcessEvent_t g_origSnapshot = nullptr;

	bool CameraPos(Pos& a_out)
	{
		const auto holder = *reinterpret_cast<const std::uint8_t* const*>(kWorldHolder.address());
		const auto cam = holder ? At<const std::uint8_t*>(holder, 0x80) : nullptr;
		if (!cam) return false;
		a_out = { At<float>(cam, 0xB0), At<float>(cam, 0xB4), At<float>(cam, 0xB8) };
		return std::isfinite(a_out.x) && std::isfinite(a_out.y);
	}

	std::uint32_t OnSnapshot(void* a_sink, const void* a_event, void* a_source)
	{
		auto* p = Player();
		if (p && At<void*>(p, 0xB0)) {
			const auto me = PosOf(p);
			Pos        cam{};
			// the photo mode camera can fly ~100 m from the player: use it when it is plausibly in the same frame
			const bool useCam = CameraPos(cam) && Distance(cam, me) < 150.0f;
			const auto geo = Stats::GeoWith(useCam ? &cam : nullptr);
			Gallery::QueueShotGeo(geo);
			REX::INFO("photomode: shutter at '{}' gps {} {:.5f} {:.5f} (camera {} {:.1f} {:.1f} {:.1f}, player {:.1f} {:.1f} {:.1f})",
				Gallery::PlaceTitle(geo), geo.gps, geo.lat, geo.lon, useCam, cam.x, cam.y, cam.z, me.x, me.y, me.z);
		} else {
			Gallery::QueueShotGeo(Gallery::CurrentGeo());  // no player position now: the last known place
			REX::INFO("photomode: shutter (player not placed; last known location)");
		}
		return g_origSnapshot(a_sink, a_event, a_source);
	}
}

namespace Stats
{
	void InstallPhotoModeHook()
	{
		auto* slot = reinterpret_cast<std::uintptr_t*>(kSnapshotSinkVtbl.address() + 8);
		std::uint32_t old = 0;
		if (!REX::W32::VirtualProtect(slot, sizeof(*slot), REX::W32::PAGE_READWRITE, &old)) {
			REX::ERROR("photomode: VirtualProtect failed");
			return;
		}
		g_origSnapshot = reinterpret_cast<ProcessEvent_t>(*slot);
		*slot = reinterpret_cast<std::uintptr_t>(&OnSnapshot);
		REX::W32::VirtualProtect(slot, sizeof(*slot), old, &old);
		REX::INFO("photomode: shutter hook installed (original {:X})", reinterpret_cast<std::uintptr_t>(g_origSnapshot));
	}
}

// ---- SolNet: second-hand market, bounties, planet weather, real estate, search ----
// Natives (Starfield.exe 1.16.244, Ghidra; every one ignores its VM / stack arguments):
//   ObjectReference.GetItemCount  ID 118304  int (vm, stack, ref, form)     -> FUN_14205F0C0(ref, form, 0, vm, stack)
//   Form.GetGoldValue             ID 117986  int (vm, stack, form)
//   Faction.GetCrimeGold          ID 117930  int (vm, stack, faction): the player's bounty with the faction
//   Faction.PlayerPayCrimeGold    ID 117940  (vm, stack, faction, bool removeStolenItems, bool goToJail)
//   Planet.GetGravity 114884, GetPressure 114886, GetDayLength 114883, GetSurveyPercent 114887 (component lookups),
//   Planet.GetTemperature 114894 (planet +0x44): all float (vm, stack, planet)
namespace
{
	constexpr REL::ID kGetItemCount{ 118304 };
	constexpr REL::ID kGetGoldValue{ 117986 };
	constexpr REL::ID kGetCrimeGold{ 117930 };
	constexpr REL::ID kPayCrimeGold{ 117940 };
	constexpr REL::ID kPlanetGravity{ 114884 };
	constexpr REL::ID kPlanetPressure{ 114886 };
	constexpr REL::ID kPlanetDayLength{ 114883 };
	constexpr REL::ID kPlanetSurvey{ 114887 };
	constexpr REL::ID kPlanetTemperature{ 114894 };

	constexpr std::uint8_t kTypeMISC = 0x28, kTypeAMMO = 0x31, kTypeKEYM = 0x35, kTypeALCH = 0x36;
	constexpr std::uint8_t kTypeARMO = 0x22, kTypeWEAP = 0x30, kTypeOMOD = 0x98;
	constexpr std::uint8_t kTypeBOOK = 0x17;  // FormType::kBOOK (23); check log line "extdata: first book"

	int ItemCount(void* a_ref, RE::TESForm* a_item)
	{
		if (!a_ref || !a_item) return 0;
		const auto type = At<std::uint8_t>(a_item, 0x2E);
		// only item types: the native reports bad items through the VM, which is not passed
		if (type != kTypeMISC && type != kTypeAMMO && type != kTypeKEYM && type != kTypeALCH) return 0;
		using fn_t = int (*)(void*, std::uint32_t, void*, RE::TESForm*);
		return reinterpret_cast<fn_t>(kGetItemCount.address())(nullptr, 0, a_ref, a_item);
	}

	int GoldValue(RE::TESForm* a_form)
	{
		using fn_t = int (*)(void*, std::uint32_t, RE::TESForm*);
		return a_form ? reinterpret_cast<fn_t>(kGetGoldValue.address())(nullptr, 0, a_form) : 0;
	}

	float PlanetFloat(const REL::ID& a_id, void* a_planet)
	{
		using fn_t = float (*)(void*, std::uint32_t, void*);
		return a_planet ? reinterpret_cast<fn_t>(a_id.address())(nullptr, 0, a_planet) : NAN;
	}

	Net::Ctx NetCtx()
	{
		const auto geo = Stats::CurrentGeo();
		return { GameHours(), geo.date, !geo.place.empty() ? geo.place : geo.planet };
	}

	// label the next credit change of a_delta in the ledger (a sale: +, a payment: -)
	void ExpectCredits(long long a_delta, const std::string& a_what)
	{
		Stats::FlushCandidate();
		g_pendingWhat = a_what;
		g_pendingAmount = -a_delta;
		g_pendingUntil = std::chrono::steady_clock::now() + std::chrono::seconds(30);  // the ledger waits kSettle first
	}

	// ---- market ----
	// ---- item mods: rarity and quality of weapons and apparel ----
	// web\omods.tsv (tools/make_omod_table.py): OMOD form ID -> L<rank> (a legendary effect; 1 / 2 / 3+ of them make an
	// item Rare / Epic / Legendary) or Q<level> (quality: 2-5 are the game's Calibrated / Refined / Advanced / Superior)
	struct ModKind
	{
		char kind = 0;  // 'L' or 'Q'
		int  level = 0;
	};
	const std::map<std::uint32_t, ModKind>& ModTable()
	{
		static std::map<std::uint32_t, ModKind> table;
		static bool                             loaded = false;
		if (!loaded) {
			loaded = true;
			std::ifstream in("Data\\SFSE\\Plugins\\PhoneTest\\web\\omods.tsv", std::ios::binary);
			for (std::string line; std::getline(in, line);) {
				if (line.empty() || line[0] == '#') continue;
				const auto tab = line.find('\t');
				if (tab == std::string::npos || tab + 2 >= line.size()) continue;
				const char kind = line[tab + 1];
				const int  level = line[tab + 2] - '0';
				if ((kind == 'L' || kind == 'Q') && level >= 1 && level <= 9) {
					table[std::uint32_t(std::strtoul(line.c_str(), nullptr, 16))] = { kind, level };
				}
			}
			REX::INFO("market: {} item mods (rarity / quality)", table.size());
		}
		return table;
	}

	// The mods on one inventory stack: BGSObjectInstanceExtra (extra data type 0x33; its destructor FUN_140400DE0 and
	// clear FUN_140401A60: u32 count at +0x18, entries of 0x10 bytes at +0x20, each starting with the mod form) in the
	// stack's ExtraDataList (BaseExtraList at +0x08, first extra at +0x08; an extra: next at +0x08, type byte at +0x12).
	// Read under SEH: a wrong guess reads no mods instead of crashing.
	struct StackMods
	{
		std::uint32_t ids[16];
		int           n;
		int           types;  // extra data entries seen (diagnostics)
	};
	bool ReadStackMods(const void* a_extraList, StackMods* a_out)
	{
		a_out->n = 0;
		a_out->types = 0;
		__try {
			const auto* node = *reinterpret_cast<const std::uint8_t* const*>(reinterpret_cast<const std::uint8_t*>(a_extraList) + 0x08);
			for (int guard = 0; node && guard < 256; ++guard) {
				++a_out->types;
				if (node[0x12] == 0x33) {
					const auto  count = *reinterpret_cast<const std::uint32_t*>(node + 0x18);
					const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(node + 0x20);
					for (std::uint32_t i = 0; entries && i < count && i < 64 && a_out->n < 16; ++i) {
						const auto* mod = *reinterpret_cast<const RE::TESForm* const*>(entries + std::size_t(i) * 0x10);
						if (mod && reinterpret_cast<const std::uint8_t*>(mod)[0x2E] == kTypeOMOD) a_out->ids[a_out->n++] = mod->GetFormID();
					}
					return true;
				}
				node = *reinterpret_cast<const std::uint8_t* const*>(node + 0x08);
			}
		} __except (1) {
			a_out->n = 0;
			return false;
		}
		return true;
	}

	// One version of an item in the pack: the same base item with the same quality and legendary effects
	struct Variant
	{
		std::string                key;  // "" plain; else "q<quality>" and the legendary mod IDs
		int                        quality = 0;
		std::vector<std::uint32_t> effects;  // legendary mods
		int                        count = 0;
		bool                       quest = false;  // quest items: the market leaves them alone
	};

	// The player's inventory, walked like FUN_140B63D40 (the item count behind GetItemCount) does: ref +0xA0 = item
	// list, read lock at ref +0xA8 (BSReadWriteLock); list +0x28 u32 count, +0x30 entries of 0x28 bytes (+0x00 form,
	// +0x10 u32 stack count, +0x18 stacks of 0x10 bytes: +0x00 ExtraDataList*, +0x08 int count). A stack is a quest
	// item when FUN_14052B3B0 (ID 45044, the test behind ObjectReference.IsQuestItem) finds a quest-object alias in
	// its extra data. Weapons and apparel are split into their versions (mods above).
	constexpr REL::ID kIsQuestExtra{ 45044 };

	struct Carried
	{
		int                  count = 0;
		std::vector<Variant> variants;
	};
	std::map<std::uint32_t, Carried> Inventory(void* a_ref)
	{
		std::map<std::uint32_t, Carried> out;
		if (!a_ref) return out;
		const auto& mods = ModTable();
		static bool logged = false;
		auto*       base = reinterpret_cast<std::uint8_t*>(a_ref);
		auto*       lock = reinterpret_cast<RE::BSReadWriteLock*>(base + 0xA8);
		lock->LockRead();
		const auto* list = *reinterpret_cast<const std::uint8_t* const*>(base + 0xA0);
		if (list) {
			const auto  n = *reinterpret_cast<const std::uint32_t*>(list + 0x28);
			const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(list + 0x30);
			for (std::uint32_t i = 0; entries && i < n && i < 100000; ++i) {
				const auto* e = entries + std::size_t(i) * 0x28;
				const auto* form = *reinterpret_cast<const RE::TESForm* const*>(e);
				if (!form) continue;
				const auto  type = At<std::uint8_t>(form, 0x2E);
				const bool  gear = type == kTypeWEAP || type == kTypeARMO;
				auto&       c = out[form->GetFormID()];
				const auto  stacks = *reinterpret_cast<const std::uint32_t*>(e + 0x10);
				const auto* s = *reinterpret_cast<const std::uint8_t* const*>(e + 0x18);
				for (std::uint32_t k = 0; s && k < stacks && k < 10000; ++k) {
					const auto* st = s + std::size_t(k) * 0x10;
					const int   count = *reinterpret_cast<const int*>(st + 8);
					void*       extra = *reinterpret_cast<void* const*>(st);
					using fn_t = bool (*)(void*, void*, void*, void*);
					const bool quest = extra && reinterpret_cast<fn_t>(kIsQuestExtra.address())(extra, nullptr, nullptr, nullptr);
					Variant    v;
					if (gear && extra) {
						StackMods sm{};
						const bool ok = ReadStackMods(extra, &sm);
						for (int m = 0; m < sm.n; ++m) {
							const auto it = mods.find(sm.ids[m]);
							if (it == mods.end()) continue;
							if (it->second.kind == 'Q') v.quality = std::max(v.quality, it->second.level);
							else v.effects.push_back(sm.ids[m]);
						}
						if (!logged) {
							logged = true;
							REX::INFO("market: first gear stack {:08X}: extra list read {}, {} extras, {} mods, quality {}, {} legendary", form->GetFormID(), ok,
								sm.types, sm.n, v.quality, v.effects.size());
						}
					}
					std::sort(v.effects.begin(), v.effects.end());
					if (v.quality > 1 || !v.effects.empty()) {
						v.key = "q" + std::to_string(v.quality);
						for (const auto id : v.effects) v.key += ":" + Hex8(id);
					}
					v.count = count;
					v.quest = quest;
					c.count += count;
					auto found = std::find_if(c.variants.begin(), c.variants.end(), [&](const Variant& a_v) { return a_v.key == v.key && a_v.quest == v.quest; });
					if (found != c.variants.end()) found->count += count;
					else c.variants.push_back(std::move(v));
				}
			}
		}
		lock->UnlockRead();
		return out;
	}

	bool Sellable(const RE::TESForm* a_form)
	{
		if (!a_form || a_form->GetFormID() == kCredits) return false;
		const auto type = At<std::uint8_t>(a_form, 0x2E);
		return type == kTypeMISC || type == kTypeAMMO || type == kTypeALCH || type == kTypeWEAP || type == kTypeARMO;
	}

	// Actor.IsEquipped (FUN_141FC8020, ID 116728) (vm, stack, actor, form): the VM is only used for a None form
	constexpr REL::ID kIsEquipped{ 116728 };
	// Form.HasKeyword (ID 117988) (vm, stack, form, keyword); the VM is only used for a None keyword
	constexpr REL::ID kFormHasKeyword{ 117988 };

	bool Worn(void* a_actor, const RE::TESForm* a_form)
	{
		if (!a_actor || !a_form) return false;
		using fn_t = bool (*)(void*, std::uint32_t, void*, const RE::TESForm*);
		return reinterpret_cast<fn_t>(kIsEquipped.address())(nullptr, 0, a_actor, a_form);
	}

	bool FormHasKeyword(const RE::TESForm* a_form, std::uint32_t a_keyword)
	{
		auto* kw = RE::TESForm::LookupByID(a_keyword);
		if (!a_form || !kw) return false;
		using fn_t = bool (*)(void*, std::uint32_t, const void*, const void*);
		return reinterpret_cast<fn_t>(kFormHasKeyword.address())(nullptr, 0, a_form, kw);
	}

	// market categories, in page order
	enum Category
	{
		kCatWeapon,
		kCatApparel,
		kCatResource,
		kCatJunk,
		kCatMisc,
		kCatAid,
		kCatAmmo,
		kCatCount
	};
	const char* const kCategoryNames[kCatCount] = { "武器", "装备", "资源", "垃圾", "杂物", "补给", "弹药" };

	// resources are MISC items with a rarity keyword (ResourceRarity00Common..04Unique, KYWD 0006FDB4-0006FDB8) or
	// ResourceTypeManufactured (0023CEB6); junk carries ObjectTypeJunk (000065BC)
	int CategoryOf(const RE::TESForm* a_form)
	{
		switch (At<std::uint8_t>(a_form, 0x2E)) {
		case kTypeWEAP: return kCatWeapon;
		case kTypeARMO: return kCatApparel;
		case kTypeALCH: return kCatAid;
		case kTypeAMMO: return kCatAmmo;
		default: break;
		}
		for (std::uint32_t kw = 0x0006FDB4; kw <= 0x0006FDB8; ++kw) {
			if (FormHasKeyword(a_form, kw)) return kCatResource;
		}
		if (FormHasKeyword(a_form, 0x0023CEB6)) return kCatResource;
		if (FormHasKeyword(a_form, 0x000065BC)) return kCatJunk;
		return kCatMisc;
	}

	// What a trader pays the player for one item, like the game's barter menu (FUN_140D834A0, ID 69504, seller /
	// buyer handles): the value, through the seller's perk entry point 0x3C ("modify sell price", the Commerce skill;
	// BGSEntryPoint handler FUN_140C94060, ID 67378: (entry point, perk owner, { other actor, ... }, float* value)),
	// times the game setting fVendorSellPriceMult (Setting ID 908998, value at +8; 0.5 by default), at least 1.
	constexpr REL::ID kHandleEntryPoint{ 67378 };
	constexpr REL::ID kVendorSellMult{ 908998 };

	// the perk call alone, guarded: the phone has no vendor, the player stands in as the buyer (the game passes the
	// buyer and an optional second object, which may be null). A fault leaves the value unchanged.
	float PerkedSell(float a_value, void* a_player)
	{
		void* target[2] = { a_player, nullptr };
		float v = a_value;
		__try {
			reinterpret_cast<void (*)(std::uint32_t, void*, void**, float*)>(kHandleEntryPoint.address())(0x3C, a_player, target, &v);
		} __except (1) {
			return a_value;
		}
		return v;
	}

	int SellPrice(int a_value)
	{
		auto* p = Player();
		float price = float(a_value);
		if (p) {
			const float perked = PerkedSell(price, p);
			if (std::isfinite(perked) && perked > 0.0f && perked < price * 4.0f) price = perked;
		}
		float mult = *reinterpret_cast<const float*>(kVendorSellMult.address() + 8);
		if (!std::isfinite(mult) || mult <= 0.0f || mult > 4.0f) mult = 0.5f;
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("market: value {} -> perked {} x fVendorSellPriceMult {}", a_value, price, mult);
		}
		return std::max(1, int(std::lround(price * mult)));
	}

	// display names: the game's quality prefixes (instance naming rules dn_CommonGun / dn_CommonArmor) and rarities
	std::string QualityName(int a_level)
	{
		switch (a_level) {
		case 2: return Lang::Pick("校准型", "Calibrated");
		case 3: return Lang::Pick("优选型", "Refined");
		case 4: return Lang::Pick("改进型", "Advanced");
		case 5: return Lang::Pick("卓越型", "Superior");
		default: return {};
		}
	}

	// weapons and apparel: by legendary effects; resources: by their ResourceRarity keyword (KYWD 0006FDB4-0006FDB8)
	std::string RarityOf(const RE::TESForm* a_form, const Variant& a_v)
	{
		const auto type = At<std::uint8_t>(a_form, 0x2E);
		if (type == kTypeWEAP || type == kTypeARMO) {
			static const std::pair<const char*, const char*> names[] = { { "普通", "Common" }, { "稀有", "Rare" }, { "史诗", "Epic" },
				{ "传奇", "Legendary" } };
			// stars = legendary effects, as the game shows them (up to four: ap_Legendary_rank_4 on four-star items)
			const auto  stars = a_v.effects.size();
			const auto  i = std::min<std::size_t>(stars, 3);
			std::string out = Lang::Pick(names[i].first, names[i].second);
			if (stars) out += " ";
			for (std::size_t s = 0; s < stars; ++s) out += "\xE2\x98\x85";  // ★
			return out;
		}
		static const std::pair<const char*, const char*> names[] = { { "普通", "Common" }, { "罕见", "Uncommon" }, { "稀有", "Rare" },
			{ "奇异", "Exotic" }, { "独特", "Unique" } };
		for (std::uint32_t k = 0; k < 5; ++k) {
			if (FormHasKeyword(a_form, 0x0006FDB4 + k)) return Lang::Pick(names[k].first, names[k].second);
		}
		return {};
	}

	std::string FullName(const RE::TESForm* a_form, const Variant& a_v)
	{
		auto       name = Name(a_form);
		const auto q = QualityName(a_v.quality);
		return q.empty() ? name : q + " " + name;
	}

	std::string Effects(const Variant& a_v)
	{
		std::string out;
		for (const auto id : a_v.effects) {
			const auto n = Name(RE::TESForm::LookupByID(id));
			if (n.empty()) continue;
			out += (out.empty() ? "" : " · ") + n;
		}
		return out;
	}

	std::uint32_t KeyHash(const std::string& a_key)
	{
		std::uint32_t h = 2166136261u;
		for (const unsigned char ch : a_key) h = (h ^ ch) * 16777619u;
		return h;
	}

	// one row of the market: a version of an item the player carries
	struct Held
	{
		std::uint32_t id = 0;
		std::string   key, name, rarity, effects;
		int           count = 0, price = 0;
		int           cat = kCatMisc;
		bool          single = true;  // the only version of this item in the pack (a sale takes "any" of the item)
		std::string   Link() const
		{
			char buf[40];
			std::snprintf(buf, sizeof(buf), "@sellitem:%08X:%08X", id, KeyHash(key));
			return buf;
		}
	};
	// sellable items the player carries, biggest lots first; cached for a few seconds (the search page asks too)
	std::vector<Held>                     g_held;
	std::chrono::steady_clock::time_point g_heldUntil{};

	void ForgetHoldings() { g_heldUntil = {}; }

	// the versions of a_form the market may sell: quest items left out; the weapon or suit the player wears stays (when
	// it is the only version, one fewer; with several versions the worn one is unknown and none can be sold)
	std::vector<Variant> SellableVariants(void* a_ref, const RE::TESForm* a_form, const Carried& a_c)
	{
		std::vector<Variant> out;
		for (const auto& v : a_c.variants) {
			if (!v.quest && v.count > 0) out.push_back(v);
		}
		const auto type = At<std::uint8_t>(a_form, 0x2E);
		if ((type == kTypeWEAP || type == kTypeARMO) && out.size() == 1 && Worn(a_ref, a_form)) {
			if (--out[0].count <= 0) out.clear();
		}
		return out;
	}

	const std::vector<Held>& Holdings()
	{
		const auto now = std::chrono::steady_clock::now();
		if (now < g_heldUntil) return g_held;
		g_heldUntil = now + std::chrono::seconds(10);
		g_held.clear();
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0)) return g_held;
		for (const auto& [id, c] : Inventory(p)) {
			auto* f = RE::TESForm::LookupByID(id);
			if (!Sellable(f)) continue;
			const int value = GoldValue(f);
			if (value <= 0 || Name(f).empty()) continue;
			const auto vs = SellableVariants(p, f, c);
			const int  cat = CategoryOf(f);
			const int  price = SellPrice(value);
			for (const auto& v : vs) {
				g_held.push_back({ id, v.key, FullName(f, v), RarityOf(f, v), Effects(v), v.count, price, cat, vs.size() == 1 });
			}
		}
		std::sort(g_held.begin(), g_held.end(), [](const Held& a_l, const Held& a_r) {
			return (long long)a_l.count * a_l.price > (long long)a_r.count * a_r.price;
		});
		return g_held;
	}

	// the current count of one version (0 when gone or no longer the only version of a weapon / suit)
	struct Now
	{
		int  count = 0;
		bool single = true;
	};
	Now VariantNow(void* a_ref, std::uint32_t a_item, const std::string& a_key)
	{
		auto* f = RE::TESForm::LookupByID(a_item);
		if (!a_ref || !Sellable(f)) return {};
		const auto inv = Inventory(a_ref);
		const auto it = inv.find(a_item);
		if (it == inv.end()) return {};
		const auto vs = SellableVariants(a_ref, f, it->second);
		Now        n;
		n.single = vs.size() <= 1;
		for (const auto& v : vs) {
			if (v.key == a_key) n.count = v.count;
		}
		return n;
	}

	// ---- listings: the items stay in the pack until a buyer pays (after some game hours); then they are taken ----
	// Stored in market.tsv of the character's folder ("v2" lines; older lines without the version key still load).
	// A save from before an event undoes it: a listing made after the loaded game time disappears, a sale, failure or
	// withdrawal after it is pending again.
	struct Listing
	{
		std::uint64_t n = 0;
		std::uint32_t item = 0;
		int           count = 0, price = 0;  // price: the whole lot
		double        listed = 0, sellAt = 0, paid = -1, cancelled = -1, failed = -1;
		std::string   key, name;
		bool          Open() const { return paid < 0 && cancelled < 0 && failed < 0; }
	};
	std::vector<Listing>                             g_listings;
	std::string                                      g_listingsKey;  // character folder they belong to
	std::map<std::uint32_t, std::vector<Web::Block>> g_saleReceipts;  // token -> receipt
	struct Offer
	{
		std::uint32_t item = 0;
		std::string   key, name;
		int           unit = 0;
	};
	std::map<std::uint32_t, Offer> g_offers;  // token of an item page's slider -> what it lists

	constexpr int kMaxListings = 5;  // items on sale at the same time

	std::filesystem::path ListingFile() { return g_charDir / L"market.tsv"; }

	std::string NoTabs(std::string a_s)
	{
		for (auto& ch : a_s) {
			if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
		}
		return a_s;
	}

	void SaveListings()
	{
		if (g_charDir.empty()) return;
		std::ofstream out(ListingFile(), std::ios::binary | std::ios::trunc);
		for (const auto& l : g_listings) {
			char line[256];
			std::snprintf(line, sizeof(line), "v2\t%llu\t%08X\t%d\t%d\t%.4f\t%.4f\t%.4f\t%.4f\t%.4f\t", static_cast<unsigned long long>(l.n), l.item, l.count,
				l.price, l.listed, l.sellAt, l.paid, l.cancelled, l.failed);
			out << line << NoTabs(l.key) << '\t' << NoTabs(l.name) << '\n';
		}
	}

	void LoadListings()
	{
		g_listings.clear();
		g_listingsKey = g_bankKey;
		std::ifstream in(ListingFile(), std::ios::binary);
		std::string   line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			Listing            l;
			unsigned long long n = 0;
			if (line.rfind("v2\t", 0) == 0) {
				int used = 0;
				if (std::sscanf(line.c_str() + 3, "%llu\t%X\t%d\t%d\t%lf\t%lf\t%lf\t%lf\t%lf\t%n", &n, &l.item, &l.count, &l.price, &l.listed, &l.sellAt, &l.paid,
						&l.cancelled, &l.failed, &used) < 9 || !used) {
					continue;
				}
				const auto rest = line.substr(3 + std::size_t(used));
				const auto tab = rest.find('\t');
				l.key = rest.substr(0, tab);
				l.name = tab == std::string::npos ? std::string{} : rest.substr(tab + 1);
			} else {  // the first format: listed items had already left the pack
				char name[200] = {};
				if (std::sscanf(line.c_str(), "%llu\t%X\t%d\t%d\t%lf\t%lf\t%lf\t%lf\t%199[^\n]", &n, &l.item, &l.count, &l.price, &l.listed, &l.sellAt, &l.paid,
						&l.cancelled, name) < 8) {
					continue;
				}
				l.name = name;
				l.key = "#taken";  // nothing to take at the sale
			}
			l.n = n;
			g_listings.push_back(std::move(l));
		}
	}

	std::vector<Listing>& Listings()
	{
		if (g_listingsKey != g_bankKey) LoadListings();
		return g_listings;
	}

	// listings still waiting for a buyer
	int OpenListings()
	{
		int n = 0;
		for (const auto& l : Listings()) n += l.Open();
		return n;
	}

	// how many of one version open listings already promise
	int Promised(std::uint32_t a_item, const std::string& a_key)
	{
		int n = 0;
		for (const auto& l : Listings()) {
			if (l.Open() && l.item == a_item && l.key == a_key) n += l.count;
		}
		return n;
	}

	std::vector<Web::Block> ListingsFull()
	{
		std::vector<Web::Block> out;
		out.push_back(Web::Paragraph(Fill(Tr("最多同时挂 {n} 件物品。撤回一件或等它成交后再挂。"), { { "n", std::to_string(kMaxListings) } })));
		out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
		return out;
	}

	// game hours until a buyer turns up: 1 to 12, longer for big lots
	double WaitHours(std::uint32_t a_item, int a_price, double a_now)
	{
		const auto h = Mix(a_item, std::uint64_t(a_now * 60.0));
		return 1.0 + double(h % 1000) / 1000.0 * (a_price > 5000 ? 11.0 : a_price > 1000 ? 7.0 : 4.0);
	}

	std::string HoursLeft(double a_hours)
	{
		if (a_hours < 1.0) return Fill(Tr("约 {n} 分钟"), { { "n", std::to_string(std::max(1, int(a_hours * 60.0))) } });
		return Fill(Tr("约 {n} 小时"), { { "n", std::to_string(int(std::ceil(a_hours))) } });
	}
}

namespace
{
	void FineTick();  // bounties, below
}

namespace Stats
{
	// once a second: undo listings a loaded save does not know yet; when a buyer arrives, take the items and pay, or
	// tell the player the sale failed when the pack no longer has them
	void MarketTick()
	{
		FineTick();
		if (g_bankKey.empty() || g_charDir.empty()) return;
		// only while the character the listings belong to is in the world: during a load the calendar already shows
		// the next save's time, which would undo listings of the wrong character
		auto* p = Player();
		if (!p || !At<void*>(p, 0xB0) || Hex8(CharacterId()) != g_bankKey) return;
		const double now = GameHours();
		if (now < 0) return;
		auto& list = Listings();
		bool  changed = false;
		for (auto it = list.begin(); it != list.end();) {
			if (it->listed > now + 0.01) {  // listed after the loaded save
				it = list.erase(it);
				changed = true;
				continue;
			}
			if (it->paid > now + 0.01) it->paid = -1, changed = true;
			if (it->cancelled > now + 0.01) it->cancelled = -1, changed = true;
			if (it->failed > now + 0.01) it->failed = -1, changed = true;
			++it;
		}
		for (auto& l : list) {
			if (!l.Open() || now < l.sellAt) continue;
			if (g_pendingAmount != 0) break;  // one sale per tick: the ledger labels one credit change at a time
			changed = true;
			const auto lot = l.name + " ×" + std::to_string(l.count);
			if (l.key != "#taken") {
				const auto have = VariantNow(p, l.item, l.key);
				if (have.count < l.count || !have.single) {
					l.failed = now;
					REX::INFO("market: listing {} failed: {:08X} x{} wanted, {} in the pack (single version {})", l.n, l.item, l.count, have.count, have.single);
					HudNotify(Tr("二手市场交易失败：") + lot);
					Net::SendMail(have.single ? "sellfail" : "sellfailv", lot, std::to_string(have.count), NetCtx());
					break;
				}
				RunNative(kExecuteConsole, "player.removeitem " + Hex8(l.item) + " " + std::to_string(l.count));
				ForgetHoldings();
			}
			l.paid = now;
			ExpectCredits(l.price, Tr("二手市场：") + lot);
			RunNative(kExecuteConsole, "player.additem 0000000F " + std::to_string(l.price));
			REX::INFO("market: listing {} sold: {:08X} x{} for {}", l.n, l.item, l.count, l.price);
			HudNotify(Tr("二手市场成交：") + lot + " +" + Grouped(l.price));
			Net::SendMail("sell", lot, Grouped(l.price), NetCtx());
			Net::OnEvent("sell", lot, "", NetCtx());
			break;
		}
		// finished listings stay: an older save may still need them (its sale is pending there). Only a very long
		// history is trimmed, oldest first.
		std::size_t finished = 0;
		for (const auto& l : list) finished += !l.Open();
		for (auto it = list.begin(); finished > 500 && it != list.end();) {
			if (!it->Open()) {
				it = list.erase(it);
				--finished;
				changed = true;
			} else {
				++it;
			}
		}
		if (changed) SaveListings();
	}

	std::vector<Web::Block> Market(const std::string& a_query)
	{
		std::vector<Web::Block> out;
		const auto              itemLink = [](const Held& a_h) {
            std::string sub = a_h.rarity.empty() ? std::string{} : a_h.rarity + " · ";
            sub += Fill(Tr("商店收购价 {p} 信用币 / 件"), { { "p", Grouped(a_h.price) } });
            if (!a_h.effects.empty()) sub += " · " + a_h.effects;
            return Web::Link(a_h.name + " ×" + std::to_string(a_h.count), a_h.Link(), sub);
		};
		if (!a_query.empty()) {  // "@sell:<query>": the items whose name matches
			out.push_back(Web::Link(Tr("重新搜索…"), "#kbd:market:@sell:", Tr("按顺序输入名字、拼音或首字母中的几个字母")));
			int found = 0;
			for (const auto& h : Holdings()) {
				if (!Net::LooseMatches(h.name + " " + h.effects + " " + h.rarity, a_query) || found >= 80) continue;
				if (!found) out.push_back(Web::Heading(Tr("搜索结果")));
				out.push_back(itemLink(h));
				++found;
			}
			if (!found) out.push_back(Web::Paragraph(Tr("你身上没有符合的物品。")));
			out.push_back(Web::Rule());
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			return out;
		}
		const double                now = GameHours();
		std::vector<const Listing*> open, done;
		for (const auto& l : Listings()) {
			if (l.cancelled >= 0) continue;
			(l.Open() ? open : done).push_back(&l);
		}
		if (!open.empty()) {
			out.push_back(Web::Heading(std::string(Tr("挂单中")) + " " + std::to_string(open.size()) + " / " + std::to_string(kMaxListings)));
			for (auto it = open.rbegin(); it != open.rend(); ++it) {
				const auto* l = *it;
				char        target[64];
				std::snprintf(target, sizeof(target), "@unlist:%llu:%u", static_cast<unsigned long long>(l->n), ++g_payToken);
				out.push_back(Web::Link(l->name + " ×" + std::to_string(l->count), target,
					Grouped(l->price) + Tr(" 信用币") + " · " + Tr("等待买家，") + HoursLeft(std::max(0.0, l->sellAt - now)) + " · " + Tr("选中可撤回")));
			}
		}
		if (!done.empty()) {
			out.push_back(Web::Heading(Tr("最近成交")));
			int shown = 0;
			for (auto it = done.rbegin(); it != done.rend() && shown < 10; ++it, ++shown) {
				const auto* l = *it;
				out.push_back(Web::Pair(l->name + " ×" + std::to_string(l->count), l->paid >= 0 ? "+" + Grouped(l->price) : std::string(Tr("交易失败"))));
			}
		}
		const auto& held = Holdings();
		out.push_back(Web::Heading(Tr("你的物品")));
		if (held.empty()) {
			out.push_back(Web::Paragraph(Tr("你身上没有可以出售的物品。")));
			return out;
		}
		out.push_back(Web::Link(Tr("搜索物品…"), "#kbd:market:@sell:", Tr("按顺序输入名字、拼音或首字母中的几个字母")));
		// by category (biggest lots first inside each); a long category shows its first 25, the search finds the rest
		for (int cat = 0; cat < kCatCount; ++cat) {
			int total = 0;
			for (const auto& h : held) total += h.cat == cat;
			if (!total) continue;
			out.push_back(Web::Heading(std::string(Tr(kCategoryNames[cat])) + " (" + std::to_string(total) + ")"));
			int shown = 0;
			for (const auto& h : held) {
				if (h.cat != cat || shown >= 25) continue;
				out.push_back(itemLink(h));
				++shown;
			}
			if (total > shown) out.push_back(Web::Note(Fill(Tr("还有 {n} 件，用搜索查找。"), { { "n", std::to_string(total - shown) } })));
		}
		return out;
	}

	// "@sellitem:<item>:<version hash>"
	std::vector<Web::Block> MarketItem(const std::string& a_arg)
	{
		std::vector<Web::Block> out;
		char*                   end = nullptr;
		const auto              id = std::uint32_t(std::strtoul(a_arg.c_str(), &end, 16));
		const auto              hash = end && *end == ':' ? std::uint32_t(std::strtoul(end + 1, nullptr, 16)) : KeyHash({});
		auto*                   f = RE::TESForm::LookupByID(id);
		ForgetHoldings();
		const Held* h = nullptr;
		for (const auto& x : Holdings()) {
			if (x.id == id && KeyHash(x.key) == hash) h = &x;
		}
		const int value = f ? GoldValue(f) : 0;
		if (!f || !h || value <= 0) {
			out.push_back(Web::Paragraph(Tr("你已经没有这件物品了。")));
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			return out;
		}
		const bool gear = At<std::uint8_t>(f, 0x2E) == kTypeWEAP || At<std::uint8_t>(f, 0x2E) == kTypeARMO;
		const int  promised = Promised(id, h->key);
		const int  free = h->count - promised;
		out.push_back(Web::Heading(h->name));
		if (!h->rarity.empty()) out.push_back(Web::Pair(Tr("稀有度"), h->rarity));
		if (!h->effects.empty()) out.push_back(Web::Pair(Tr("传奇词条"), h->effects));
		out.push_back(Web::Pair(Tr("持有"), "×" + std::to_string(h->count)));
		if (promised > 0) out.push_back(Web::Pair(Tr("已挂单"), "×" + std::to_string(promised)));
		out.push_back(Web::Pair(Tr("物品价值"), Grouped(value) + Tr(" 信用币")));
		out.push_back(Web::Pair(Tr("挂单价"), Grouped(h->price) + Tr(" 信用币 / 件")));
		out.push_back(Web::Note(Tr("挂单价和商店收购价相同（含你的商贸技能）。物品留在背包里，买家几小时内（游戏时间）付款时才扣除；到时背包里不够，交易失败。成交前可以撤回。")));
		if (gear) out.push_back(Web::Note(Tr("按基础型号计价，改装和传奇词条不计入价格。身上穿戴的那一件不会挂出。")));
		out.push_back(Web::Rule());
		if (!h->single) {
			out.push_back(Web::Paragraph(Tr("你身上有这件物品的多个不同版本，无法确定成交时扣除哪一件，所以暂时不能挂出。先把其他版本放进飞船货舱再来。")));
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			return out;
		}
		if (free <= 0) {
			out.push_back(Web::Paragraph(Tr("这件物品已经全部挂出了。")));
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			return out;
		}
		if (OpenListings() >= kMaxListings) {
			for (auto& b : ListingsFull()) out.push_back(std::move(b));
			return out;
		}
		// one slider: Left / Right pick the count, Enter lists that many ({n} and {total} are filled in by the browser)
		char target[80];
		std::snprintf(target, sizeof(target), "@list:%08X:{n}:{total}:%u", id, ++g_payToken);
		while (g_offers.size() >= 50) g_offers.erase(g_offers.begin());
		g_offers[g_payToken] = { id, h->key, h->name, h->price };
		out.push_back(Web::Slider(Tr("挂出数量"), target, Tr("挂出 {n} 件 · 共 {total} 信用币 · 确认挂出"), 1, free, free, h->price));
		out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
		return out;
	}

	// "@list:<item>:<count>:<price>:<token>": a listing; the items stay in the pack until the buyer pays (MarketTick)
	std::vector<Web::Block> MarketSell(const std::string& a_id)
	{
		const auto o = ParseOrder(a_id);
		if (auto it = g_saleReceipts.find(o.token); it != g_saleReceipts.end()) return it->second;
		std::vector<Web::Block> out;
		auto*                   f = RE::TESForm::LookupByID(o.item);
		auto*                   p = Player();
		const double            now = GameHours();
		const auto              offer = g_offers.find(o.token);
		if (offer == g_offers.end() || offer->second.item != o.item || !ValidOrder(o, f, offer->second.name) || !p || now < 0 || g_charDir.empty()) {
			out.push_back(Web::Paragraph(Tr("订单无效。")));
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			return out;
		}
		const auto of = offer->second;
		while (g_saleReceipts.size() >= 50) g_saleReceipts.erase(g_saleReceipts.begin());
		const auto have = VariantNow(p, o.item, of.key);
		if (!have.single || have.count - Promised(o.item, of.key) < o.count || o.price > SellPrice(GoldValue(f)) * o.count) {
			out.push_back(Web::Paragraph(Tr("你身上的数量不够了。")));
			out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
			g_saleReceipts[o.token] = out;
			return out;
		}
		if (OpenListings() >= kMaxListings) {
			out = ListingsFull();
			g_saleReceipts[o.token] = out;
			return out;
		}
		auto&   list = Listings();
		Listing l;
		l.n = list.empty() ? 1 : list.back().n + 1;
		l.item = o.item;
		l.count = o.count;
		l.price = o.price;
		l.listed = now;
		l.sellAt = now + WaitHours(o.item, o.price, now);
		l.key = of.key;
		l.name = of.name;
		list.push_back(l);
		SaveListings();
		REX::INFO("market: listed {:08X} '{}' x{} for {}, sells at {:.2f} (now {:.2f})", o.item, of.key, o.count, o.price, l.sellAt, now);
		out.push_back(Web::Heading(Tr("已挂出")));
		out.push_back(Web::Pair(Tr("物品"), of.name + " ×" + std::to_string(o.count)));
		out.push_back(Web::Pair(Tr("挂单价"), Grouped(o.price) + Tr(" 信用币")));
		out.push_back(Web::Pair(Tr("预计成交"), HoursLeft(l.sellAt - now)));
		out.push_back(Web::Note(Tr("物品留在你的背包里，成交时才扣除，信用币自动到账并会收到星邮通知。到时背包里不够，交易失败。")));
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("继续挂单"), "market:"));
		g_saleReceipts[o.token] = out;
		return out;
	}

	// "@unlist:<n>:<token>": withdraw a listing (the items never left the pack)
	std::vector<Web::Block> MarketCancel(const std::string& a_id)
	{
		const auto  colon = a_id.find(':');
		const char* s = colon == std::string::npos ? "" : a_id.c_str() + colon + 1;
		char*       end = nullptr;
		const auto  n = std::strtoull(s, &end, 10);
		const auto  token = end && *end == ':' ? std::uint32_t(std::strtoul(end + 1, nullptr, 10)) : 0u;
		if (auto it = g_saleReceipts.find(token); token && it != g_saleReceipts.end()) return it->second;
		std::vector<Web::Block> out;
		Listing*                l = nullptr;
		for (auto& x : Listings()) {
			if (x.n == n) l = &x;
		}
		const double now = GameHours();
		if (!token || token > g_payToken || !l || now < 0) {
			out.push_back(Web::Paragraph(Tr("订单无效。")));
		} else if (l->paid >= 0) {
			out.push_back(Web::Paragraph(Tr("已经成交，无法撤回。")));
		} else if (l->cancelled >= 0 || l->failed >= 0) {
			out.push_back(Web::Paragraph(Tr("这笔挂单已经结束了。")));
		} else {
			l->cancelled = now;
			if (l->key == "#taken") RunNative(kExecuteConsole, "player.additem " + Hex8(l->item) + " " + std::to_string(l->count));  // first format
			ForgetHoldings();
			SaveListings();
			REX::INFO("market: listing {} withdrawn ({:08X} x{})", l->n, l->item, l->count);
			out.push_back(Web::Heading(Tr("已撤回")));
			out.push_back(Web::Pair(Tr("物品"), l->name + " ×" + std::to_string(l->count)));
			out.push_back(Web::Note(Tr("挂单已撤回，物品在你的背包里。")));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回二手市场"), "market:"));
		while (g_saleReceipts.size() >= 50) g_saleReceipts.erase(g_saleReceipts.begin());
		if (token) g_saleReceipts[token] = out;
		return out;
	}
}

namespace
{
	// ---- bounties ----
	struct CrimeFaction
	{
		std::uint32_t id;
		const char*   zh;
		const char*   en;
	};
	constexpr CrimeFaction kCrimeFactions[] = {
		{ 0x0005BD93, "联合殖民地", "United Colonies" }, { 0x000638E5, "自由星系联盟", "Freestar Collective" }, { 0x0026FDEA, "霓虹城", "Neon" },
		{ 0x002758C5, "瓦鲁家族", "House Va'ruun" }, { 0x00010B30, "深红舰队", "Crimson Fleet" }, { 0x0026310C, "天堂乐园", "Paradiso" },
		{ 0x0028B926, "Eleos 疗养院", "Eleos Retreat" }, { 0x002B209D, "红里", "Red Mile" }, { 0x0028B3AE, "地球殖民飞船永恒号", "ECS Constant" },
		{ 0x00299F72, "坩埚地", "Crucible" },
	};

	std::string FactionName(const CrimeFaction& a_f)
	{
		auto name = Name(RE::TESForm::LookupByID(a_f.id));
		return name.empty() ? std::string(Lang::Pick(a_f.zh, a_f.en)) : name;
	}

	int CrimeGold(std::uint32_t a_faction)
	{
		auto* f = RE::TESForm::LookupByID(a_faction);
		if (!f || At<std::uint8_t>(f, 0x2E) != 0x0D) return 0;  // FACT
		using fn_t = int (*)(void*, std::uint32_t, RE::TESForm*);
		return reinterpret_cast<fn_t>(kGetCrimeGold.address())(nullptr, 0, f);
	}

	std::map<std::uint32_t, std::vector<Web::Block>> g_fineReceipts;  // token -> receipt

	// a fine whose credits did not leave the balance at once: checked again after a few seconds (FineTick)
	struct FineCheck
	{
		std::uint32_t                         faction = 0;
		int                                   gold = 0;
		long long                             before = 0;
		std::chrono::steady_clock::time_point at{};
	};
	std::vector<FineCheck> g_fineChecks;

	// the bounty is clear but the credits never left: take them now (once)
	void FineTick()
	{
		const auto now = std::chrono::steady_clock::now();
		auto*      p = Player();
		for (auto it = g_fineChecks.begin(); it != g_fineChecks.end();) {
			if (now < it->at) {
				++it;
				continue;
			}
			if (p && Credits(p) == it->before && CrimeGold(it->faction) == 0) {
				RunNative(kExecuteConsole, "player.removeitem 0000000F " + std::to_string(it->gold));
				REX::INFO("bounty: {:08X} cleared without taking the fine; took {} credits", it->faction, it->gold);
			}
			it = g_fineChecks.erase(it);
		}
	}
}

namespace Stats
{
	std::vector<Web::Block> Bounty()
	{
		std::vector<Web::Block> out;
		const int               credits = Credits(Player());
		int                     wanted = 0;
		out.push_back(Web::Pair(Tr("你的余额"), Grouped(credits) + Tr(" 信用币")));
		out.push_back(Web::Heading(Tr("通缉记录")));
		for (const auto& f : kCrimeFactions) {
			const int gold = CrimeGold(f.id);
			if (gold <= 0) continue;
			++wanted;
			char target[64];
			std::snprintf(target, sizeof(target), "@paybounty:%08X:%u", f.id, ++g_payToken);
			if (credits >= gold) out.push_back(Web::Link(FactionName(f), target, Fill(Tr("悬赏 {n} 信用币 · 在线缴清"), { { "n", Grouped(gold) } })));
			else out.push_back(Web::Pair(FactionName(f), Fill(Tr("悬赏 {n} 信用币（余额不足）"), { { "n", Grouped(gold) } })));
		}
		if (!wanted) out.push_back(Web::Paragraph(Tr("你目前没有被任何势力通缉。保持下去。")));
		out.push_back(Web::Heading(Tr("各地执法")));
		for (const auto& f : kCrimeFactions) {
			if (CrimeGold(f.id) <= 0) out.push_back(Web::Pair(FactionName(f), Tr("无记录")));
		}
		return out;
	}

	std::vector<Web::Block> PayBounty(const std::string& a_id)
	{
		const auto  colon = a_id.find(':');
		const char* p = colon == std::string::npos ? "" : a_id.c_str() + colon + 1;
		char*       end = nullptr;
		const auto  faction = std::uint32_t(std::strtoul(p, &end, 16));
		const auto  token = end && *end == ':' ? std::uint32_t(std::strtoul(end + 1, nullptr, 10)) : 0u;
		if (auto it = g_fineReceipts.find(token); it != g_fineReceipts.end()) return it->second;
		std::vector<Web::Block> out;
		const CrimeFaction*     def = nullptr;
		for (const auto& f : kCrimeFactions) {
			if (f.id == faction) def = &f;
		}
		auto* player = Player();
		if (!def || !token || token > g_payToken || !player) {
			out.push_back(Web::Paragraph(Tr("请求无效。")));
			out.push_back(Web::Link(Tr("返回通缉查询"), "bounty:"));
			return out;
		}
		while (g_fineReceipts.size() >= 50) g_fineReceipts.erase(g_fineReceipts.begin());
		const int gold = CrimeGold(faction);
		const int before = Credits(player);
		if (gold <= 0 || before < gold) {
			out.push_back(Web::Paragraph(Tr(gold <= 0 ? "没有需要缴纳的罚款。" : "余额不足。")));
			out.push_back(Web::Link(Tr("返回通缉查询"), "bounty:"));
			g_fineReceipts[token] = out;
			return out;
		}
		const auto name = FactionName(*def);
		const auto what = Tr("罚款：") + name;
		ExpectCredits(-gold, what);
		using pay_t = void (*)(void*, std::uint32_t, RE::TESForm*, bool, bool);
		reinterpret_cast<pay_t>(kPayCrimeGold.address())(nullptr, 0, RE::TESForm::LookupByID(faction), false, false);
		const int after = Credits(player);
		const int left = CrimeGold(faction);
		if (after == before && left == 0) {
			// cleared, credits not taken yet: the game may take them a moment later, so look again in a few seconds
			g_fineChecks.push_back({ faction, gold, before, std::chrono::steady_clock::now() + std::chrono::seconds(3) });
		}
		REX::INFO("bounty: paid {} to {:08X} (credits {} -> {}, bounty left {})", gold, faction, before, Credits(player), left);
		if (left == 0) {
			HudNotify(what + " -" + Grouped(gold));
			Net::SendMail("bounty", name, Grouped(gold), NetCtx());
		}
		out.push_back(Web::Heading(left == 0 ? Tr("罚款已缴清") : Tr("缴款未完成")));
		out.push_back(Web::Pair(Tr("势力"), name));
		out.push_back(Web::Pair(Tr("金额"), Grouped(gold) + Tr(" 信用币")));
		if (left > 0) out.push_back(Web::Paragraph(Tr("执法系统没有接受这笔付款，请稍后再试，或者当面缴纳。")));
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回通缉查询"), "bounty:"));
		g_fineReceipts[token] = out;
		return out;
	}

	bool PlanetWeather(float& a_celsius, float& a_atm, float& a_g)
	{
		auto* p = Player();
		void* planet = p && At<void*>(p, 0xB0) ? PlanetOf(p) : nullptr;
		if (!planet) return false;
		const float raw = PlanetFloat(kPlanetTemperature, planet);
		a_celsius = std::isfinite(raw) ? (raw > 150.0f ? raw - 273.15f : raw) : NAN;  // kelvin assumed above 150, as Planet()
		a_atm = PlanetFloat(kPlanetPressure, planet);
		a_g = PlanetFloat(kPlanetGravity, planet);
		static std::uint32_t logged = 0;
		if (logged != FormID(planet)) {
			logged = FormID(planet);
			REX::INFO("weather: planet {:08X} '{}' raw temperature {} pressure {} gravity {}", logged, Name(planet), raw, a_atm, a_g);
		}
		// GetPressure reads a planet component and gives 0 when the planet has none: 0 is "not known", not "no air"
		if (!(a_atm > 0.0f)) a_atm = NAN;
		return true;
	}

	float PlayerAltitude()
	{
		auto* p = Player();
		if (!p || !CurrentGeo().gps) return NAN;
		return PosOf(p).z;
	}

	std::vector<Web::Block> Planet()
	{
		std::vector<Web::Block> out;
		auto*                   p = Player();
		const auto              geo = CurrentGeo();
		void*                   planet = p && At<void*>(p, 0xB0) ? PlanetOf(p) : nullptr;
		if (!planet) {
			out.push_back(Web::Paragraph(Tr("你在太空中，这里没有天气。")));
			if (!geo.system.empty()) out.push_back(Web::Pair(Tr("星系"), geo.system));
			return out;
		}
		const float gravity = PlanetFloat(kPlanetGravity, planet);
		const float rawTemp = PlanetFloat(kPlanetTemperature, planet);
		const float pressure = PlanetFloat(kPlanetPressure, planet);
		const float day = PlanetFloat(kPlanetDayLength, planet);
		float       survey = PlanetFloat(kPlanetSurvey, planet);
		static std::uint32_t logged = 0;
		if (logged != FormID(planet)) {
			logged = FormID(planet);
			REX::INFO("weather: planet {:08X} '{}' gravity {} temperature {} pressure {} day {} survey {}", logged, Name(planet), gravity, rawTemp, pressure, day, survey);
		}
		// assumed kelvin when above 150 (checked in the log line above)
		const float temp = std::isfinite(rawTemp) ? (rawTemp > 150.0f ? rawTemp - 273.15f : rawTemp) : NAN;
		if (std::isfinite(survey) && survey <= 1.0f) survey *= 100.0f;
		out.push_back(Web::Heading(Name(planet)));
		if (!geo.system.empty()) out.push_back(Web::Note(geo.system + (geo.place.empty() ? "" : " · " + geo.place)));
		// GetPressure gives 0 when the planet has no pressure component (Jemison did): then the air is not known
		const bool known = std::isfinite(pressure) && pressure > 0.0f;
		const bool air = !known || pressure > 0.01f;
		if (std::isfinite(temp)) out.push_back(Web::Pair(Tr("气温"), Fmt("%.0f °C", temp)));
		if (std::isfinite(gravity)) out.push_back(Web::Pair(Tr("重力"), Fmt("%.2f g", gravity)));
		if (known) out.push_back(Web::Pair(Tr("气压"), air ? Fmt("%.2f atm", pressure) : std::string(Tr("无大气"))));
		const double hours = GameHours();
		if (std::isfinite(day) && day > 0) {
			out.push_back(Web::Pair(Tr("一天长度"), Fmt(Tr("%.1f 小时"), day)));
			if (hours >= 0) {
				const double local = std::fmod(hours, double(day)) / double(day) * 24.0;
				char         buf[32];
				std::snprintf(buf, sizeof(buf), "%02d:%02d", int(local) % 24, int((local - std::floor(local)) * 60.0) % 60);
				out.push_back(Web::Pair(Tr("当地时间（估算）"), buf));
			}
		}
		if (std::isfinite(survey) && survey >= 0) out.push_back(Web::Pair(Tr("勘探进度"), Fmt("%.0f%%", survey), std::clamp(survey / 100.0f, 0.0f, 1.0f)));
		// forecast: picked per planet and game day from conditions that fit the temperature and the air
		out.push_back(Web::Heading(Tr("未来三天")));
		if (!air) {
			out.push_back(Web::Paragraph(Tr("没有大气，也就没有天气。注意辐射和温差。")));
			return out;
		}
		static const char* kCold[] = { "暴风雪", "冰晶雾", "晴，极寒", "大风，极寒" };
		static const char* kHot[] = { "酷热", "沙尘暴", "晴，高温", "热浪" };
		static const char* kMild[] = { "晴", "多云", "小雨", "大风", "雾", "雷阵雨" };
		static const char* kDays[] = { "今天", "明天", "后天" };
		const auto         today = std::uint64_t(std::max(0.0, hours) / 24.0);
		for (int d = 0; d < 3; ++d) {
			const auto  h = Mix(FormID(planet), today + std::uint64_t(d));
			const char* sky = !std::isfinite(temp) ? kMild[h % std::size(kMild)] :
			                  temp < -30.0f        ? kCold[h % std::size(kCold)] :
			                  temp > 45.0f         ? kHot[h % std::size(kHot)] :
			                                         kMild[h % std::size(kMild)];
			std::string t;
			if (std::isfinite(temp)) {
				const float swing = std::max(3.0f, std::abs(temp) * 0.15f);
				const float lo = temp - swing * float((h >> 8) % 100) / 100.0f, hi = temp + swing * float((h >> 16) % 100) / 100.0f;
				t = Fmt("  %.0f", lo) + Fmt(" ~ %.0f °C", hi);
			}
			out.push_back(Web::Pair(Tr(kDays[d]), std::string(Tr(sky)) + t));
		}
		out.push_back(Web::Note(Tr("预报由星网气象站根据星球环境推算，仅供参考。")));
		return out;
	}
}

namespace
{
	// ---- real estate: Starfield.esm player homes (door key KEYM; price from the GLOB named in the comment) ----
	struct HomeDef
	{
		const char*   zh;
		const char*   en;
		const char*   cityZh;
		const char*   cityEn;
		std::uint32_t key;
		int           price;  // 0: not for sale (a quest reward)
	};
	constexpr HomeDef kHomeList[] = {
		{ "深井区公寓", "The Well apartment", "新亚特兰蒂斯城", "New Atlantis", 0x00119AA8, 30000 },  // PlayerHouse_NA_WellCost
		{ "顶层公寓", "Penthouse", "新亚特兰蒂斯城", "New Atlantis", 0x000C368B, 0 },
		{ "核心区住宅", "Core house", "阿基拉城", "Akila City", 0x000C368D, 78000 },  // PlayerHouse_AC_CoreCost
		{ "中城住宅", "Midtown house", "阿基拉城", "Akila City", 0x000C3690, 45000 },  // PlayerHouse_AC_MidtownCost
		{ "贸易塔公寓", "Trade Tower apartment", "霓虹城", "Neon", 0x00370988, 235000 },  // FCNeon_TradeTowerHomeGlobal
		{ "睡眠舱", "Sleepcrate", "霓虹城", "Neon", 0x00370989, 6500 },  // FCNeon_SleepcrateHomeGlobal
		{ "Bayu 顶层公寓", "Bayu's penthouse", "霓虹城", "Neon", 0x0003586B, 0 },
	};
}

namespace Stats
{
	std::vector<Web::Block> Homes()
	{
		std::vector<Web::Block>     out;
		auto*                       p = Player();
		const int                   credits = Credits(p);
		std::vector<const HomeDef*> owned, sale;
		for (const auto& h : kHomeList) {
			(ItemCount(p, RE::TESForm::LookupByID(h.key)) > 0 ? owned : sale).push_back(&h);
		}
		auto name = [](const HomeDef& a_h) { return std::string(Lang::Pick(a_h.zh, a_h.en)); };
		auto city = [](const HomeDef& a_h) { return std::string(Lang::Pick(a_h.cityZh, a_h.cityEn)); };
		out.push_back(Web::Heading(Tr("我的房产")));
		if (owned.empty()) out.push_back(Web::Paragraph(Tr("你还没有自己的房子。")));
		for (const auto* h : owned) out.push_back(Web::Pair(name(*h), city(*h) + " · " + Tr("已拥有")));
		out.push_back(Web::Heading(Tr("在售房源")));
		for (const auto* h : sale) {
			if (!h->price) {
				out.push_back(Web::Pair(name(*h) + " · " + city(*h), Tr("非卖品，完成当地任务获得")));
				continue;
			}
			std::string value = Grouped(h->price) + Tr(" 信用币");
			if (credits < h->price) value += std::string(" · ") + Tr("差 ") + Grouped(h->price - credits);
			out.push_back(Web::Pair(name(*h) + " · " + city(*h), value, std::clamp(float(credits) / float(h->price), 0.0f, 1.0f)));
		}
		return out;
	}

	std::vector<Web::Block> Search(const std::string& a_query)
	{
		std::vector<Net::Item> extra;
		for (const auto& h : Holdings()) {
			extra.push_back({ h.name, Fill(Tr("二手市场 · 持有 {n}"), { { "n", std::to_string(h.count) } }) + (h.rarity.empty() ? "" : " · " + h.rarity),
				"market:" + h.Link(), h.effects });
		}
		for (const auto& h : kHomeList) {
			extra.push_back({ std::string(Lang::Pick(h.zh, h.en)), std::string(Tr("星际地产")) + " · " + Lang::Pick(h.cityZh, h.cityEn), "homes:",
				std::string(h.zh) + " " + h.en + " " + h.cityZh + " " + h.cityEn });
		}
		for (const auto& f : kCrimeFactions) {
			extra.push_back({ FactionName(f), Tr("星联执法 · 通缉查询"), "bounty:", std::string(f.zh) + " " + f.en });
		}
		for (const auto& c : Contacts()) extra.push_back({ c.name, std::string(Tr("船员")) + " · " + c.where, "social:", "" });
		const auto geo = CurrentGeo();
		if (!geo.planet.empty()) extra.push_back({ geo.planet, Tr("星球天气"), "weather:", geo.system + " " + geo.place });
		return Net::Search(a_query, extra, GameHours());
	}

	std::vector<Web::Block> Trending()
	{
		const auto geo = CurrentGeo();
		return Net::Trending(News({}), !geo.place.empty() ? geo.place : geo.planet, GameHours());
	}

	double NetHours() { return GameHours(); }
}

namespace Stats
{
	long long PlayerCredits() { return LedgerCredits(Player()); }

	int TotalBounty()
	{
		int sum = 0;
		for (const auto& f : kCrimeFactions) sum += std::max(0, CrimeGold(f.id));
		return sum;
	}

	std::string PlayerName()
	{
		auto* p = Player();
		return p ? Name(p) : std::string{};
	}

	bool DiceBet(long long a_stake, long long a_payout)
	{
		auto* p = Player();
		const long long before = LedgerCredits(p);
		// no bet on the felt brings back more than 61 times itself (a total of 4 or 17)
		if (a_stake <= 0 || a_stake > 1000000 || a_payout > 61 * a_stake || before < a_stake) {
			REX::INFO("dice: bet {} refused (credits {})", a_stake, before);
			return false;
		}
		const long long net = a_payout - a_stake;
		if (net != 0) {
			ExpectCredits(net, Tr("星河骰宝"));
			Console(std::string(net > 0 ? "player.additem 0000000F " : "player.removeitem 0000000F ") + std::to_string(net > 0 ? net : -net));
		}
		REX::INFO("dice: bet {} paid {} (credits {} -> {})", a_stake, a_payout, before, LedgerCredits(p));
		return true;
	}
}

// ---- StarPhoneAPI data (extdata.cpp) ----
namespace Stats
{
	std::string FormName(std::uint32_t a_formID) { return Name(RE::TESForm::LookupByID(a_formID)); }

	const char* TypeCode(std::uint8_t a_type)
	{
		switch (a_type) {
		case kTypeBOOK: return "BOOK";
		case kTypeARMO: return "ARMO";
		case kTypeMISC: return "MISC";
		case kTypeWEAP: return "WEAP";
		case kTypeAMMO: return "AMMO";
		case kTypeKEYM: return "KEYM";
		case kTypeALCH: return "ALCH";
		default: return "OTHR";
		}
	}

	// The player's pack, walked like Inventory() above but without reading weapon / apparel mods: one line per base
	// item. Cheap enough for once a second (a few hundred entries, under the list's read lock).
	std::vector<Item> Items(std::uint8_t a_type)
	{
		std::vector<Item> out;
		auto* base = reinterpret_cast<std::uint8_t*>(Player());
		if (!base) return out;
		auto* lock = reinterpret_cast<RE::BSReadWriteLock*>(base + 0xA8);
		lock->LockRead();
		const auto* list = *reinterpret_cast<const std::uint8_t* const*>(base + 0xA0);
		if (list) {
			const auto  n = *reinterpret_cast<const std::uint32_t*>(list + 0x28);
			const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(list + 0x30);
			out.reserve(n);
			for (std::uint32_t i = 0; entries && i < n && i < 100000; ++i) {
				const auto* e = entries + std::size_t(i) * 0x28;
				const auto* form = *reinterpret_cast<const RE::TESForm* const*>(e);
				if (!form) continue;
				const auto type = At<std::uint8_t>(form, 0x2E);
				if (a_type && type != a_type) continue;
				Item        it{ form->GetFormID(), type, 0, false };
				const auto  stacks = *reinterpret_cast<const std::uint32_t*>(e + 0x10);
				const auto* s = *reinterpret_cast<const std::uint8_t* const*>(e + 0x18);
				for (std::uint32_t k = 0; s && k < stacks && k < 10000; ++k) {
					const auto* st = s + std::size_t(k) * 0x10;
					it.count += *reinterpret_cast<const int*>(st + 8);
					void* extra = *reinterpret_cast<void* const*>(st);
					using fn_t = bool (*)(void*, void*, void*, void*);
					if (!it.quest && extra && reinterpret_cast<fn_t>(kIsQuestExtra.address())(extra, nullptr, nullptr, nullptr)) it.quest = true;
				}
				if (it.count > 0) out.push_back(it);
			}
		}
		lock->UnlockRead();
		return out;
	}
}

namespace Stats
{
	std::filesystem::path CharacterDirOf(const std::string& a_id)
	{
		const auto root = BankRoot();
		return root.empty() || a_id.empty() ? std::filesystem::path{} : root / L"PhoneBank" / std::filesystem::path(a_id);
	}

	std::filesystem::path SaveFolder()
	{
		const auto root = BankRoot();
		return root.empty() ? std::filesystem::path{} : root / L"Saves";
	}

	void ForgetCharacter()
	{
		g_bankKey.clear();      // BankTick opens the ledger, Crewline, SolNet, messages and SSNN again
		g_listingsKey = "~";    // Listings() reads market.tsv again
		g_listings.clear();
		g_seenCredits = -1;
		g_candCredits = -1;
		g_pendingAmount = 0;
		Feed::Close();  // FeedTick (Crewline, SSNN), FeedEvent and SolNet wait for BankTick to open them again
		Net::Close();
		Dial::Close();
		Courier::Close();
		g_offered.clear();
		g_seen.clear();
		g_seenBaseline = false;
		Ui::SetMessageFile("");  // the same file name again later must read it again
	}
}
