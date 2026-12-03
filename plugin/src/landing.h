#pragma once

// Star Map share codes, game side: the share code of where the player stands, a typed code's planet, and the armed
// landing (the next star map landing on the code's planet puts the ship down at its latitude / longitude).
#include "gallery.h"

namespace Landing
{
	void Install();           // at plugin load (SFSE trampoline): the star map landing hook
	void InstallProviders();  // ConstellationOS topic "starmap" and the "geo:" commands (with the other providers)
	// a save load or save-and-quit began: the armed target belonged to the old game (no game calls; any thread)
	void Forget();
	// once a second with the player's GPS (game thread): on the target's planet, outside, the game's own surface map
	// custom marker is put on the code's spot (HUD, compass, map), again after a landing in another zone
	void Tick(const Gallery::Geo& a_here);
}
