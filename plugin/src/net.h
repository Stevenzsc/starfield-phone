#pragma once

#include "web.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// SolNet community pages that live on the phone itself: the forum ("@forum", "@board:<id>", "@thread:<id>"), the
// mailbox ("@mail", "@mail:<n>"), the search engine ("@search:<query>") and its trending list ("@trending").
// Forum threads and mails are written when game events happen (Stats::FeedEvent) and stored per character next to
// the bank ledger: forum.tsv and mail.tsv (appended), mailread.tsv (read mails). Entries written after the loaded
// save's game time are hidden, like Crewline posts. Game thread only. This file does not use CommonLibSF.
namespace Net
{
	void SetLog(void (*a_log)(const char*));
	void Open(const std::filesystem::path& a_dir);  // the character's folder (also creates the welcome mail)
	bool IsOpen();
	void Close();  // nothing is read or written until Open (per-save state replaced the folder)

	// when and where an event happened
	struct Ctx
	{
		double      hours = -1;  // game time (Stats GameHours)
		std::string date, place;
	};

	// a Crewline event (quest_new, quest_done, mission, level, arrive, buy, ssnn, ...) may start a forum thread or
	// send a mail; for "ssnn", a_a is the headline
	void OnEvent(const std::string& a_kind, const std::string& a_a, const std::string& a_b, const Ctx& a_ctx);
	// a mail of a kind (sell, bounty, ...) right away
	void SendMail(const std::string& a_kind, const std::string& a_a, const std::string& a_b, const Ctx& a_ctx);
	// a mail of this kind about a_a was sent before (in any timeline of this character)
	bool HasMail(const std::string& a_kind, const std::string& a_a);
	// once a game day: the newsletter and some spam
	void Daily(const Ctx& a_ctx);

	int UnreadMail(double a_maxHours);
	// the newest mail shown in the inbox (the welcome mail when there is no other): subject, sender, date
	struct MailHead
	{
		std::string subject, from, date;
		bool        read = false;
	};
	MailHead LatestMail(double a_maxHours);

	std::vector<Web::Block> Forum(double a_maxHours);                             // "@forum"
	std::vector<Web::Block> Board(const std::string& a_id, double a_maxHours);    // "@board:<id>"
	std::vector<Web::Block> Thread(const std::string& a_id, double a_maxHours);   // "@thread:<s3 | e12>"
	std::vector<Web::Block> Inbox(double a_maxHours);                             // "@mail"
	std::vector<Web::Block> Message(std::uint64_t a_n, double a_maxHours);        // "@mail:<n>", marks it read
	// "@maildel:<n>" asks, "@maildelok:<n>" deletes the mail for good (maildeleted.tsv)
	std::vector<Web::Block> DeleteMail(std::uint64_t a_n, bool a_confirmed);

	// search: SolNet pages and links, forum threads, mails and the game items passed in a_extra
	struct Item
	{
		std::string title, sub, target, text;  // text: more words that match (not shown)
	};
	std::vector<Web::Block> Search(const std::string& a_query, const std::vector<Item>& a_extra, double a_maxHours);
	// "@trending": a_headlines = SSNN link blocks (newest first), a_place = where the player is
	std::vector<Web::Block> Trending(const std::vector<Web::Block>& a_headlines, const std::string& a_place, double a_maxHours);

	// lower-case pinyin initials of the Chinese characters in a_utf8 (GB2312 level 1); other letters and digits are
	// kept, lower-cased; everything else is dropped. "星网商城" -> "xwsc"
	std::string Initials(const std::string& a_utf8);
	// a_query (any case) is found in a_text, or (a Latin query) in its pinyin initials
	bool Matches(const std::string& a_text, const std::string& a_query);
	// a loose match (the market's item search): the query's letters and digits in order, anywhere in the text, its
	// pinyin initials or its full pinyin ("gld" finds 格伦德尔); a Chinese query as a substring
	bool LooseMatches(const std::string& a_text, const std::string& a_query);
}
