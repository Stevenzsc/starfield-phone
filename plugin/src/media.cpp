// The system media sessions for the Music app (media.h), through C++/WinRT Windows.Media.Control
// (GlobalSystemMediaTransportControlsSessionManager, Windows 10 1809+).
//
// One worker thread owns every WinRT object. The sessions' change events (list, current session, media properties,
// playback info, timeline) only set dirty bits and wake it; it then reads what changed. The position between
// timeline reports is moved on from the report's own time, so nothing is polled. The cover is decoded once per track
// (stb_image, its implementation is in gallery.cpp) and shrunk to fit 256 x 256.

#include "media.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#undef GetCurrentTime

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#if __has_include(<stb_image.h>)
#	include <stb_image.h>
#else
#	include <stb/stb_image.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <mutex>
#include <thread>

#pragma comment(lib, "windowsapp.lib")

namespace
{
	using namespace winrt::Windows::Media::Control;
	using namespace winrt::Windows::Storage::Streams;
	using Manager = GlobalSystemMediaTransportControlsSessionManager;
	using Session = GlobalSystemMediaTransportControlsSession;
	using clock = std::chrono::steady_clock;

	enum Dirty : unsigned
	{
		kSessions = 1,
		kProps = 2,
		kPlayback = 4,
		kTimeline = 8,
	};

	enum class Cmd
	{
		kToggle,
		kNext,
		kPrev,
		kShuffleOn,
		kShuffleOff,
	};

	constexpr int kCoverMax = 256;

	std::mutex              g_lock;  // guards g_status, g_posAt, g_cmds, g_selected
	std::condition_variable g_wake;
	Media::Status           g_status;  // posMs = the position at g_posAt
	clock::time_point       g_posAt{};
	std::deque<Cmd>         g_cmds;
	std::string             g_selected;  // Select ("" = Windows' current session)
	std::atomic_bool        g_started{ false };
	std::atomic_bool        g_playing{ false };
	std::atomic_uint        g_dirty{ 0 };
	std::atomic_uint32_t    g_seq{ 1 };
	void (*g_log)(const char*) = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list args;
		va_start(args, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, args);
		va_end(args);
		g_log(buf);
	}

	// from the sessions' event threads: under the lock, so the wake cannot fall between the worker's check and its wait
	void Mark(unsigned a_bits)
	{
		{
			std::lock_guard lk(g_lock);
			g_dirty.fetch_or(a_bits);
		}
		g_wake.notify_one();
	}

	std::string Utf8(const winrt::hstring& a_s) { return winrt::to_string(a_s); }

	// a readable name for an app model ID: "Spotify.exe" -> "Spotify", "Microsoft.ZuneMusic_8wekyb3d8bbwe!Microsoft.ZuneMusic"
	// -> "Media Player"; Chinese names are source text for the app's Tr()
	std::string AppName(const std::string& a_id)
	{
		std::string name = a_id;
		if (const auto bang = name.find('!'); bang != std::string::npos) {  // a packaged app: its package name
			name.resize(bang);
			if (const auto us = name.find('_'); us != std::string::npos) name.resize(us);
			if (const auto dot = name.rfind('.'); dot != std::string::npos) name.erase(0, dot + 1);
		} else {
			if (const auto slash = name.find_last_of("\\/"); slash != std::string::npos) name.erase(0, slash + 1);
			if (name.size() > 4 && _stricmp(name.c_str() + name.size() - 4, ".exe") == 0) name.resize(name.size() - 4);
		}
		std::string lower = name;
		for (auto& ch : lower) ch = char(std::tolower(static_cast<unsigned char>(ch)));
		static const std::pair<const char*, const char*> kKnown[] = {
			{ "spotify", "Spotify" }, { "cloudmusic", "网易云音乐" }, { "qqmusic", "QQ音乐" }, { "kugou", "酷狗音乐" },
			{ "zunemusic", "Media Player" }, { "chrome", "Chrome" }, { "msedge", "Edge" }, { "firefox", "Firefox" },
			{ "applemusic", "Apple Music" }, { "foobar2000", "foobar2000" }, { "vlc", "VLC" }, { "aimp", "AIMP" },
		};
		for (const auto& [key, label] : kKnown) {
			if (lower.find(key) != std::string::npos) return label;
		}
		if (!name.empty()) name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
		return name;
	}

	struct Cover
	{
		std::shared_ptr<const std::vector<std::uint8_t>> px;
		int                                              w = 0, h = 0;
	};

	// the session's thumbnail, decoded and shrunk (box filter) to fit kCoverMax
	Cover DecodeCover(const IRandomAccessStreamReference& a_ref)
	{
		if (!a_ref) return {};
		const auto     stream = a_ref.OpenReadAsync().get();
		const auto     size = stream.Size();
		if (size == 0 || size > (16u << 20)) return {};
		DataReader reader(stream);
		reader.LoadAsync(std::uint32_t(size)).get();
		std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
		reader.ReadBytes(bytes);
		int   w = 0, h = 0, n = 0;
		auto* src = stbi_load_from_memory(bytes.data(), int(bytes.size()), &w, &h, &n, 4);
		if (!src) return {};
		const int k = std::max(1, (std::max(w, h) + kCoverMax - 1) / kCoverMax);  // whole-pixel box size
		const int ow = std::max(1, w / k), oh = std::max(1, h / k);
		auto      out = std::make_shared<std::vector<std::uint8_t>>(std::size_t(ow) * oh * 4);
		for (int y = 0; y < oh; ++y) {
			for (int x = 0; x < ow; ++x) {
				unsigned sum[4] = {};
				for (int dy = 0; dy < k; ++dy) {
					const auto* row = src + (std::size_t(y * k + dy) * w + std::size_t(x) * k) * 4;
					for (int dx = 0; dx < k * 4; ++dx) sum[dx & 3] += row[dx];
				}
				auto* d = &(*out)[(std::size_t(y) * ow + x) * 4];
				for (int i = 0; i < 4; ++i) d[i] = std::uint8_t(sum[i] / unsigned(k * k));
			}
		}
		stbi_image_free(src);
		return { std::move(out), ow, oh };
	}

	int Ms(winrt::Windows::Foundation::TimeSpan a_t) { return int(std::chrono::duration_cast<std::chrono::milliseconds>(a_t).count()); }

	void Worker()
	{
		try {
			winrt::init_apartment(winrt::apartment_type::multi_threaded);
		} catch (...) {
			// already initialised on this thread: fine
		}
		Manager manager{ nullptr };
		try {
			manager = Manager::RequestAsync().get();
		} catch (const winrt::hresult_error& e) {
			std::lock_guard lk(g_lock);
			g_status.error = Utf8(e.message());
			Log("media: system media sessions unavailable: %s", g_status.error.c_str());
			++g_seq;
			return;
		}
		{
			std::lock_guard lk(g_lock);
			g_status.available = true;
		}
		Log("media: watching the system media sessions");
		const auto onList = manager.SessionsChanged(winrt::auto_revoke, [](auto&&, auto&&) { Mark(kSessions); });
		const auto onCurrent = manager.CurrentSessionChanged(winrt::auto_revoke, [](auto&&, auto&&) { Mark(kSessions); });
		Session                                    cur{ nullptr };
		Session::MediaPropertiesChanged_revoker    onProps;
		Session::PlaybackInfoChanged_revoker       onPlayback;
		Session::TimelinePropertiesChanged_revoker onTimeline;
		Mark(kSessions);  // the first read
		for (;;) {
			std::deque<Cmd> cmds;
			unsigned        dirty = 0;
			std::string     selected;
			{
				std::unique_lock lk(g_lock);
				g_wake.wait(lk, [] { return g_dirty.load() != 0 || !g_cmds.empty(); });
				cmds.swap(g_cmds);
				dirty = g_dirty.exchange(0);
				selected = g_selected;
			}
			try {
				if (dirty & kSessions) {
					std::vector<Media::Session> list;
					Session                     pick{ nullptr };
					for (const auto& s : manager.GetSessions()) {
						auto id = Utf8(s.SourceAppUserModelId());
						if (!selected.empty() && id == selected) pick = s;
						list.push_back({ id, AppName(id) });
					}
					if (!pick) pick = manager.GetCurrentSession();
					if (pick != cur) {  // another session: its own events, everything read again
						onProps = {};
						onPlayback = {};
						onTimeline = {};
						cur = pick;
						if (cur) {
							onProps = cur.MediaPropertiesChanged(winrt::auto_revoke, [](auto&&, auto&&) { Mark(kProps); });
							onPlayback = cur.PlaybackInfoChanged(winrt::auto_revoke, [](auto&&, auto&&) { Mark(kPlayback); });
							onTimeline = cur.TimelinePropertiesChanged(winrt::auto_revoke, [](auto&&, auto&&) { Mark(kTimeline); });
						}
						dirty |= kProps | kPlayback | kTimeline;
					}
					std::lock_guard lk(g_lock);
					g_status.sessions = std::move(list);
					g_status.id = cur ? Utf8(cur.SourceAppUserModelId()) : std::string{};
					g_status.app = cur ? AppName(g_status.id) : std::string{};
					if (!cur) {
						const bool available = g_status.available;
						auto       sessions = std::move(g_status.sessions);
						g_status = {};
						g_status.started = g_status.available = available;
						g_status.sessions = std::move(sessions);
						g_playing = false;
					}
				}
				if (cur) {
					for (const auto c : cmds) {
						switch (c) {
						case Cmd::kToggle: cur.TryTogglePlayPauseAsync().get(); break;
						case Cmd::kNext: cur.TrySkipNextAsync().get(); break;
						case Cmd::kPrev: cur.TrySkipPreviousAsync().get(); break;
						case Cmd::kShuffleOn: cur.TryChangeShuffleActiveAsync(true).get(); break;
						case Cmd::kShuffleOff: cur.TryChangeShuffleActiveAsync(false).get(); break;
						}
					}
					if (!cmds.empty()) dirty |= kPlayback | kTimeline;  // the session's own events follow; answer now
					if (dirty & kProps) {
						const auto props = cur.TryGetMediaPropertiesAsync().get();
						Cover      cover;
						try {
							cover = DecodeCover(props.Thumbnail());
						} catch (const winrt::hresult_error& e) {
							Log("media: cover not read: %s", Utf8(e.message()).c_str());
						}
						std::lock_guard lk(g_lock);
						g_status.title = Utf8(props.Title());
						g_status.artist = Utf8(props.Artist());
						g_status.album = Utf8(props.AlbumTitle());
						g_status.cover = std::move(cover.px);
						g_status.coverW = cover.w;
						g_status.coverH = cover.h;
					}
					if (dirty & kPlayback) {
						const auto info = cur.GetPlaybackInfo();
						const auto controls = info.Controls();
						const auto shuffle = info.IsShuffleActive();
						std::lock_guard lk(g_lock);
						g_status.playing = info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
						g_status.canToggle = controls.IsPlayPauseToggleEnabled();
						g_status.canNext = controls.IsNextEnabled();
						g_status.canPrev = controls.IsPreviousEnabled();
						g_status.canShuffle = controls.IsShuffleEnabled();
						g_status.shuffle = shuffle && shuffle.Value();
						g_playing = g_status.playing;
					}
					if (dirty & (kTimeline | kPlayback)) {
						const auto t = cur.GetTimelineProperties();
						// the report's age: the position moves on from it while playing
						auto age = winrt::clock::now() - t.LastUpdatedTime();
						if (age < decltype(age)::zero() || age > std::chrono::hours(12)) age = decltype(age)::zero();
						std::lock_guard lk(g_lock);
						g_status.posMs = Ms(t.Position());
						g_status.lenMs = std::max(0, Ms(t.EndTime() - t.StartTime()));
						g_posAt = clock::now() - std::chrono::duration_cast<clock::duration>(age);
					}
				}
			} catch (const winrt::hresult_error& e) {
				Log("media: %s", Utf8(e.message()).c_str());  // the session went away meanwhile: its events follow
			} catch (...) {
				Log("media: unexpected error");
			}
			++g_seq;
		}
	}

	void Post(Cmd a_cmd)
	{
		{
			std::lock_guard lk(g_lock);
			if (g_cmds.size() < 16) g_cmds.push_back(a_cmd);
		}
		g_wake.notify_one();
	}
}

namespace Media
{
	void Start()
	{
		if (g_started.exchange(true)) return;
		{
			std::lock_guard lk(g_lock);
			g_status.started = true;
		}
		std::thread(Worker).detach();
	}

	Status Get()
	{
		std::lock_guard lk(g_lock);
		Status s = g_status;
		if (s.playing) {
			const auto moved = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - g_posAt).count();
			s.posMs = int(std::min<long long>(s.posMs + moved, s.lenMs > 0 ? s.lenMs : s.posMs + moved));
		}
		return s;
	}

	unsigned Seq()
	{
		const unsigned base = g_seq.load();
		if (!g_playing.load()) return base;
		const auto halfSeconds = std::chrono::duration_cast<std::chrono::milliseconds>(clock::now().time_since_epoch()).count() / 500;
		return base + unsigned(halfSeconds);
	}

	void Toggle() { Post(Cmd::kToggle); }
	void Next() { Post(Cmd::kNext); }
	void Prev() { Post(Cmd::kPrev); }
	void SetShuffle(bool a_on) { Post(a_on ? Cmd::kShuffleOn : Cmd::kShuffleOff); }

	void Select(const std::string& a_id)
	{
		{
			std::lock_guard lk(g_lock);
			g_selected = a_id;
		}
		Mark(kSessions);  // separate lock: Mark takes g_lock itself
	}

	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }
}
