#pragma once

// Star Map share codes, game side: the share code of where the player stands, a typed code's planet, and the armed
// landing (the next star map landing on the code's planet puts the ship down at its latitude / longitude).
namespace Landing
{
	void Install();           // at plugin load (SFSE trampoline): the star map landing hook
	void InstallProviders();  // ConstellationOS topic "starmap" and the "geo:" commands (with the other providers)
	// a save load or save-and-quit began: the armed target belonged to the old game (no game calls; any thread)
	void Forget();
}
