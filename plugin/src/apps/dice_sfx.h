#pragma once

#include "os/sfx.h"

#include <string>
#include <vector>

// The dice app's sounds, synthesized (chiptune style: band-limited square / triangle / saw oscillators, noise,
// resonant clicks, a light echo), cached after the first use. The shaker track is made for each throw from the dice's
// own hop timing, so every rattle lands with a die on the plate.
// This file does not use CommonLibSF.
namespace DiceSfx
{
	Sfx::Pcm Tick();              // the cursor moves
	Sfx::Pcm Chip(int a_chip);    // a chip on the felt (index into DiceRules::kChips: bigger chips clack lower)
	Sfx::Pcm Select();            // another chip value
	Sfx::Pcm Undo();
	Sfx::Pcm Clear();
	Sfx::Pcm Deny();              // not allowed (no credits, table limit, nothing on the felt)
	Sfx::Pcm Lift();              // the glass dome goes up
	Sfx::Pcm Lower();             // and comes back down
	Sfx::Pcm Ding();              // the result
	Sfx::Pcm Lose();
	Sfx::Pcm Win(int a_tier);     // 0..3, longer and louder for bigger wins (with coins)

	// the electric shaker for one throw: the motor for a_motor seconds, each die's landings at (k - phase) * period
	// while it hops (height falling off after the motor stops, still at a_settle)
	struct Hop
	{
		float period, amp, phase;
	};
	Sfx::Pcm Shake(const Hop (&a_hops)[3], float a_motor, float a_settle);

	// every sound as a .wav file in a_dir (UiPreview)
	void Dump(const std::string& a_dir);
}
