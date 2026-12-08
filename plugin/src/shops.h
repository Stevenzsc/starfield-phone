#pragma once

#include <string>
#include <vector>

// StarSpot game side: resolves the review data's form IDs (reviews.h) and tells the app where the player is.
// Game thread only.
namespace Shops
{
	// after the game's data is loaded (kPostDataLoad): resolve every shop's merchants, cells, chest and location
	void Init();

	// once a second while a game runs: the shop the player is in (-1 none) and the shops near; the arrival
	// banner / HUD note when the player walks into a shop (a_phoneOut: banner on the phone, else a HUD note)
	// a_silent: the game clock jumped (no banner); a_afterLoadScreen: the first tick after a loading screen (a door or a load)
	void Tick(bool a_phoneOut, bool a_silent, bool a_afterLoadScreen);
	void Forget();  // a load or save-and-quit: drop the current shop (no banner for the shop a load starts in)
	void Flush();            // write the character's story now if it changed (before a per-save snapshot)
	void ForgetCharacter();  // drop the story without saving; read again from the folder (per-save state restored it)
	void Command(const std::string& a_command);  // "starspot:..." from the app (any thread)

	int              Here();
	std::vector<int> Near();
	long long        Credits(int a_shop);       // the merchant's credits, -1 unknown
	std::vector<signed char> Conditions();     // per Reviews::Atoms(): 1 holds, 0 not
}
