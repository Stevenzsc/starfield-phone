#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The Music app's "system media" source: the media sessions Windows shows in its volume flyout (SMTC: Spotify, the
// Media Player, NetEase Cloud Music, YouTube Music in a browser, ...), read and controlled through
// Windows.Media.Control. Title, artist, album, cover and position come from the session; play / pause, next,
// previous and shuffle are sent to it. No sign-in: it is the same control the keyboard's media keys use.
// Everything runs on one worker thread started by Start(), woken by the sessions' own change events (no polling).
// Thread-safe; nothing here blocks the caller. This file does not use CommonLibSF.
namespace Media
{
	struct Session
	{
		std::string id;   // the app's model ID (AUMID, e.g. "Spotify.exe")
		std::string app;  // a readable name for it ("Spotify")
	};

	struct Status
	{
		bool                 started = false;    // Start was called
		bool                 available = false;  // Windows answered (false: too old, or the API failed: see error)
		std::string          error;
		std::vector<Session> sessions;
		std::string          id, app;  // the session shown ("" none): the one picked with Select, else Windows' current
		std::string          title, artist, album;
		bool                 playing = false;
		int                  posMs = 0, lenMs = 0;  // position now (moved on from the session's last report while playing)
		bool                 canToggle = false, canNext = false, canPrev = false, canShuffle = false;
		bool                 shuffle = false;
		// the cover, RGBA8 at most 256 x 256 (null: none); shared, so copying a Status is cheap
		std::shared_ptr<const std::vector<std::uint8_t>> cover;
		int                                              coverW = 0, coverH = 0;
	};

	void     Start();  // first call starts the worker; later calls do nothing
	Status   Get();
	unsigned Seq();  // bumped on every change, and twice a second while playing (progress)

	void Toggle();  // play / pause
	void Next();
	void Prev();
	void SetShuffle(bool a_on);
	void Select(const std::string& a_id);  // show and control this session ("" = follow Windows' current one)

	void SetLog(void (*a_log)(const char*));
}
