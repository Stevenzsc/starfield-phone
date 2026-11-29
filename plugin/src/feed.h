#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Crewline data of one character: the people the player knows (crew, companions, people they talked to) and a log of
// events the posts are written about (quest progress, level-ups, places reached, purchases, photos, missions, SSNN
// stories). Stored next to the bank ledger: people.tsv (rewritten on change), events.tsv (appended, trimmed).
// Game thread only. This file does not use CommonLibSF.
namespace Feed
{
	struct Person
	{
		std::uint32_t id = 0;  // actor reference form ID
		std::string   name, where, date;  // where / when the player met them
		bool          crew = false;       // crew member or companion (else someone the player talked to)
	};

	struct Event
	{
		std::uint64_t n = 0;     // 1, 2, ... (stable: posts are picked from it)
		double        hours = -1;  // game time
		std::string   date, place, kind, a, b;
	};

	void SetLog(void (*a_log)(const char*));
	void Open(const std::filesystem::path& a_dir);  // the character's folder
	bool IsOpen();

	// add or update a person; returns true if they are new
	bool                Meet(const Person& a_person);
	std::vector<Person> People();
	const Person*       FindPerson(std::uint32_t a_id);

	void               Add(const std::string& a_kind, const std::string& a_a, const std::string& a_b, double a_hours,
		              const std::string& a_date, const std::string& a_place);
	std::vector<Event> Recent(std::size_t a_count);  // newest first
}
