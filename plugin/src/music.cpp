// Music app playback on a worker thread. Media Foundation's media engine plays the file (Windows' own decoders:
// mp3, m4a/aac, flac, wma, wav); a file it cannot open is tried with MCI ("mpegvideo" = DirectShow) instead.

#include "music.h"
#include "lang.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <knownfolders.h>
#include <mfapi.h>
#include <mfmediaengine.h>
#include <mmsystem.h>
#include <oleauto.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <mutex>
#include <random>
#include <thread>

#undef GetCurrentTime  // winbase.h macro; IMFMediaEngine has a method of that name

#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfuuid.lib")

namespace
{
	enum class Cmd
	{
		kRescan,
		kToggle,
		kNext,
		kPrev,
		kVolume,
		kPlay,  // g_playIndex
	};

	std::mutex                g_lock;  // guards everything below
	std::condition_variable   g_wake;
	std::deque<Cmd>           g_queue;
	Music::Status             g_status;
	std::vector<std::wstring> g_files;  // same order as g_status.titles
	bool                      g_started = false;
	bool                      g_scanned = false;
	int                       g_playIndex = 0;  // track for Cmd::kPlay (the last Play call wins)
	std::mt19937              g_rng{ std::random_device{}() };
	std::atomic_uint32_t      g_seq{ 1 };
	std::atomic<float>        g_duckTarget{ 1.0f };  // SetDuck
	float                     g_duck = 1.0f;         // level applied now (worker thread only)
	void (*g_log)(const char*) = nullptr;

	constexpr const wchar_t* kAlias = L"phonemusic";

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[768];
		va_list args;
		va_start(args, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, args);
		va_end(args);
		g_log(buf);
	}

	std::string Utf8(const std::wstring& a_w)
	{
		if (a_w.empty()) return {};
		const int   n = WideCharToMultiByte(CP_UTF8, 0, a_w.c_str(), int(a_w.size()), nullptr, 0, nullptr, nullptr);
		std::string s(std::size_t(std::max(0, n)), '\0');
		WideCharToMultiByte(CP_UTF8, 0, a_w.c_str(), int(a_w.size()), s.data(), n, nullptr, nullptr);
		return s;
	}

	std::wstring Folder()
	{
		PWSTR docs = nullptr;
		if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) {
			return {};
		}
		std::wstring dir = std::wstring(docs) + L"\\My Games\\Starfield\\PhoneMusic";
		CoTaskMemFree(docs);
		std::error_code ec;
		std::filesystem::create_directories(dir, ec);
		return dir;
	}

	// ---- MCI ----

	// MCI command; returns the reply text, or "" on error (a_ok = false, a_err = MCI's message)
	std::wstring Mci(const std::wstring& a_cmd, bool* a_ok = nullptr, std::string* a_err = nullptr)
	{
		wchar_t    reply[256] = {};
		const auto err = mciSendStringW(a_cmd.c_str(), reply, 256, nullptr);
		if (a_ok) *a_ok = err == 0;
		if (err != 0 && a_err) {
			wchar_t text[256] = {};
			mciGetErrorStringW(err, text, 256);
			*a_err = "MCI " + std::to_string(err) + " " + Utf8(text);
		}
		return err == 0 ? reply : L"";
	}

	int MciInt(const std::wstring& a_cmd)
	{
		const auto r = Mci(a_cmd);
		return r.empty() ? 0 : _wtoi(r.c_str());
	}

	// ---- Media Foundation media engine (worker thread only) ----

	std::atomic<DWORD>   g_mfEvent{ 0 };    // last load event: LOADEDMETADATA / CANPLAY / ERROR
	std::atomic<HRESULT> g_mfHr{ S_OK };    // with ERROR
	std::atomic<DWORD>   g_mfCode{ 0 };     // MF_MEDIA_ENGINE_ERR with ERROR

	class Notify final : public IMFMediaEngineNotify
	{
	public:
		STDMETHODIMP QueryInterface(REFIID a_iid, void** a_out) override
		{
			if (!a_out) return E_POINTER;
			if (a_iid == __uuidof(IUnknown) || a_iid == __uuidof(IMFMediaEngineNotify)) {
				*a_out = static_cast<IMFMediaEngineNotify*>(this);
				AddRef();
				return S_OK;
			}
			*a_out = nullptr;
			return E_NOINTERFACE;
		}
		STDMETHODIMP_(ULONG) AddRef() override { return ++_refs; }
		STDMETHODIMP_(ULONG) Release() override
		{
			const ULONG n = --_refs;
			if (!n) delete this;
			return n;
		}
		STDMETHODIMP EventNotify(DWORD a_event, DWORD_PTR a_param1, DWORD a_param2) override
		{
			switch (a_event) {
			case MF_MEDIA_ENGINE_EVENT_ERROR:
				g_mfCode = DWORD(a_param1);
				g_mfHr = HRESULT(a_param2);
				g_mfEvent = a_event;
				break;
			case MF_MEDIA_ENGINE_EVENT_LOADEDMETADATA:
			case MF_MEDIA_ENGINE_EVENT_CANPLAY:
				if (g_mfEvent != MF_MEDIA_ENGINE_EVENT_ERROR) g_mfEvent = a_event;
				break;
			default:
				break;
			}
			return S_OK;
		}

	private:
		std::atomic<ULONG> _refs{ 1 };
	};

	IMFMediaEngine* g_engine = nullptr;
	bool            g_mfTried = false;

	IMFMediaEngine* Engine()
	{
		if (g_mfTried) return g_engine;
		g_mfTried = true;
		HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
			Log("music: CoInitializeEx failed %08X", unsigned(hr));
		}
		hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
		if (FAILED(hr)) {
			Log("music: MFStartup failed %08X (no Media Foundation, e.g. a Windows N edition without the Media Feature Pack); using MCI", unsigned(hr));
			return nullptr;
		}
		IMFMediaEngineClassFactory* factory = nullptr;
		hr = CoCreateInstance(CLSID_MFMediaEngineClassFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
		if (FAILED(hr) || !factory) {
			Log("music: no media engine class factory (%08X); using MCI", unsigned(hr));
			return nullptr;
		}
		IMFAttributes* attr = nullptr;
		hr = MFCreateAttributes(&attr, 1);
		auto* notify = new Notify();
		if (SUCCEEDED(hr)) hr = attr->SetUnknown(MF_MEDIA_ENGINE_CALLBACK, notify);
		if (SUCCEEDED(hr)) hr = factory->CreateInstance(MF_MEDIA_ENGINE_AUDIOONLY, attr, &g_engine);
		notify->Release();
		if (attr) attr->Release();
		factory->Release();
		if (FAILED(hr) || !g_engine) {
			Log("music: media engine not created (%08X); using MCI", unsigned(hr));
			g_engine = nullptr;
			return nullptr;
		}
		Log("music: Media Foundation media engine ready");
		return g_engine;
	}

	// file URL for the engine: file:///C:/dir/song%20name.mp3 (non-ASCII stays as is)
	std::wstring FileUrl(const std::wstring& a_path)
	{
		std::wstring url = L"file:///";
		for (const wchar_t ch : a_path) {
			if (ch == L'\\') url += L'/';
			else if (ch == L'%' || ch == L' ' || ch == L'#' || ch == L'?') {
				wchar_t hex[4];
				swprintf(hex, 4, L"%%%02X", unsigned(ch));
				url += hex;
			} else url += ch;
		}
		return url;
	}

	// open a_path in the engine and wait for it to load (at most 5 s); a_err gets the reason on failure
	bool MfOpen(const std::wstring& a_path, std::string& a_err)
	{
		auto* e = Engine();
		if (!e) {
			a_err = "no Media Foundation";
			return false;
		}
		g_mfEvent = 0;
		g_mfHr = S_OK;
		g_mfCode = 0;
		BSTR url = SysAllocString(FileUrl(a_path).c_str());
		HRESULT hr = e->SetSource(url);
		SysFreeString(url);
		if (FAILED(hr)) {
			char buf[64];
			std::snprintf(buf, sizeof(buf), "SetSource %08X", unsigned(hr));
			a_err = buf;
			return false;
		}
		const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (g_mfEvent == 0 && std::chrono::steady_clock::now() < until) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		if (g_mfEvent == MF_MEDIA_ENGINE_EVENT_ERROR || g_mfEvent == 0) {
			char buf[96];
			if (g_mfEvent == 0) std::snprintf(buf, sizeof(buf), "load timed out");
			else std::snprintf(buf, sizeof(buf), "media error %u, %08X", unsigned(g_mfCode.load()), unsigned(g_mfHr.load()));
			a_err = buf;
			return false;
		}
		return true;
	}

	// ---- the open track (worker thread only) ----

	enum class Backend
	{
		kNone,
		kMf,
		kMci,
	};
	Backend g_open = Backend::kNone;

	void Close()
	{
		if (g_open == Backend::kMf) {
			if (g_engine) g_engine->Pause();
		} else if (g_open == Backend::kMci) {
			Mci(std::wstring(L"close ") + kAlias);
		}
		g_open = Backend::kNone;
	}

	void ApplyVolume(int a_percent)
	{
		const double level = std::clamp(a_percent, 0, 100) / 100.0 * std::clamp(g_duck, 0.0f, 1.0f);
		if (g_open == Backend::kMf) {
			if (g_engine) g_engine->SetVolume(level);
		} else if (g_open == Backend::kMci) {
			// MCI volume 0..1000; the duck level scales the user's volume
			Mci(std::wstring(L"setaudio ") + kAlias + L" volume to " + std::to_wstring(int(level * 1000.0 + 0.5)));
		}
	}

	bool Play(std::string* a_err = nullptr)
	{
		if (g_open == Backend::kMf) {
			const HRESULT hr = g_engine ? g_engine->Play() : E_POINTER;
			if (FAILED(hr) && a_err) {
				char buf[48];
				std::snprintf(buf, sizeof(buf), "Play %08X", unsigned(hr));
				*a_err = buf;
			}
			return SUCCEEDED(hr);
		}
		if (g_open == Backend::kMci) {
			bool ok = false;
			Mci(std::wstring(L"play ") + kAlias, &ok, a_err);
			return ok;
		}
		return false;
	}

	void Pause()
	{
		if (g_open == Backend::kMf) {
			if (g_engine) g_engine->Pause();
		} else if (g_open == Backend::kMci) {
			Mci(std::wstring(L"pause ") + kAlias);
		}
	}

	void Resume()
	{
		if (g_open == Backend::kMci) {
			Mci(std::wstring(L"resume ") + kAlias);
		} else {
			Play();
		}
	}

	int PositionMs()
	{
		if (g_open == Backend::kMf) return g_engine ? int(g_engine->GetCurrentTime() * 1000.0) : 0;
		if (g_open == Backend::kMci) return MciInt(std::wstring(L"status ") + kAlias + L" position");
		return 0;
	}

	int LengthMs()
	{
		if (g_open == Backend::kMf) {
			const double d = g_engine ? g_engine->GetDuration() : 0.0;
			return std::isfinite(d) && d > 0 ? int(d * 1000.0) : 0;
		}
		if (g_open == Backend::kMci) return MciInt(std::wstring(L"status ") + kAlias + L" length");
		return 0;
	}

	bool Ended(int a_pos, int a_len)
	{
		if (g_open == Backend::kMf) return g_engine && g_engine->IsEnded();
		if (g_open == Backend::kMci) return Mci(std::wstring(L"status ") + kAlias + L" mode") == L"stopped" && (a_len <= 0 || a_pos >= a_len - 500);
		return false;
	}

	void SeekStart()
	{
		if (g_open == Backend::kMf) {
			if (g_engine) g_engine->SetCurrentTime(0.0);
		} else if (g_open == Backend::kMci) {
			Mci(std::wstring(L"seek ") + kAlias + L" to start");
		}
	}

	// open a_path: Media Foundation first, then MCI; a_err gets both reasons on failure
	bool Open(const std::wstring& a_path, std::string& a_err)
	{
		std::string mfErr, mciErr;
		if (MfOpen(a_path, mfErr)) {
			g_open = Backend::kMf;
			return true;
		}
		bool ok = false;
		Mci(L"open \"" + a_path + L"\" type mpegvideo alias " + kAlias, &ok, &mciErr);
		if (ok) {
			g_open = Backend::kMci;
			Mci(std::wstring(L"set ") + kAlias + L" time format milliseconds");
			Log("music: Media Foundation could not open %s (%s); MCI could", Utf8(a_path).c_str(), mfErr.c_str());
			return true;
		}
		a_err = "MF: " + mfErr + "; " + mciErr;
		return false;
	}

	// g_lock held: the play order for the current files; shuffled, it starts with the current track so the one playing
	// is not heard again soon
	void RebuildOrder()
	{
		const int n = int(g_files.size());
		auto&     order = g_status.order;
		order.resize(std::size_t(n));
		for (int i = 0; i < n; ++i) order[std::size_t(i)] = i;
		if (!g_status.shuffle || n < 2) return;
		std::shuffle(order.begin(), order.end(), g_rng);
		if (const int cur = g_status.index; cur >= 0 && cur < n) {
			std::iter_swap(order.begin(), std::find(order.begin(), order.end(), cur));
		}
	}

	// g_lock held: the track a_dir steps from a_index in the play order (wraps; a shuffled order is dealt again when it
	// runs out, without repeating the last track first)
	int StepLocked(int a_index, int a_dir)
	{
		const auto& order = g_status.order;
		const int   n = int(order.size());
		if (!n) return -1;
		const auto it = std::find(order.begin(), order.end(), a_index);
		if (it == order.end()) return order[a_dir >= 0 ? 0 : std::size_t(n - 1)];
		const int pos = int(it - order.begin()) + (a_dir >= 0 ? 1 : -1);
		if (pos >= 0 && pos < n) return order[std::size_t(pos)];
		if (g_status.shuffle && a_dir >= 0 && n > 1) {  // a new round
			RebuildOrder();
			if (g_status.order.front() == a_index) std::iter_swap(g_status.order.begin(), g_status.order.begin() + 1);
			return g_status.order.front();
		}
		return order[std::size_t((pos + n) % n)];
	}

	int Step(int a_index, int a_dir)
	{
		std::lock_guard lk(g_lock);
		return StepLocked(a_index, a_dir);
	}

	// open and play track a_index; a file that cannot be played is skipped in a_dir (play order), at most one round
	void PlayTrack(int a_index, int a_dir = 1)
	{
		Close();
		std::vector<std::wstring> files;
		int                       volume = 60;
		{
			std::lock_guard lk(g_lock);
			files = g_files;
			volume = g_status.volume;
		}
		const int n = int(files.size());
		if (!n) {
			std::lock_guard lk(g_lock);
			g_status.index = -1;
			g_status.playing = false;
			return;
		}
		std::string error;
		int         i = std::clamp(a_index, 0, n - 1);
		for (int tries = 0; tries < n; ++tries, i = Step(i, a_dir)) {
			const auto  name = Utf8(std::filesystem::path(files[i]).filename().wstring());
			std::string why;
			if (!Open(files[i], why)) {
				Log("music: cannot open %s: %s", Utf8(files[i]).c_str(), why.c_str());
				error = Tr("无法播放 ") + name;
				continue;
			}
			ApplyVolume(volume);
			if (!Play(&why)) {
				Log("music: cannot play %s: %s", Utf8(files[i]).c_str(), why.c_str());
				error = Tr("无法播放 ") + name;
				Close();
				continue;
			}
			const int len = LengthMs();
			Log("music: playing %s (%s, %d ms, volume %d%%)", Utf8(files[i]).c_str(), g_open == Backend::kMf ? "Media Foundation" : "MCI", len, volume);
			std::lock_guard lk(g_lock);
			g_status.index = i;
			g_status.playing = true;
			g_status.posMs = 0;
			g_status.lenMs = len;
			g_status.error = error;
			return;
		}
		std::lock_guard lk(g_lock);
		g_status.index = -1;
		g_status.playing = false;
		g_status.error = error;
	}

	void Scan()
	{
		const auto                dir = Folder();
		std::vector<std::wstring> files;
		std::error_code           ec;
		for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
			if (!e.is_regular_file(ec)) continue;
			auto ext = e.path().extension().wstring();
			for (auto& ch : ext) ch = wchar_t(std::towlower(ch));
			if (ext == L".mp3" || ext == L".wav" || ext == L".wma" || ext == L".m4a" || ext == L".aac" || ext == L".flac") {
				files.push_back(e.path().wstring());
			}
		}
		std::sort(files.begin(), files.end());
		Log("music: %d tracks in %s", int(files.size()), Utf8(dir).c_str());
		std::lock_guard lk(g_lock);
		// keep the current track's index if it is still there
		const std::wstring current = g_status.index >= 0 && g_status.index < int(g_files.size()) ? g_files[g_status.index] : L"";
		g_files = std::move(files);
		g_status.titles.clear();
		g_status.index = -1;
		for (int i = 0; i < int(g_files.size()); ++i) {
			g_status.titles.push_back(Utf8(std::filesystem::path(g_files[i]).stem().wstring()));
			if (g_files[i] == current) g_status.index = i;
		}
		g_status.folder = Utf8(dir);
		RebuildOrder();
		g_scanned = true;
	}

	void Worker()
	{
		auto nextPoll = std::chrono::steady_clock::now();
		for (;;) {
			Cmd  cmd{};
			bool has = false;
			{
				std::unique_lock lk(g_lock);
				// wake often while a duck fade runs
				const bool fading = g_open != Backend::kNone && std::abs(g_duck - g_duckTarget.load()) > 0.001f;
				g_wake.wait_for(lk, std::chrono::milliseconds(fading ? 40 : 250), [] { return !g_queue.empty(); });
				if (!g_queue.empty()) {
					cmd = g_queue.front();
					g_queue.pop_front();
					has = true;
				}
			}
			if (has) {
				int index = -1, volume = 60;
				bool playing = false;
				{
					std::lock_guard lk(g_lock);
					index = g_status.index;
					volume = g_status.volume;
					playing = g_status.playing;
				}
				switch (cmd) {
				case Cmd::kRescan:
					Scan();
					if (index >= 0 && Music::Get().index < 0) Close();  // the playing file is gone
					break;
				case Cmd::kToggle:
					if (g_open == Backend::kNone) {
						if (!g_scanned) Scan();
						PlayTrack(std::max(0, index));
					} else {
						if (playing) Pause();
						else Resume();
						std::lock_guard lk(g_lock);
						g_status.playing = !playing;
					}
					break;
				case Cmd::kNext:
					if (!g_scanned) Scan();
					PlayTrack(Step(index, 1));
					break;
				case Cmd::kPrev:
					if (!g_scanned) Scan();
					if (g_open != Backend::kNone && PositionMs() > 3000) {
						SeekStart();
						Play();
						std::lock_guard lk(g_lock);
						g_status.playing = true;
						g_status.posMs = 0;
					} else {
						PlayTrack(Step(index, -1), -1);
					}
					break;
				case Cmd::kVolume:
					ApplyVolume(volume);
					break;
				case Cmd::kPlay: {
					int want = 0;
					{
						std::lock_guard lk(g_lock);
						want = g_playIndex;
					}
					if (!g_scanned) Scan();
					if (g_open != Backend::kNone && want == index) {  // the loaded track: play on where it is
						if (!playing) {
							Resume();
							std::lock_guard lk(g_lock);
							g_status.playing = true;
						}
					} else {
						PlayTrack(want);
					}
					break;
				}
				}
				++g_seq;
				continue;  // drain the queue before polling
			}
			// duck fade: about 0.6 s from full to a tenth (steps of 0.06 every 40 ms)
			if (const float target = g_duckTarget.load(); std::abs(g_duck - target) > 0.001f) {
				constexpr float kStep = 0.06f;
				g_duck = g_duck < target ? std::min(target, g_duck + kStep) : std::max(target, g_duck - kStep);
				int volume = 60;
				{
					std::lock_guard lk(g_lock);
					volume = g_status.volume;
				}
				ApplyVolume(volume);
			}
			// progress, and the next track when this one ends
			if (g_open != Backend::kNone && std::chrono::steady_clock::now() >= nextPoll) {
				nextPoll = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
				const int pos = PositionMs();
				bool      playing = false;
				int       index = -1, len = 0;
				{
					std::lock_guard lk(g_lock);
					g_status.posMs = pos;
					if (g_status.lenMs <= 0) g_status.lenMs = LengthMs();  // the engine may learn it late
					playing = g_status.playing;
					index = g_status.index;
					len = g_status.lenMs;
				}
				if (playing && Ended(pos, len)) {
					PlayTrack(Step(index, 1));
				}
				if (playing) ++g_seq;
			}
		}
	}

	void Post(Cmd a_cmd)
	{
		{
			std::lock_guard lk(g_lock);
			if (!g_started) {
				g_started = true;
				std::thread(Worker).detach();
			}
			g_queue.push_back(a_cmd);
		}
		g_wake.notify_one();
	}
}

namespace Music
{
	Status Get()
	{
		std::lock_guard lk(g_lock);
		return g_status;
	}

	unsigned Seq() { return g_seq.load(); }

	void Rescan() { Post(Cmd::kRescan); }
	void Toggle() { Post(Cmd::kToggle); }
	void Next() { Post(Cmd::kNext); }
	void Prev() { Post(Cmd::kPrev); }

	void Play(int a_index)
	{
		{
			std::lock_guard lk(g_lock);
			g_playIndex = std::max(0, a_index);
		}
		Post(Cmd::kPlay);
	}

	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	void SetDuck(float a_level)
	{
		const float level = std::clamp(a_level, 0.0f, 1.0f);
		if (std::abs(g_duckTarget.exchange(level) - level) < 0.001f) {
			return;
		}
		std::lock_guard lk(g_lock);
		if (g_started) {
			g_wake.notify_one();  // start the fade now
		}
	}

	void SetShuffle(bool a_on)
	{
		{
			std::lock_guard lk(g_lock);
			if (g_status.shuffle == a_on && !g_status.order.empty()) return;
			g_status.shuffle = a_on;
			RebuildOrder();
		}
		++g_seq;
	}

	void SetVolume(int a_percent)
	{
		{
			std::lock_guard lk(g_lock);
			const int v = std::clamp(a_percent, 0, 100);
			if (v == g_status.volume && g_started) return;
			g_status.volume = v;
		}
		++g_seq;
		std::lock_guard lk(g_lock);
		if (g_started) {
			g_queue.push_back(Cmd::kVolume);
			g_wake.notify_one();
		}
	}
}
