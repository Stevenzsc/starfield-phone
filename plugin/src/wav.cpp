// StarPhoneAPI PlayFile: PlaySoundW plays one file asynchronously on its own wave device, next to the game's audio.

#include "wav.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include <filesystem>

namespace Wav
{
	void Play(const std::string& a_utf8Path)
	{
		const auto path = std::filesystem::path(std::u8string(a_utf8Path.begin(), a_utf8Path.end())).wstring();
		PlaySoundW(path.c_str(), nullptr, SND_FILENAME | SND_ASYNC | SND_NODEFAULT);
	}
}
