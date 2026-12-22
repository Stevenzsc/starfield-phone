#pragma once

#include <cstdint>
#include <vector>
#include <string>

// A card on the game's HUD (StarSpot's arrival note and incoming calls while the phone is away), built at run time inside the HUD menu's
// own Scaleform movie: a Sprite with a drawn background, text fields in the game's fonts and drawn stars, added to the
// stage, sliding in under the compass and fading out. Nothing of the game's HUD files is replaced, so HUD mods that
// replace them (HUD Info Widget) keep working.
//
// The movie is only touched from the UI update (UI::UpdateMenus -> AdvanceActiveMenus, hooked at its two calls).
namespace HudCard
{
	struct Card
	{
		std::string head;   // "星点评"
		std::string tag;    // right of the head, dim: "你已到达 · 餐饮"
		std::string name;   // shop name
		std::string score;  // "3.6 · 32 条点评" (empty: no reviews)
		std::string quote;  // one line, dim (may be empty)
		float       stars = 0;  // 0..5, drawn
		bool        call = false;  // an incoming call: an avatar on the left; other cards do not replace it until Hide
		std::vector<std::uint8_t> face;  // the avatar, RGBA8 (empty: the first letter of the name)
		int         faceW = 0, faceH = 0;
	};

	void Install();
	// queue a card for a_ms milliseconds; false if no HUD was seen lately (the caller shows something else)
	bool Show(Card a_card, int a_ms);
	void Hide();  // the call's card fades out now
}
