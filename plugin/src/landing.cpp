// Star Map share codes, game side (Starfield.exe 1.16.244). The codec is sharecode.cpp; the app apps/starmap.cpp.
//
// Landing at a latitude / longitude (found for the outpost-backup project, Iced + in-game tests 2026-11-14):
//   SetLandingSite                ID 51740  (manager, out, u32 planet form ID, double* site): site+0 longitude,
//                                 site+8 latitude, radians; writes BGSPlanet::Manager (ID 945580) +0x98 / +0xA0
//   its callers                   LandAtLatLon ID 51739 +0x83 (a save is loaded: restores the landing zone),
//                                 star map landing ID 97897 +0x1EB (the player picks a spot on the planet),
//                                 ID 97898 +0x2D2, LandAtRef ID 97899 +0x170
// Only the star map call is replaced: when a code is armed for that planet its coordinates replace the clicked ones,
// once. Overriding exactly this call put the ship down at the stored coordinates in game (OSBLanding plugin).
// Near a landing zone the player already explored the game keeps the old zone's frame and the ship can end up about
// 1.2 km from the target; on unexplored ground the zone centre is the target.
// The player's latitude / longitude (Stats::GeoWith) is a flat projection from the landing zone's centre, so a code
// made far out from the zone is a little off too: codes are 0.001 degree, real landings are good to about 1 km.
//
// The game's own navigation to the spot (static analysis 2026-12-04, Iced / Ghidra):
//   PlaceCustomMarker             ID 102749 (FUN_141A43220) (float pos[3], space form, u32* marker handle,
//                                 void** path data): the surface map's custom marker. Creates (or moves) the marker
//                                 reference at pos (local metres), parent = the cell ('I') or the worldspace's
//                                 persistent cell ('V', +0xD8), computes the path from the player and sends
//                                 CustomMarkerUpdate. The player keeps the handle at +0xE40 and the path at +0xE48
//                                 (saved with the game). The surface map calls it from its confirm callback ID 94971.
//   ClearCustomMarker             ID 102750 (player)
// The marker is the player's one custom marker: placing it replaces one the player put on the map.
//
// Planets in codes: Starfield.esm form IDs as they are; other plugins by file name hash + ID inside the file
// (TESDataHandler compiled file collection: full XX______, medium FDXX____, small FEXXX___).

#include "pch.h"
#include "landing.h"
#include "gallery.h"
#include "lang.h"
#include "os/events.h"
#include "sharecode.h"
#include "stats.h"
#include "ui.h"

#include <cmath>
#include <filesystem>
#include <format>
#include <mutex>
#include <numbers>

namespace
{
	constexpr REL::ID        kGetCurrentPlanet{ 118491 };
	constexpr REL::ID        kPlaceCustomMarker{ 102749 };
	constexpr REL::ID        kPlanetManager{ 945580 };  // +0x98 lon, +0xA0 lat (radians, zone centre), +0x100 radius km
	constexpr REL::ID        kStarMapLanding{ 97897 };
	constexpr std::ptrdiff_t kStarMapLandingCall = 0x1EB;
	constexpr std::uint8_t   kTypePNDT = 0xBA;
	constexpr double         kToDeg = 180.0 / std::numbers::pi;

	using SetLandingSite_t = std::uintptr_t (*)(void* a_manager, void* a_out, std::uint32_t a_planet, double* a_site);
	SetLandingSite_t g_original = nullptr;

	struct Armed
	{
		std::uint32_t planet = 0;  // runtime form ID
		double        lat = 0, lon = 0;
		std::string   code, name;
	};
	std::mutex  g_lock;  // the hook runs on whatever thread lands
	bool        g_armed = false;
	Armed       g_target;
	std::string g_landed;

	// navigation to the code's spot: the game's custom marker, put down once the player is outside on its planet
	struct Guide
	{
		bool          on = false;
		std::uint32_t planet = 0;
		double        lat = 0, lon = 0;
		double        zoneLat = NAN, zoneLon = NAN;  // the landing zone the marker was placed in (NAN: not placed)
	};
	Guide g_guide;  // g_lock

	std::string Coords(double a_lat, double a_lon)
	{
		Gallery::Geo g;
		g.gps = true;
		g.lat = a_lat;
		g.lon = a_lon;
		return Gallery::GpsText(g);
	}

	std::uintptr_t SetLandingSite_Hook(void* a_manager, void* a_out, std::uint32_t a_planet, double* a_site)
	{
		if (a_site) {
			std::lock_guard lk(g_lock);
			REX::INFO("landing: star map, planet {:08X}, picked lat {:.4f} lon {:.4f}{}", a_planet, a_site[1] * kToDeg,
				a_site[0] * kToDeg, g_armed ? std::format(", armed for {:08X}", g_target.planet) : std::string{});
			if (g_armed && a_planet == g_target.planet) {
				// the same longitude range as the game's own value (whichever it uses, [-pi, pi] or [0, 2pi])
				double lon = g_target.lon / kToDeg;
				while (lon - a_site[0] > std::numbers::pi) lon -= 2 * std::numbers::pi;
				while (a_site[0] - lon > std::numbers::pi) lon += 2 * std::numbers::pi;
				a_site[0] = lon;
				a_site[1] = g_target.lat / kToDeg;
				g_armed = false;
				g_landed = g_target.name + "  " + Coords(g_target.lat, g_target.lon);
				REX::INFO("landing: share code {} -> lat {:.4f} lon {:.4f}", g_target.code, g_target.lat, g_target.lon);
			}
		}
		return g_original(a_manager, a_out, a_planet, a_site);
	}

	struct File
	{
		const RE::TESFile* file;
		int                kind;  // 0 full, 1 medium, 2 small
	};

	std::vector<File> Files()
	{
		std::vector<File> v;
		auto*             dh = RE::TESDataHandler::GetSingleton();
		if (!dh) return v;
		auto& c = dh->compiledFileCollection;
		for (std::uint32_t i = 0; i < c.files.size(); ++i)
			if (c.files[i]) v.push_back({ c.files[i], 0 });
		for (std::uint32_t i = 0; i < c.mediumFiles.size(); ++i)
			if (c.mediumFiles[i]) v.push_back({ c.mediumFiles[i], 1 });
		for (std::uint32_t i = 0; i < c.smallFiles.size(); ++i)
			if (c.smallFiles[i]) v.push_back({ c.smallFiles[i], 2 });
		return v;
	}

	bool IsPlanet(std::uint32_t a_id)
	{
		const auto* form = a_id ? RE::TESForm::LookupByID(a_id) : nullptr;
		return form && *reinterpret_cast<const std::uint8_t*>(reinterpret_cast<std::uintptr_t>(form) + 0x2E) == kTypePNDT;
	}

	// a runtime planet form ID as a code's planet fields; false for a plugin that is not loaded (cannot happen)
	bool PlanetFields(std::uint32_t a_id, ShareCode::Place& a_p)
	{
		const std::uint32_t top = a_id >> 24;
		if (top == 0) {
			a_p.master = true;
			a_p.planet = a_id;
			return true;
		}
		const int     kind = top == 0xFE ? 2 : top == 0xFD ? 1 : 0;
		std::uint32_t index = 0;
		switch (kind) {
		case 2: index = (a_id >> 12) & 0xFFF, a_p.planet = a_id & 0xFFF; break;
		case 1: index = (a_id >> 16) & 0xFF, a_p.planet = a_id & 0xFFFF; break;
		default: index = top, a_p.planet = a_id & 0xFFFFFF; break;
		}
		for (const auto& f : Files()) {
			if (f.kind != kind) continue;
			const auto& fi = f.file->fileIndex;
			const std::uint32_t i = kind == 2 ? fi.smallIndex : kind == 1 ? fi.mediumIndex : fi.fullIndex;
			if (i != index) continue;
			a_p.master = false;
			a_p.plugin = ShareCode::PluginHash(f.file->fileName);
			return true;
		}
		return false;
	}

	// a code's planet as a runtime form ID (0: no such planet in this game)
	std::uint32_t PlanetId(const ShareCode::Place& a_p)
	{
		if (a_p.master) return IsPlanet(a_p.planet) ? a_p.planet : 0;
		for (const auto& f : Files()) {
			if (ShareCode::PluginHash(f.file->fileName) != a_p.plugin) continue;
			const auto&   fi = f.file->fileIndex;
			std::uint32_t id = 0;
			if (f.kind == 2) {
				if (a_p.planet >= 0x1000) continue;
				id = 0xFE000000u | (std::uint32_t(fi.smallIndex & 0xFFF) << 12) | a_p.planet;
			} else if (f.kind == 1) {
				if (a_p.planet >= 0x10000) continue;
				id = 0xFD000000u | (std::uint32_t(fi.mediumIndex) << 16) | a_p.planet;
			} else {
				id = (std::uint32_t(fi.fullIndex) << 24) | a_p.planet;
			}
			if (IsPlanet(id)) return id;
		}
		return 0;
	}

	struct Here
	{
		std::string code, planet, coords;
	};

	Here Current()
	{
		Here h;
		const auto geo = Stats::CurrentGeo();
		auto*      player = RE::PlayerCharacter::GetSingleton();
		if (!geo.gps || !player) return h;
		using fn_t = void* (*)(void*, std::uint32_t, void*);
		const auto* planet = static_cast<const RE::TESForm*>(reinterpret_cast<fn_t>(kGetCurrentPlanet.address())(nullptr, 0, player));
		if (!planet) return h;
		ShareCode::Place p;
		p.lat = geo.lat;
		p.lon = geo.lon;
		if (!PlanetFields(planet->GetFormID(), p)) return h;
		h.code = ShareCode::Encode(p);
		h.planet = geo.planet;
		h.coords = Gallery::GpsText(geo);
		return h;
	}

	Ui::StarMapState State()
	{
		Ui::StarMapState s;
		const auto       here = Current();
		s.code = here.code;
		s.planet = here.planet;
		s.coords = here.coords;
		std::lock_guard lk(g_lock);
		if (g_armed) {
			s.armedCode = g_target.code;
			s.armedPlanet = g_target.name;
			s.armedCoords = Coords(g_target.lat, g_target.lon);
		}
		s.landed = g_landed;
		return s;
	}

	// a typed code's planet: (runtime ID, name), or the reason it cannot be used (Chinese source text)
	const char* Resolve(const std::string& a_code, ShareCode::Place& a_p, std::uint32_t& a_id, std::string& a_name)
	{
		if (ShareCode::Decode(a_code, a_p) != ShareCode::Error::kNone) return "分享码有误，请检查是否输错";
		a_id = PlanetId(a_p);
		if (!a_id) return a_p.master ? "找不到这个星球" : "这个星球来自你没有安装的模组或 DLC";
		a_name = Stats::FormName(a_id);
		if (a_name.empty()) a_name = std::format("{:08X}", a_id);
		return nullptr;
	}
}

namespace Landing
{
	void Install()
	{
		const auto src = kStarMapLanding.address() + kStarMapLandingCall;
		const auto op = *reinterpret_cast<const std::uint8_t*>(src);
		if (op != 0xE8) {
			REX::ERROR("landing: expected a call at Starfield.exe+0x{:X}, found 0x{:02X}; share codes cannot land",
				kStarMapLanding.offset() + kStarMapLandingCall, op);
			return;
		}
		g_original = reinterpret_cast<SetLandingSite_t>(REL::GetTrampoline().write_call<5>(src, SetLandingSite_Hook));
		REX::INFO("landing: star map landing hooked at Starfield.exe+0x{:X}", kStarMapLanding.offset() + kStarMapLandingCall);
	}

	void Forget()
	{
		std::lock_guard lk(g_lock);
		if (g_armed) REX::INFO("landing: armed target dropped (save load / quit)");
		g_armed = false;
		g_landed.clear();
		g_guide = {};
	}

	void InstallProviders()
	{
		Ui::SetPlacesFile(std::filesystem::path("Data\\SFSE\\Plugins\\PhoneTest\\places.tsv").wstring());
		OS::Provide("starmap", [](const std::string&) {
			Ui::SetStarMap(State());
			return 1000;
		});
		OS::Handle("geo:check:", [](const std::string& a_cmd) {
			const auto       code = a_cmd.substr(10);
			ShareCode::Place p;
			std::uint32_t    id = 0;
			std::string      name;
			const char*      error = Resolve(code, p, id, name);
			REX::INFO("share code {}: {}", code, error ? "refused" : std::format("planet {:08X} '{}' lat {:.3f} lon {:.3f}", id, name, p.lat, p.lon));
			Ui::SetGeoLookup(code, error ? std::string{} : name, error ? error : "");
		});
		OS::Handle("geo:arm:", [](const std::string& a_cmd) {
			const auto       code = a_cmd.substr(8);
			ShareCode::Place p;
			std::uint32_t    id = 0;
			std::string      name;
			if (const char* error = Resolve(code, p, id, name)) {
				Ui::SetGeoLookup(code, {}, error);
				return;
			}
			if (!g_original) {
				Ui::SetGeoLookup(code, {}, "这个游戏版本不支持按坐标降落");
				return;
			}
			{
				std::lock_guard lk(g_lock);
				g_armed = true;
				g_guide = { true, id, p.lat, p.lon };
				g_target = { id, p.lat, p.lon, ShareCode::Group(ShareCode::Normalize(code)), name };
				g_landed.clear();
			}
			REX::INFO("landing: armed {} -> planet {:08X} '{}' lat {:.3f} lon {:.3f}", code, id, name, p.lat, p.lon);
			Stats::HudNotify(std::string(Tr("降落目标：")) + name);
			Ui::SetStarMap(State());
		});
		OS::Handle("geo:disarm", [](const std::string&) {
			{
				std::lock_guard lk(g_lock);
				g_armed = false;
				g_guide = {};
			}
			REX::INFO("landing: disarmed");
			Ui::SetStarMap(State());
		});
	}

	void Tick(const Gallery::Geo& a_here)
	{
		Guide g;
		{
			std::lock_guard lk(g_lock);
			g = g_guide;
		}
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!g.on || !a_here.gps || !player) return;
		using planet_t = void* (*)(void*, std::uint32_t, void*);
		const auto* planet = static_cast<const RE::TESForm*>(reinterpret_cast<planet_t>(kGetCurrentPlanet.address())(nullptr, 0, player));
		if (!planet || planet->GetFormID() != g.planet) return;
		const auto* pm = reinterpret_cast<const std::uint8_t*>(kPlanetManager.address());
		if (*reinterpret_cast<const std::uint32_t*>(pm + 0x80) != g.planet) return;
		const double lon0 = *reinterpret_cast<const double*>(pm + 0x98) * kToDeg, lat0 = *reinterpret_cast<const double*>(pm + 0xA0) * kToDeg;
		const double R = double(*reinterpret_cast<const float*>(pm + 0x100)) * 1000.0;
		if (!(R > 1000.0) || !std::isfinite(lat0) || !std::isfinite(lon0)) return;
		// the inverse of Stats::GeoWith: local metres from the zone centre, +X east, +Y north
		double dLon = g.lon - lon0;
		while (dLon > 180) dLon -= 360;
		while (dLon < -180) dLon += 360;
		const double y = (g.lat - lat0) / kToDeg * R;
		const double x = dLon / kToDeg * R * std::max(0.01, std::cos(lat0 / kToDeg));
		const auto*  pos = reinterpret_cast<const float*>(reinterpret_cast<std::uintptr_t>(player) + 0x8C);
		const double dist = std::hypot(x - pos[0], y - pos[1]);
		if (dist < 25.0) {
			REX::INFO("landing: reached the share code spot ({:.0f} m)", dist);
			{
				std::lock_guard lk(g_lock);
				g_guide.on = false;
			}
			Stats::HudNotify(Tr("已到达分享坐标"));
			return;
		}
		if (g.zoneLat == lat0 && g.zoneLon == lon0) return;  // placed in this zone already
		{
			std::lock_guard lk(g_lock);
			g_guide.zoneLat = lat0;
			g_guide.zoneLon = lon0;  // once per zone, also when it cannot be placed
		}
		if (std::fabs(x) > 20000.0 || std::fabs(y) > 20000.0) {
			REX::INFO("landing: share code spot {:.0f} km away; no marker", dist / 1000.0);
			return;
		}
		// the space: the worldspace of the player's exterior cell ('V'), else the cell itself ('I')
		const auto* cell = *reinterpret_cast<const std::uint8_t* const*>(reinterpret_cast<std::uintptr_t>(player) + 0xB0);
		if (!cell || cell[0x2E] != 'I' || (cell[0x48] & 1)) return;
		const void* space = cell;
		for (const std::ptrdiff_t off : { 0x118, 0x120, 0x110 }) {
			const auto* w = *reinterpret_cast<const std::uint8_t* const*>(cell + off);
			if (w && w[0x2E] == 'V') {
				space = w;
				break;
			}
		}
		float at[3] = { float(x), float(y), pos[2] };
		auto* base = reinterpret_cast<std::uint8_t*>(player);
		using place_t = void (*)(float*, const void*, std::uint32_t*, void**);
		reinterpret_cast<place_t>(kPlaceCustomMarker.address())(at, space, reinterpret_cast<std::uint32_t*>(base + 0xE40),
			reinterpret_cast<void**>(base + 0xE48));
		REX::INFO("landing: custom marker at {:.0f} {:.0f} (zone {:.4f} {:.4f}), {:.0f} m away, space {} type {:c}, handle {:08X}", x, y,
			lat0, lon0, dist, space, char(static_cast<const std::uint8_t*>(space)[0x2E]), *reinterpret_cast<std::uint32_t*>(base + 0xE40));
		Stats::HudNotify(Tr("已在地图和罗盘上标出分享坐标"));
	}
}
