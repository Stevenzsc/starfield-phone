#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// ConstellationOS picture cache: photos decoded and scaled on one worker thread, newest request first, kept within a
// memory budget (least recently used dropped). Apps ask every frame; a finished decode bumps Seq so the system
// redraws. Any thread; never blocks on a decode.
// This file does not use CommonLibSF.
namespace Images
{
	struct Image
	{
		std::vector<std::uint8_t> px;  // RGBA8, w x h; empty = could not be decoded
		int                       w = 0, h = 0;
	};

	// a_path (or "game:sarahmorgan", gamefiles.h) fitted into a_maxW x a_maxH (aspect kept), or nullptr while it is being decoded (queued by this call)
	std::shared_ptr<const Image> Get(const std::wstring& a_path, int a_maxW, int a_maxH);
	unsigned                     Seq();
	// drop every cached size of a_path (the file changed or was deleted)
	void Forget(const std::wstring& a_path);
}
