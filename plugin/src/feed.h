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
		bool          robot = false;      // robots do not post; kept because an actor who is not loaded cannot be asked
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
	// kind "chat": tmpl = line of chatter.cpp, a = where the author was met
	// kind "reply": the player's answer to a chat post, not a post of its own: author = who was answered, tmpl = which
	// answer, a = the post's n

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
	// game time of the newest post of these kinds up to a_maxHours (-1)
	double            LastHours(const std::string& a_kindPrefix, double a_maxHours = 1e300);
	const Post*       FindPost(std::uint64_t a_n);                       // valid until the next Add
	const Post*       ReplyTo(std::uint64_t a_n, double a_maxHours);     // the player's answer to a post, if any
	std::vector<std::uint32_t> Used(const std::string& a_kind);          // templates of the posts of a kind, newest first
}
