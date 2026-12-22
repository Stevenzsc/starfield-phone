#pragma once

#include "os/gfx.h"

#include <cstdint>
#include <vector>

// A picture as patches of flat colour with outlines, for drawing with a Scaleform Graphics (hudcard.cpp), where pixels
// set from code do not reach the screen. Small round pictures only (avatars). This file does not use CommonLibSF.
namespace Mosaic
{
	struct Patch
	{
		std::uint32_t            color;  // 0xRRGGBB
		std::vector<Gfx::PathOp> path;   // contours for one even-odd fill, ended by kind 3
	};

	// the middle square of an RGBA8 picture, cut to a disc of diameter a_size whose box starts at a_x, a_y: 72 cells wide,
	// at most 32 colours, painted over a base disc of the average colour. Empty if there is no picture
	std::vector<Patch> Disc(const std::uint8_t* a_rgba, int a_w, int a_h, float a_x, float a_y, float a_size);

	std::vector<Gfx::PathOp> Circle(float a_cx, float a_cy, float a_r);
}
