#pragma once

// Courier ships. Nothing is faster than light but a grav jump, so somebody in another star system cannot be phoned:
// the call sends a courier with the player's position instead, and half a game hour later it is back with theirs. Then
// the player can fly there and call.
//
// Kept in the character folder (courier.tsv), so it follows the save (savestate.h). For the game thread. This file does
// not use CommonLibSF.

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Courier
{
	inline constexpr double kHours = 0.5;  // there and back

	void Open(const std::filesystem::path& a_characterDir);
	void Close();
	bool IsOpen();

	// a_who: "dial:<key>" or "crew:<form ID>"
	bool Send(const std::string& a_who, double a_hours);  // false: one is on its way already
	bool OnWay(const std::string& a_who);
	// the position that was brought back is still true (a_place: any ID of the place they are at now)
	bool Knows(const std::string& a_who, std::uint32_t a_place);

	std::vector<std::string> Back(double a_hours);  // the ones that are back now; each is given once
	void                     Learned(const std::string& a_who, std::uint32_t a_place);
}
