// Phone calls: the conversation table, the thread that plays one, the ringing tone and the voices. See call.h.

#include "call.h"

#include "gamefiles.h"
#include "ssnn.h"
#include "wem.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

#pragma comment(lib, "winmm.lib")

namespace
{
	using namespace std::chrono_literals;
	using Clock = std::chrono::steady_clock;

	std::atomic<void (*)(const char*)> g_log{ nullptr };

	void Log(const char* a_fmt, ...)
	{
		const auto log = g_log.load();
		if (!log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		log(buf);
	}

	// ---- the table ----
	struct Line
	{
		std::uint32_t text = 0, voice = 0;  // string ID, voice file (0 = none)
	};
	using Conds = std::vector<std::vector<std::string>>;  // all of (any of)
	struct Row
	{
		char              who = 'n';  // n the person called, r the same but one of several at random, p the player
		Conds             conds;
		std::vector<Line> lines;
		int               go = kNext;

		static constexpr int kNext = -2;  // the state's own next
	};
	struct State
	{
		bool             menu = false;
		int              next = -1;  // -1: the call ends
		std::vector<Row> rows;       // what is said, or the menu's options
	};
	struct Person
	{
		std::uint32_t    npc = 0;
		std::string      voice;  // voice type: the folder of the voice files
		int              root = 0;
		std::string      name;
		std::vector<Row> hellos, byes, waits;  // waits: "I'd like to talk to you"
		std::vector<State> states;
	};

	std::mutex                                       g_tableLock;
	bool                                             g_tableRead = false;
	std::map<std::uint32_t, std::shared_ptr<Person>> g_people;  // not changed after LoadTable

	std::vector<std::string> Split(const std::string& a_s, char a_by)
	{
		std::vector<std::string> out(1);
		for (const char ch : a_s) {
			if (ch == a_by) out.emplace_back();
			else if (ch != '\r') out.back() += ch;
		}
		return out;
	}

	std::uint32_t Hex(const std::string& a_s) { return std::uint32_t(std::strtoul(a_s.c_str(), nullptr, 16)); }

	Conds ParseConds(const std::string& a_s)
	{
		Conds out;
		if (a_s.empty()) return out;
		for (const auto& all : Split(a_s, ';')) out.push_back(Split(all, '|'));
		return out;
	}

	std::vector<Line> ParseLines(const std::string& a_s)
	{
		std::vector<Line> out;
		if (a_s.empty()) return out;
		for (const auto& part : Split(a_s, ',')) {
			const auto colon = part.find(':');
			if (colon == std::string::npos) continue;
			out.push_back({ Hex(part.substr(0, colon)), Hex(part.substr(colon + 1)) });
		}
		return out;
	}

	std::shared_ptr<const Person> Find(std::uint32_t a_npc)
	{
		std::lock_guard lk(g_tableLock);
		const auto      it = g_people.find(a_npc);
		return it == g_people.end() ? nullptr : it->second;
	}

	template <class F>
	void EachRow(const Person& a_p, F a_do)
	{
		for (const auto& r : a_p.hellos) a_do(r);
		for (const auto& r : a_p.byes) a_do(r);
		for (const auto& r : a_p.waits) a_do(r);
		for (const auto& s : a_p.states) {
			for (const auto& r : s.rows) a_do(r);
		}
	}

	// ---- one call ----
	struct Session
	{
		Call::Setup                   setup;
		std::shared_ptr<const Person> who;
		bool                          scripted = false;  // says script, who is nobody
		Call::Script                  script;

		std::mutex              lock;  // everything below
		std::condition_variable wake;
		bool                    stop = false, skip = false, answered = false;
		int                     choice = -1;
		Call::View              view;
	};

	std::mutex               g_lock;  // g_session
	std::shared_ptr<Session> g_session;
	std::atomic_uint         g_seq{ 0 };
	std::atomic_int          g_volume{ 100 };

	std::mutex                g_resultLock;
	std::vector<Call::Result> g_results;  // scripts heard to the end

	std::shared_ptr<Session> Now()
	{
		std::lock_guard lk(g_lock);
		return g_session;
	}

	struct HungUp
	{};  // thrown on the call's thread to leave it

	// wait up to a_time; true when the line was skipped (throws HungUp when the call ended)
	bool Wait(Session& a_s, std::chrono::milliseconds a_time)
	{
		std::unique_lock lk(a_s.lock);
		a_s.wake.wait_for(lk, a_time, [&] { return a_s.stop || a_s.skip; });
		if (a_s.stop) throw HungUp{};
		return std::exchange(a_s.skip, false);
	}

	template <class F>
	void Show(Session& a_s, F a_change)
	{
		{
			std::lock_guard lk(a_s.lock);
			if (a_s.stop) throw HungUp{};
			a_change(a_s.view);
		}
		++g_seq;
	}

	// 16-bit sound on its own wave device, next to the game's audio (Windows mixes them)
	class Sound
	{
	public:
		Sound() = default;
		Sound(const Sound&) = delete;
		Sound& operator=(const Sound&) = delete;
		~Sound() { Close(); }

		// a_loop: again and again until Close
		bool Play(Wem::Pcm a_pcm, bool a_loop)
		{
			Close();
			m_pcm = std::move(a_pcm);
			if (m_pcm.samples.empty() || m_pcm.rate <= 0 || m_pcm.channels <= 0) return false;
			const int volume = std::clamp(g_volume.load(), 0, 100);
			for (auto& s : m_pcm.samples) s = std::int16_t(int(s) * volume / 100);
			WAVEFORMATEX f{};
			f.wFormatTag = WAVE_FORMAT_PCM;
			f.nChannels = WORD(m_pcm.channels);
			f.nSamplesPerSec = DWORD(m_pcm.rate);
			f.wBitsPerSample = 16;
			f.nBlockAlign = WORD(f.nChannels * 2);
			f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
			if (waveOutOpen(&m_out, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
				m_out = nullptr;
				return false;
			}
			m_head = {};
			m_head.lpData = reinterpret_cast<LPSTR>(m_pcm.samples.data());
			m_head.dwBufferLength = DWORD(m_pcm.samples.size() * 2);
			if (waveOutPrepareHeader(m_out, &m_head, sizeof(m_head)) != MMSYSERR_NOERROR) {
				Close();
				return false;
			}
			if (a_loop) {
				m_head.dwFlags |= WHDR_BEGINLOOP | WHDR_ENDLOOP;
				m_head.dwLoops = 1000;
			}
			if (waveOutWrite(m_out, &m_head, sizeof(m_head)) != MMSYSERR_NOERROR) {
				Close();
				return false;
			}
			m_started = Clock::now();
			return true;
		}

		bool Done() const { return !m_out || (m_head.dwFlags & WHDR_DONE); }

		std::chrono::milliseconds Length() const
		{
			return std::chrono::milliseconds(m_pcm.samples.size() * 1000 / std::size_t(m_pcm.rate * m_pcm.channels));
		}

		// loudness around the sample being heard, 0..1
		float Level() const
		{
			const auto  at = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - m_started).count();
			const auto  first = std::size_t(std::max<long long>(0, at)) * std::size_t(m_pcm.rate) / 1000 * std::size_t(m_pcm.channels);
			const auto  last = std::min(m_pcm.samples.size(), first + std::size_t(m_pcm.rate / 20 * m_pcm.channels));
			double      sum = 0;
			std::size_t n = 0;
			for (auto i = first; i < last; i += 4, ++n) sum += double(m_pcm.samples[i]) * m_pcm.samples[i];
			return n ? float(std::min(1.0, std::sqrt(sum / double(n)) / 6000.0)) : 0.0f;
		}

		void Close()
		{
			if (!m_out) return;
			waveOutReset(m_out);
			waveOutUnprepareHeader(m_out, &m_head, sizeof(m_head));
			waveOutClose(m_out);
			m_out = nullptr;
		}

	private:
		HWAVEOUT          m_out = nullptr;
		WAVEHDR           m_head{};
		Wem::Pcm          m_pcm;
		Clock::time_point m_started{};
	};

	// two soft notes and a pause, 2 s; the phone's own ringing (a_here) is a brighter run of four
	Wem::Pcm RingTone(bool a_here)
	{
		Wem::Pcm out;
		out.rate = 44100;
		out.channels = 1;
		out.samples.assign(88200, 0);
		constexpr double kTwoPi = 6.283185307179586;
		auto             note = [&](double a_at, double a_len, double a_hz) {
			const auto first = std::size_t(a_at * 44100), n = std::size_t(a_len * 44100);
			for (std::size_t i = 0; i < n && first + i < out.samples.size(); ++i) {
				const double t = double(i) / 44100, left = a_len - t;
				const double env = std::min({ 1.0, t / 0.02, left / 0.08 });
				const double v = std::sin(kTwoPi * a_hz * t) + 0.25 * std::sin(kTwoPi * a_hz * 2 * t);
				out.samples[first + i] = std::int16_t(out.samples[first + i] + 3600 * env * v);
			}
		};
		if (a_here) {
			const double run[] = { 659.26, 880.0, 1108.73, 880.0 };
			for (int i = 0; i < 4; ++i) note(0.17 * i, 0.3, run[i]);
			note(0.85, 0.45, 1318.51);
		} else {
			note(0.0, 0.34, 587.33);
			note(0.42, 0.5, 880.0);
		}
		return out;
	}

	class Talk
	{
	public:
		explicit Talk(std::shared_ptr<Session> a_s) : m_s(std::move(a_s)), m_who(*m_s->who), m_rng(std::random_device{}()) {}

		void Run()
		{
			const bool incoming = m_s->setup.incoming;
			if (m_s->setup.tooFar) {  // no ring: the network looks for them, then gives up
				const auto until = Clock::now() + 1500ms;
				while (Clock::now() < until) Wait(*m_s, 50ms);
				Show(*m_s, [&](Call::View& v) { v.tooFar = true, v.line = m_s->setup.farNote; });
				return End();
			}
			if (m_s->setup.declines) {  // cut off in the second ring, as they look at their slate
				const auto until = Clock::now() + 3600ms;
				m_sound.Play(RingTone(false), true);
				while (Clock::now() < until) Wait(*m_s, 50ms);
				Show(*m_s, [](Call::View& v) { v.declined = true; });
				return End();
			}
			if (m_s->scripted) {
				if (incoming) RingHere();
				else RingThere();
				if (incoming && !Answered()) {
					Show(*m_s, [](Call::View& v) { v.missed = true; });
					return End();
				}
				Show(*m_s, [](Call::View& v) { v.phase = Call::Phase::kTalking; });
				ScriptedTalk();
				return End();
			}
			Ring();
			if (incoming && !Answered()) {
				Show(*m_s, [](Call::View& v) { v.missed = true; });
				return End();
			}
			Show(*m_s, [](Call::View& v) { v.phase = Call::Phase::kTalking; });
			if (!incoming) {
				if (const auto* hello = Pick(m_who.hellos, true)) Say(*hello);
			}
			if (m_s->setup.wants) {
				if (const auto* wait = Pick(m_who.waits, true)) Say(*wait);
			}
			if (!incoming) Conversation();
			End();
		}

		void End()
		{
			m_sound.Close();
			Show(*m_s, [](Call::View& v) {
				v.phase = Call::Phase::kEnded;
				v.options.clear();
				v.level = 0;
			});
		}

	private:
		std::shared_ptr<Session>                       m_s;
		const Person&                                  m_who;
		std::mt19937                                   m_rng;
		GameFiles::Voices                              m_voices;
		std::unordered_map<std::uint32_t, std::string> m_text;
		Sound                                          m_sound;

		bool Answered()
		{
			std::lock_guard lk(m_s->lock);
			return m_s->answered;
		}

		void Ring()
		{
			const auto start = Clock::now();
			m_sound.Play(RingTone(m_s->setup.incoming), true);
			std::vector<std::uint32_t> ids;
			EachRow(m_who, [&](const Row& r) {
				for (const auto& l : r.lines) ids.push_back(l.text);
			});
			std::string from;
			Ssnn::ReadLines(m_s->setup.data / "Starfield - Localization.ba2", m_s->setup.langs, { ids.begin(), ids.end() }, m_text, from);
			Wait(*m_s, 0ms);  // hung up while reading
			const auto files = Wem::HasCodebooks() ? m_voices.Open(m_s->setup.data, m_who.voice) : 0;
			Log("call: %s: %zu lines of text (%s), %zu voice files, %lld ms", m_who.name.c_str(), m_text.size(), from.c_str(), files,
				static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count()));
			for (auto& [id, text] : m_text) Clean(text);
			if (m_s->setup.incoming) {
				std::unique_lock lk(m_s->lock);
				m_s->wake.wait_until(lk, start + 30s, [&] { return m_s->stop || m_s->answered; });
				if (m_s->stop) throw HungUp{};
				m_s->skip = false;
				lk.unlock();
				m_sound.Close();
				Wait(*m_s, 350ms);
				return;
			}
			// at least one ring, and the next one to its end
			const auto rang = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start);
			const auto rest = 1200ms - rang % 2000ms;
			while (Clock::now() < start + rang + (rest < 0ms ? rest + 2000ms : rest)) Wait(*m_s, 50ms);
			m_sound.Close();
			Wait(*m_s, 350ms);
			std::lock_guard lk(m_s->lock);
			m_s->skip = false;
		}

		// the game's text tags: the player's name, anything else goes
		void Clean(std::string& a_text) const
		{
			for (auto at = a_text.find('<'); at != std::string::npos; at = a_text.find('<', at)) {
				const auto end = a_text.find('>', at);
				if (end == std::string::npos) break;
				const auto name = a_text.compare(at, end + 1 - at, "<Alias=Player>") == 0 ? m_s->setup.player : std::string{};
				a_text.replace(at, end + 1 - at, name);
				at += name.size();
			}
		}

		bool Holds(const Row& a_row) const
		{
			return std::all_of(a_row.conds.begin(), a_row.conds.end(), [&](const auto& any) {
				return std::any_of(any.begin(), any.end(), [&](const auto& c) { return m_s->setup.holds.contains(c); });
			});
		}

		// the first row that holds; when that one is 'r' (or a_random), any of the random ones that hold
		const Row* Pick(const std::vector<Row>& a_rows, bool a_random = false)
		{
			std::vector<const Row*> all;
			for (const auto& r : a_rows) {
				if (!Holds(r)) continue;
				if (all.empty() && !a_random && r.who != 'r') return &r;
				if (a_random || r.who == 'r') all.push_back(&r);
			}
			return all.empty() ? nullptr : all[m_rng() % all.size()];
		}

		std::string Text(const Row& a_row) const
		{
			std::string out;
			for (const auto& l : a_row.lines) {
				const auto it = m_text.find(l.text);
				if (it == m_text.end() || it->second.empty()) continue;
				if (!out.empty()) out += ' ';
				out += it->second;
			}
			return out;
		}

		void Say(const Row& a_row)
		{
			for (const auto& l : a_row.lines) {
				const auto  it = m_text.find(l.text);
				const auto  text = it == m_text.end() ? std::string{} : it->second;
				Wem::Pcm    pcm;
				const char* err = nullptr;
				if (l.voice) {
					std::vector<char> wem;
					if (!m_voices.Read(l.voice, wem)) err = "no file";
					else if (!Wem::Decode(wem, pcm, &err) && !err) err = "not decoded";
					if (err) Log("call: voice %08X: %s", static_cast<unsigned>(l.voice), err);
				}
				if (text.empty() && pcm.samples.empty()) continue;
				if (err) pcm.samples.clear();
				Speak(text, a_row.who == 'p', std::move(pcm));
			}
		}

		// show a line and play its voice, or without one leave time to read it
		void Speak(const std::string& a_text, bool a_player, Wem::Pcm a_pcm)
		{
			Show(*m_s, [&](Call::View& v) {
				v.line = a_text;
				v.player = a_player;
			});
			if (m_sound.Play(std::move(a_pcm), false)) {
				// a device that stops answering must not hold the call: the line's length and a second
				const auto until = Clock::now() + m_sound.Length() + 1s;
				while (!m_sound.Done() && Clock::now() < until) {
					if (Wait(*m_s, 90ms)) break;
					const float level = m_sound.Level();
					Show(*m_s, [&](Call::View& v) { v.level = level; });
				}
				m_sound.Close();
				Show(*m_s, [](Call::View& v) { v.level = 0; });
				Wait(*m_s, 180ms);
			} else {
				// time to read: about 16 letters a second, a CJK character (3 bytes) as three letters
				const auto ms = 900 + int(a_text.size()) * 60;
				Wait(*m_s, std::chrono::milliseconds(std::clamp(ms, 1400, a_player ? 3500 : 12000)));
			}
		}

		// ---- a script (Call::Script) ----
		void RingThere()
		{
			const auto until = Clock::now() + 3200ms;  // into the pause after the second ring
			m_sound.Play(RingTone(false), true);
			while (Clock::now() < until) Wait(*m_s, 50ms);
			m_sound.Close();
			Wait(*m_s, 350ms);
			std::lock_guard lk(m_s->lock);
			m_s->skip = false;
		}

		// they call: until the player answers, or 30 s
		void RingHere()
		{
			m_sound.Play(RingTone(true), true);
			std::unique_lock lk(m_s->lock);
			m_s->wake.wait_for(lk, 30s, [&] { return m_s->stop || m_s->answered; });
			if (m_s->stop) throw HungUp{};
			m_s->skip = false;
			lk.unlock();
			m_sound.Close();
			Wait(*m_s, 350ms);
		}

		static bool Said(const Call::Script::Line& a_line, const std::set<std::string>& a_flags)
		{
			if (a_line.need.empty()) return true;
			return a_line.need[0] == '!' ? !a_flags.contains(a_line.need.substr(1)) : a_flags.contains(a_line.need);
		}

		void SayClip(const Call::Script::Line& a_line, const std::set<std::string>& a_flags)
		{
			if (a_line.text.empty() || !Said(a_line, a_flags)) return;
			Wem::Pcm                pcm;
			std::ifstream           in(a_line.clip, std::ios::binary);
			const std::vector<char> ogg{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
			if (!Wem::DecodeOgg(ogg, pcm)) Log("call: %s: no recording %s", m_s->script.name.c_str(), a_line.clip.filename().string().c_str());
			Speak(a_line.text, false, std::move(pcm));
		}

		void ScriptedTalk()
		{
			const auto& script = m_s->script;
			auto        flags = script.flags;
			const auto  size = script.steps.size();
			auto        after = [&](int a_go, std::size_t a_i) { return a_go < 0 ? a_i + 1 : std::min(std::size_t(a_go), size); };
			bool        counted = false;
			// is there nothing more to hear from this step on? (jumps, and lines whose flag does not hold, are nothing)
			auto over = [&](std::size_t a_i) {
				for (int n = 0; a_i < size && n < 1000; ++n) {
					const auto& s = script.steps[a_i];
					const bool  holds = Said(s.line, flags);
					if (!s.options.empty() || (holds && !s.line.text.empty())) return false;
					a_i = after(holds ? s.go : -1, a_i);
				}
				return true;
			};
			int silent = 0;  // steps since the last thing said
			for (std::size_t i = 0; i < size;) {
				const auto& step = script.steps[i];
				if (step.options.empty()) {
					const bool holds = Said(step.line, flags);
					const auto to = after(holds ? step.go : -1, i);
					if (!counted && over(to)) counted = true, Finished(flags);
					silent = holds && !step.line.text.empty() ? 0 : silent + 1;
					if (silent > 1000) {
						Log("call: %s: goes in circles at %zu", script.name.c_str(), i);
						break;
					}
					SayClip(step.line, flags);
					i = to;
					continue;
				}
				silent = 0;
				std::vector<std::string> options;
				for (const auto& o : step.options) options.push_back(o.text);
				const auto& chosen = step.options[std::size_t(Ask(std::move(options)))];
				if (!chosen.flag.empty()) flags.insert(chosen.flag);
				i = after(chosen.go, i);
				if (!counted && over(i)) counted = true, Finished(flags);
				for (const auto& r : chosen.replies) SayClip(r, flags);
			}
		}

		void Finished(const std::set<std::string>& a_flags)
		{
			std::lock_guard lk(g_resultLock);
			g_results.push_back({ m_s->script.id, a_flags });
		}

		// waits for the choice; nullptr when no option holds
		const Row* Menu(const State& a_state)
		{
			std::vector<const Row*>  rows;
			std::vector<std::string> options;
			for (const auto& r : a_state.rows) {
				if (!Holds(r)) continue;
				auto text = Text(r);
				if (text.empty()) continue;
				rows.push_back(&r);
				options.push_back(std::move(text));
			}
			if (rows.empty()) return nullptr;
			return rows[std::size_t(Ask(std::move(options)))];
		}

		// opens a menu and waits for the choice
		int Ask(std::vector<std::string> a_options)
		{
			const int n = int(a_options.size());
			Show(*m_s, [&](Call::View& v) {
				m_s->choice = -1;
				v.phase = Call::Phase::kMenu;
				v.options = std::move(a_options);
				++v.menu;
			});
			int choice = -1;
			{
				std::unique_lock lk(m_s->lock);
				m_s->wake.wait(lk, [&] { return m_s->stop || (m_s->choice >= 0 && m_s->choice < n); });
				if (m_s->stop) throw HungUp{};
				choice = m_s->choice;
				m_s->skip = false;
			}
			Show(*m_s, [](Call::View& v) {
				v.phase = Call::Phase::kTalking;
				v.options.clear();
				v.line.clear();
			});
			return choice;
		}

		void Conversation()
		{
			bool chose = false;  // the last thing in the call was the player's choice: their answer is a goodbye
			int  silent = 0;     // states since the last menu
			for (int at = m_who.root; at >= 0 && at < int(m_who.states.size());) {
				const auto& s = m_who.states[std::size_t(at)];
				if (++silent > 200) {
					Log("call: %s: the conversation goes in circles at %d", m_who.name.c_str(), at);
					break;
				}
				const Row* row = s.menu ? Menu(s) : Pick(s.rows);
				if (row && s.menu) {
					silent = 0;
					chose = true;
				} else if (row) {
					Say(*row);
					chose = false;
				}
				at = row && row->go != Row::kNext ? row->go : s.next;
			}
			if (!chose) return;
			if (const auto* bye = Pick(m_who.byes, true)) Say(*bye);
		}
	};

	void Thread(std::shared_ptr<Session> a_s)
	{
		// an exception leaving the thread would end the game
		try {
			Talk talk(a_s);
			try {
				talk.Run();
			} catch (const std::exception& e) {
				Log("call: ended: %s", e.what());
				talk.End();
			}
		} catch (const HungUp&) {
		} catch (...) {
			Log("call: ended by an unknown error");
		}
	}
}

namespace Call
{
	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	bool LoadTable(const std::filesystem::path& a_tsv)
	{
		std::lock_guard lk(g_tableLock);
		if (g_tableRead) return !g_people.empty();
		g_tableRead = true;
		std::ifstream           in(a_tsv, std::ios::binary);
		std::shared_ptr<Person> p;
		std::size_t             rows = 0;
		auto                    go = [](const std::string& a_s) { return a_s.empty() ? Row::kNext : std::atoi(a_s.c_str()); };
		for (std::string line; std::getline(in, line);) {
			if (line.empty() || line[0] == '#') continue;
			auto f = Split(line, '\t');
			f.resize(std::max<std::size_t>(f.size(), 6));
			const char kind = f[0].size() == 1 ? f[0][0] : 0;
			if (kind == 'A') {
				p = std::make_shared<Person>();
				p->npc = Hex(f[1]);
				p->voice = f[2];
				p->root = std::atoi(f[3].c_str());
				p->name = f[4];
				if (p->npc) g_people[p->npc] = p;
				continue;
			}
			if (!p) continue;
			++rows;
			if (kind == 'H' || kind == 'B' || kind == 'W') {
				(kind == 'H' ? p->hellos : kind == 'B' ? p->byes : p->waits).push_back({ 'n', ParseConds(f[2]), ParseLines(f[3]), Row::kNext });
				continue;
			}
			const int n = std::atoi(f[1].c_str());
			if (n < 0 || n > 4000) continue;  // a damaged file
			if (std::size_t(n) >= p->states.size()) p->states.resize(std::size_t(n) + 1);
			auto& s = p->states[std::size_t(n)];
			if (kind == 'S') s.next = f[2].empty() ? -1 : std::atoi(f[2].c_str());
			else if (kind == 'M') s.menu = true;
			else if (kind == 'V') s.rows.push_back({ f[2].empty() ? 'n' : f[2][0], ParseConds(f[3]), ParseLines(f[4]), go(f[5]) });
			else if (kind == 'O') s.rows.push_back({ 'p', ParseConds(f[2]), ParseLines(f[3]), go(f[4]) });
		}
		Log("call: table with %zu people, %zu rows", g_people.size(), rows);
		return !g_people.empty();
	}

	bool Has(std::uint32_t a_npc) { return Find(a_npc) != nullptr; }

	std::vector<std::string> Terms(std::uint32_t a_npc)
	{
		std::set<std::string> out;
		if (const auto p = Find(a_npc)) {
			EachRow(*p, [&](const Row& r) {
				for (const auto& any : r.conds) out.insert(any.begin(), any.end());
			});
		}
		return { out.begin(), out.end() };
	}

	std::string Voice(std::uint32_t a_npc)
	{
		const auto p = Find(a_npc);
		return p ? p->voice : std::string{};
	}

	static bool Launch(std::shared_ptr<Session> s)
	{
		{
			std::lock_guard lk(g_lock);
			g_session = s;
		}
		++g_seq;
		try {
			std::thread(Thread, s).detach();
		} catch (const std::exception& e) {
			Log("call: no thread: %s", e.what());
			Stop();
			return false;
		}
		return true;
	}

	bool Start(Setup a_setup)
	{
		Stop();
		const auto who = Find(a_setup.npc);
		if (!who) return false;
		auto s = std::make_shared<Session>();
		s->who = who;
		s->view.phase = a_setup.incoming ? Phase::kIncoming : Phase::kRinging;
		s->view.id = a_setup.id;
		s->view.incoming = a_setup.incoming;
		s->setup = std::move(a_setup);
		return Launch(std::move(s));
	}

	bool StartScript(Script a_script)
	{
		Stop();
		if (a_script.steps.empty() && !a_script.tooFar) return false;
		auto s = std::make_shared<Session>();
		s->who = std::make_shared<Person>();
		s->scripted = true;
		s->view.phase = a_script.incoming ? Phase::kIncoming : Phase::kRinging;
		s->view.id = a_script.id;
		s->view.incoming = a_script.incoming;
		s->setup.id = a_script.id;
		s->setup.incoming = a_script.incoming;
		s->setup.tooFar = a_script.tooFar;
		s->setup.farNote = a_script.farNote;
		s->script = std::move(a_script);
		return Launch(std::move(s));
	}

	bool TakeResult(Result& a_out)
	{
		std::lock_guard lk(g_resultLock);
		if (g_results.empty()) return false;
		a_out = std::move(g_results.front());
		g_results.erase(g_results.begin());
		return true;
	}

	void Stop()
	{
		std::shared_ptr<Session> s;
		{
			std::lock_guard lk(g_lock);
			s.swap(g_session);
		}
		if (!s) return;
		{
			std::lock_guard lk(s->lock);
			s->stop = true;
		}
		s->wake.notify_all();
		++g_seq;
	}

	void Answer()
	{
		const auto s = Now();
		if (!s) return;
		{
			std::lock_guard lk(s->lock);
			if (s->view.phase != Phase::kIncoming || s->answered) return;
			s->answered = true;
			s->view.phase = Phase::kTalking;  // at once, also while the text still loads
		}
		s->wake.notify_all();
		++g_seq;
	}

	void Skip()
	{
		const auto s = Now();
		if (!s) return;
		{
			std::lock_guard lk(s->lock);
			if (s->view.phase != Phase::kTalking) return;
			s->skip = true;
		}
		s->wake.notify_all();
	}

	void Choose(int a_option)
	{
		const auto s = Now();
		if (!s) return;
		{
			std::lock_guard lk(s->lock);
			if (s->view.phase != Phase::kMenu || a_option < 0 || a_option >= int(s->view.options.size())) return;
			s->choice = a_option;
		}
		s->wake.notify_all();
	}

	void SetVolume(int a_percent) { g_volume = a_percent; }

	View Get()
	{
		const auto s = Now();
		if (!s) return {};
		std::lock_guard lk(s->lock);
		return s->view;
	}

	bool Active()
	{
		const auto phase = Get().phase;
		return phase != Phase::kNone && phase != Phase::kEnded;
	}

	unsigned Seq() { return g_seq.load(); }

	std::size_t Check(void (*a_problem)(const char*))
	{
		std::lock_guard lk(g_tableLock);
		for (const auto& [npc, p] : g_people) {
			const int n = int(p->states.size());
			auto      bad = [&](const char* a_what, int a_state) {
				char buf[160];
				std::snprintf(buf, sizeof(buf), "%s (%08X) state %d: %s", p->name.c_str(), static_cast<unsigned>(npc), a_state, a_what);
				a_problem(buf);
			};
			auto lands = [&](int a_go) { return a_go >= -1 && a_go < n; };
			if (p->voice.empty()) bad("no voice type", -1);
			// a state's row can be silent (it only decides where to go on); these cannot
			for (const auto* rows : { &p->hellos, &p->byes, &p->waits }) {
				for (const auto& r : *rows) {
					if (r.lines.empty()) bad("a greeting says nothing", -1);
				}
			}
			for (const auto& s : p->states) {
				for (const auto& r : s.rows) {
					if (s.menu && r.lines.empty()) bad("a choice says nothing", -1);
				}
			}
			if (p->root < 0 || p->root >= n) bad("no first state", p->root);
			EachRow(*p, [&](const Row& r) {
				for (const auto& any : r.conds) {
					for (const auto& c : any) {
						if (c.size() < 4 || (c[0] != 's' && c[0] != 'q' && c[0] != 'a')) bad(("condition " + c).c_str(), -1);
					}
				}
			});
			// states from which the call can end, walked backwards until nothing changes
			std::vector<char> ends(std::size_t(n), 0);
			auto              out = [&](int a_go) { return a_go < 0 || ends[std::size_t(a_go)]; };
			for (int i = 0; i < n; ++i) {
				const auto& s = p->states[std::size_t(i)];
				if (!lands(s.next)) return bad("next does not exist", i), g_people.size();
				for (const auto& r : s.rows) {
					if (r.go != Row::kNext && !lands(r.go)) return bad("a goto does not exist", i), g_people.size();
				}
			}
			for (bool more = true; more;) {
				more = false;
				for (int i = 0; i < n; ++i) {
					const auto& s = p->states[std::size_t(i)];
					if (ends[std::size_t(i)]) continue;
					const bool can = (s.rows.empty() && out(s.next)) ||
					                 std::any_of(s.rows.begin(), s.rows.end(), [&](const Row& r) { return out(r.go == Row::kNext ? s.next : r.go); });
					if (can) ends[std::size_t(i)] = 1, more = true;
				}
			}
			for (int i = 0; i < n; ++i) {
				if (!ends[std::size_t(i)]) bad("the call cannot end from here", i);
			}
		}
		return g_people.size();
	}
}
