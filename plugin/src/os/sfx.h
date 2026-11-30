#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// ConstellationOS sound effects: short sounds an app synthesizes itself (mono, 44.1 kHz, 16-bit), mixed on a few
// XAudio2 voices next to the game's own audio, so they overlap (a chip clack over the shaker's hum). XAudio2 is loaded
// on first use (xaudio2_9.dll, Windows 10 and later); without it, or without an audio device, every call does
// nothing. Own lock; Play reads the Settings, so call it with the OS lock held (as app code is). Plays only while
// Settings > key sounds is on.
// This file does not use CommonLibSF.
namespace Sfx
{
	inline constexpr int kRate = 44100;

	using Pcm = std::shared_ptr<const std::vector<std::int16_t>>;

	// float samples (about -1..1) -> 16-bit PCM, soft-clipped
	Pcm Make(const std::vector<float>& a_mono);

	// loads XAudio2 now (it takes a moment), so the first sound does not stall a frame; an app calls it when it opens
	void Prepare();

	// starts a sound (a_volume 0..1); returns a handle for Stop, 0 when nothing plays
	int  Play(const Pcm& a_pcm, float a_volume = 1.0f);
	void Stop(int a_handle);  // a sound still playing (a long one: the dice shaker when the app leaves)

	// a .wav file of the sound (UiPreview writes them so the sounds can be heard without the game)
	bool WriteWav(const std::string& a_utf8Path, const Pcm& a_pcm);
}
