#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// Crewline data of one character: the people the player knows (crew, companions, people they talked to) and every
// post, fixed when it is written (author, template, arguments), so the history never changes later; only the text is
// put together when shown, in the current language. Stored next to the bank ledger: people.tsv (rewritten on change),
// posts.tsv (appended, trimmed). Game thread only. This file does not use CommonLibSF.
namespace Feed
{
	struct Person
	{
		std::uint32_t id = 0;  // actor reference form ID
		std::string   name, where, date;  // where / when the player met them
		bool          crew = false;       // crew member or companion (else someone the player talked to)
	};

	struct Post
	{
		std::uint64_t n = 0;       // 1, 2, ...
		double        hours = -1;  // game time it was written
		std::string   date, place;  // game date and the player's place then
		std::string   kind;         // template pool (quest_done, daily2, ssnn, ...)
		std::uint32_t author = 0;   // the person's form ID
		std::string   authorName;   // their name when they wrote it
		std::uint32_t tmpl = 0;     // template index in the pool (taken modulo its size)
		std::string   a, b;         // arguments (quest, objective, place, item, level, person, SSNN scene)
	};

	void SetLog(void (*a_log)(const char*));
	void Open(const std::filesystem::path& a_dir);  // the character's folder
	bool IsOpen();
	void Close();  // nothing is read or written until Open (per-save state replaced the folder)

	// add or update a person; returns true if they are new
	bool                Meet(const Person& a_person);
	std::vector<Person> People();
	const Person*       FindPerson(std::uint32_t a_id);

	void              Add(Post a_post);  // n is assigned
	// newest first; a_author 0 = everybody; posts written after a_maxHours are left out (a later point of the game
	// than the save that is loaded)
	std::vector<Post> Recent(std::size_t a_count, std::uint32_t a_author, double a_maxHours);
	double            LastHours(const std::string& a_kindPrefix);  // game time of the newest post of these kinds (-1)
}
