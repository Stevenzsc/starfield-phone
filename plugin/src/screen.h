#pragma once

#include <cstdint>

struct ID3D12CommandQueue;
struct ID3D12Resource;

// Writes an animated test pattern into the phone screen texture (found by its unique size) while active.
namespace Screen
{
	using LogFn = void (*)(const char* a_message);

	bool Install(std::uint32_t a_width, std::uint32_t a_height, LogFn a_log);
	void SetActive(bool a_active);
	void SetMarker(std::uint32_t a_count);  // draw this many white squares along the top edge

	// Why the screen is black (or not): checked a few seconds after the phone opens
	struct Diagnosis
	{
		enum Cause
		{
			kCaptured,    // the texture is ours: not black
			kNoHooks,     // Install failed (no D3D12 device for the hooks)
			kDownscaled,  // a texture of 1/2, 1/4 ... of the size: a texture optimizer shrank PhoneScreenTest.dds
			kConverted,   // the right size in another format: a texture compressor converted it (BC7 ...)
			kNotSeen,     // nothing like it was created through the hooks: a D3D12 wrapper mod, or the file is missing
		};
		Cause         cause = kNotSeen;
		std::uint32_t width = 0, height = 0;  // the look-alike (kDownscaled / kConverted)
		int           format = 0;             // its DXGI_FORMAT
	};
	Diagnosis Diagnose();

	// The direct queue the game submits most command lists to (AddRef'd; nullptr if none seen yet).
	ID3D12CommandQueue* MainQueue();

	// Second-view render texture: catch the texture of this size (any format) when the game creates it.
	void            WatchViewTarget(std::uint32_t a_width, std::uint32_t a_height);
	void            ArmViewTarget();  // the next matching RGBA8 texture created is the view target
	ID3D12Resource* ViewTarget();  // AddRef'd; nullptr until created
}
