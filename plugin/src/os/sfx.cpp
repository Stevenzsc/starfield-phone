// Sound effects through XAudio2 (see os/sfx.h). Eight mono voices; a new sound takes a free voice, else the one that
// started longest ago. A buffer must stay alive while XAudio2 reads it, so a replaced sound is kept a while longer.

#include "os/sfx.h"

#include "os/log.h"
#include "os/svc/settings.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <xaudio2.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>

namespace
{
	constexpr int kVoices = 8;
	constexpr float kMaster = 0.5f;  // next to the game's own sounds

	struct Slot
	{
		IXAudio2SourceVoice* voice = nullptr;
		Sfx::Pcm             pcm;
		int                  handle = 0;
		unsigned             started = 0;
	};

	std::mutex              g_lock;
	bool                    g_tried = false;
	IXAudio2*               g_x = nullptr;
	IXAudio2MasteringVoice* g_master = nullptr;
	std::array<Slot, kVoices> g_slots;
	std::deque<Sfx::Pcm>    g_retired;  // replaced while maybe still read: freed later
	int                     g_nextHandle = 1;
	unsigned                g_clock = 0;

	bool Ready()  // g_lock held
	{
		if (g_tried) return g_x != nullptr;
		g_tried = true;
		HMODULE dll = LoadLibraryExW(L"xaudio2_9.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		using create_t = HRESULT(WINAPI*)(IXAudio2**, UINT32, XAUDIO2_PROCESSOR);
		auto* create = dll ? reinterpret_cast<create_t>(GetProcAddress(dll, "XAudio2Create")) : nullptr;
		if (!create || FAILED(create(&g_x, 0, XAUDIO2_DEFAULT_PROCESSOR)) || !g_x) {
			OS::Log("sfx: XAudio2 not available, no sound effects");
			g_x = nullptr;
			return false;
		}
		if (FAILED(g_x->CreateMasteringVoice(&g_master))) {
			OS::Log("sfx: no audio device, no sound effects");
			g_x->Release();
			g_x = nullptr;
			return false;
		}
		WAVEFORMATEX fmt{};
		fmt.wFormatTag = WAVE_FORMAT_PCM;
		fmt.nChannels = 1;
		fmt.nSamplesPerSec = Sfx::kRate;
		fmt.wBitsPerSample = 16;
		fmt.nBlockAlign = 2;
		fmt.nAvgBytesPerSec = Sfx::kRate * 2;
		for (auto& s : g_slots) {
			if (FAILED(g_x->CreateSourceVoice(&s.voice, &fmt))) s.voice = nullptr;
		}
		OS::Log("sfx: XAudio2 ready");
		return true;
	}

	bool Busy(const Slot& a_s)
	{
		if (!a_s.voice) return false;
		XAUDIO2_VOICE_STATE st{};
		a_s.voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
		return st.BuffersQueued > 0;
	}
}

namespace Sfx
{
	Pcm Make(const std::vector<float>& a_mono)
	{
		auto out = std::make_shared<std::vector<std::int16_t>>(a_mono.size());
		for (std::size_t i = 0; i < a_mono.size(); ++i) {
			const float v = std::tanh(a_mono[i] * 1.1f) / std::tanh(1.1f);  // soft clip, unity near zero
			(*out)[i] = std::int16_t(std::clamp(v, -1.0f, 1.0f) * 32000.0f);
		}
		return out;
	}

	void Prepare()
	{
		std::lock_guard lk(g_lock);
		Ready();
	}

	int Play(const Pcm& a_pcm, float a_volume)
	{
		if (!a_pcm || a_pcm->empty() || !Svc::Settings::Get().sound) return 0;
		std::lock_guard lk(g_lock);
		if (!Ready()) return 0;
		Slot* pick = nullptr;
		for (auto& s : g_slots) {
			if (s.voice && !Busy(s)) {
				pick = &s;
				break;
			}
		}
		if (!pick) {  // all busy: the oldest one
			for (auto& s : g_slots)
				if (s.voice && (!pick || s.started < pick->started)) pick = &s;
		}
		if (!pick) return 0;
		pick->voice->Stop();
		pick->voice->FlushSourceBuffers();
		if (pick->pcm) g_retired.push_back(std::move(pick->pcm));
		while (g_retired.size() > 24) g_retired.pop_front();
		pick->pcm = a_pcm;
		XAUDIO2_BUFFER b{};
		b.AudioBytes = UINT32(a_pcm->size() * 2);
		b.pAudioData = reinterpret_cast<const BYTE*>(a_pcm->data());
		b.Flags = XAUDIO2_END_OF_STREAM;
		if (FAILED(pick->voice->SubmitSourceBuffer(&b))) return 0;
		pick->voice->SetVolume(std::clamp(a_volume, 0.0f, 1.0f) * kMaster);
		pick->voice->Start();
		pick->handle = g_nextHandle++;
		pick->started = ++g_clock;
		return pick->handle;
	}

	void Stop(int a_handle)
	{
		if (!a_handle) return;
		std::lock_guard lk(g_lock);
		for (auto& s : g_slots) {
			if (s.voice && s.handle == a_handle) {
				s.voice->Stop();
				s.voice->FlushSourceBuffers();
				s.handle = 0;
			}
		}
	}

	bool WriteWav(const std::string& a_utf8Path, const Pcm& a_pcm)
	{
		if (!a_pcm) return false;
		std::ofstream f(std::filesystem::path(std::u8string(a_utf8Path.begin(), a_utf8Path.end())), std::ios::binary);
		if (!f) return false;
		const auto put32 = [&](std::uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
		const auto put16 = [&](std::uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
		const auto bytes = std::uint32_t(a_pcm->size() * 2);
		f.write("RIFF", 4);
		put32(36 + bytes);
		f.write("WAVEfmt ", 8);
		put32(16);
		put16(1);
		put16(1);
		put32(kRate);
		put32(kRate * 2);
		put16(2);
		put16(16);
		f.write("data", 4);
		put32(bytes);
		f.write(reinterpret_cast<const char*>(a_pcm->data()), bytes);
		return bool(f);
	}
}
