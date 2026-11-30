#pragma once

#include <string>

// a .wav file through the Windows sound API (StarPhoneAPI PlayFile); replaces the one playing. No CommonLibSF here.
namespace Wav
{
	void Play(const std::string& a_utf8Path);
}
