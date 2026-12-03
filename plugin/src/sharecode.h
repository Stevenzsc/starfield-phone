#pragma once

#include <cstdint>
#include <string>
#include <string_view>

// Coordinate share codes for the Star Map app: a planet plus latitude / longitude as a short code players can post on a
// forum or in Discord and type on the phone's keyboard (A-Z, 0-9). No game code here (the planet lookup is in
// landing.cpp), so the codec is unit tested (test/sharecode_test.cpp).
//
// Format, version 1
//   Alphabet: 32 symbols "23456789ABCDEFGHJKLMNPQRSTUVWXYZ" (A-Z and 0-9 without 0 / O / 1 / I, which look alike);
//   5 bits a symbol, most significant bit first. Typed codes ignore case, spaces and '-'.
//   Bits:
//     kind      1   0 = a Starfield.esm planet, 1 = a planet from another plugin (DLC or mod)
//     kind 0:   planet   22  Starfield.esm form ID (all 1765 PNDT records of 1.16.244 are below 0x400000; the
//                            master file's IDs never change with the load order)
//     kind 1:   plugin   16  hash of the plugin's file name (PluginHash: FNV-1a 32 of the lower-case name, folded)
//               local    24  the planet's ID inside that plugin (full: low 24 bits, medium: 16, small: 12)
//     lat       18  round((latitude + 90) * 1000), 0..180000      (0.001 degree, ~100 m on an Earth-sized planet)
//     lon       19  round((longitude + 180) * 1000) mod 360000
//     check     10  Check() of the bits above: a wrong or swapped symbol is caught 1023 times in 1024
//   kind 0 = 70 bits = 14 symbols, grouped 5-5-4   ("2C7QH-9KMX4-RT8B")
//   kind 1 = 88 bits + 2 zero bits = 18 symbols, grouped 5-5-4-4
//   The length tells the kinds apart; later versions can use other lengths.
// Mod planets: the code names the plugin by its file name, not its load order slot, so it works for anyone who has
// the same plugin. Two loaded plugins with the same 16-bit hash are told apart by which one has a planet at that ID.
namespace ShareCode
{
	struct Place
	{
		bool          master = true;  // kind 0: planet = Starfield.esm form ID; kind 1: plugin hash + local ID
		std::uint16_t plugin = 0;
		std::uint32_t planet = 0;     // Starfield.esm form ID, or the ID inside the plugin
		double        lat = 0.0;      // degrees, -90..90
		double        lon = 0.0;      // degrees, -180..180
	};

	enum class Error
	{
		kNone,
		kLength,  // not 14 or 18 symbols
		kSymbol,  // a character outside the alphabet (0, O, 1, I, punctuation)
		kCheck,   // the check symbols do not match: a typo
		kRange,   // a field out of range (a planet ID too big to encode, latitude over 90)
	};

	inline constexpr std::uint32_t kMasterIdLimit = 1u << 22;
	inline constexpr std::uint32_t kLocalIdLimit = 1u << 24;

	std::uint16_t PluginHash(std::string_view a_fileName);  // "ShatteredSpace.esm" -> 16 bits, ignores case

	// grouped code ("2C7QH-9KMX4-RT8B"); empty when the place cannot be encoded (planet ID out of range, NaN)
	std::string Encode(const Place& a_place);
	Error       Decode(std::string_view a_code, Place& a_out);
	// the typed code without separators, upper case ("2c7qh 9kmx4-rt8b" -> "2C7QH9KMX4RT8B")
	std::string Normalize(std::string_view a_code);
	// a normalized code in groups ("2C7QH9KMX4RT8B" -> "2C7QH-9KMX4-RT8B")
	std::string Group(std::string_view a_symbols);
}
