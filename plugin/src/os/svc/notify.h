#pragma once

#include <chrono>
#include <string>
#include <vector>

// Notification service: the phone's messages (Messages app), the unread count (status bar, tile badge) and the
// banner the window manager slides in. Stored per character (SetFile: the newest 100 in a TSV file). OS lock held for
// every call.
// This file does not use CommonLibSF.
namespace Svc::Notify
{
	struct Message
	{
		std::string title, text, stamp;  // stamp: game date and time when it arrived
	};

	// a new message (stamped with the game time), newest first; shows the banner; unread unless someone is reading
	void Push(std::string a_title, std::string a_text);
	// only the banner, not kept as a message (StarSpot's arrival note)
	void Flash(std::string a_title, std::string a_text);

	const std::vector<Message>& Messages();  // newest first
	unsigned                    Seq();       // changes with every new message (a reader jumps back to the top)
	int                         Unread();
	void                        SetReading(bool a_reading);  // the Messages page is open: new ones arrive read
	void                        MarkRead();
	void                        Clear();  // delete all

	void SetFile(const std::string& a_file);  // the character's message file (UTF-8 path); loads it

	struct Banner
	{
		std::string                           title, text;
		std::chrono::steady_clock::time_point until{};  // shown until then (4 s after it arrived)
	};
	const Banner& LastBanner();
	inline constexpr std::chrono::seconds kBannerTime{ 4 };
}
