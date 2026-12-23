#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// The game's voice files (.wem, Wwise Vorbis) to PCM. A .wem holds Vorbis packets with shortened headers and with
// codebooks given by number: Decode rebuilds a normal Ogg Vorbis stream in memory and decodes it with stb_vorbis. The
// codebooks are part of the audio engine inside Starfield.exe; the game side copies them once (SetCodebooks), so the
// mod ships none. Every read is checked against the file's size. This file does not use CommonLibSF.
namespace Wem
{
	inline constexpr std::size_t kCodebooks = 598;

	// a_data = the codebooks one after another, a_starts = where each begins (kCodebooks + 1 offsets, the last = the end)
	bool SetCodebooks(std::vector<std::uint8_t> a_data, std::vector<std::uint32_t> a_starts);
	bool HasCodebooks();

	struct Pcm
	{
		int                       rate = 0, channels = 0;
		std::vector<std::int16_t> samples;  // interleaved
	};
	bool Decode(const std::vector<char>& a_wem, Pcm& a_out, const char** a_err = nullptr);
	bool DecodeOgg(const std::vector<char>& a_ogg, Pcm& a_out);  // a normal Ogg Vorbis file (the phone's own recordings)
}
