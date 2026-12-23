#pragma once

#include <string>
#include <utility>
#include <vector>

namespace OS
{
	class App;
}

// The built-in ConstellationOS apps, one file each (apps/<name>.cpp). Registered in tile order by Apps::RegisterAll.
namespace Apps
{
	OS::App& MessagesApp();
	OS::App& QuestsApp();
	OS::App& ProfileApp();
	OS::App& MapApp();
	OS::App& CalendarApp();
	OS::App& CameraApp();
	OS::App& GalleryApp();
	OS::App& ContactsApp();
	OS::App& MusicApp();
	OS::App& ScannerApp();
	OS::App& WebApp();
	OS::App& ReviewsApp();
	OS::App& SettingsApp();
	OS::App& ChargeApp();
	OS::App& DiceApp();  // hidden: not in RegisterAll, see InstallHidden

	void RegisterAll();  // once at startup

	// hidden apps: the dice app (星河骰宝) gets its tile once the player follows its SolNet forum link. InstallHidden
	// registers it when Settings say it is installed (after RegisterAll and after the ini is read); OpenHidden (a
	// SolNet "app:<id>" link, OnKey with the OS lock held) installs it, saves that, and opens it. False: no such app.
	void InstallHidden();
	bool OpenHidden(const std::string& a_id);

	// Contacts opens on its dial pad with this number typed ("" = empty), from a SolNet "app:dial/<key>" link (dial.h);
	// OS lock held. False: no such number.
	bool OpenDialPad(const std::string& a_key);

	// dice app, game side (without the OS lock): the player's credits (-1 unknown), and a refused round
	void DiceSetCredits(long long a_credits);
	void DiceRefused();
	void DiceForceNext(int a_d1, int a_d2, int a_d3);  // UiPreview: the next throw lands on these (OS lock held)
	void DiceSfxDump(const std::string& a_dir);        // UiPreview: every dice sound as sfx-*.wav in a_dir

	// StarSpot reviews app (apps/reviews.cpp), game side (takes the OS lock): after Reviews::Load; the shop the player
	// is in (-1 none) and the shops near; a merchant's credits (-1 unknown); per Reviews::Atoms() 1 = holds, 0 = not
	void        ReviewsLoaded();
	void        ReviewsSetNear(int a_here, std::vector<int> a_near);
	void        ReviewsSetCredits(int a_shop, long long a_credits);
	void        ReviewsSetConds(std::vector<signed char> a_states);
	std::string ReviewsSummary(int a_shop);  // "<name>  4.1★ · 30 条点评" for the arrival banner
	// the arrival card on the HUD (HudCard) while the phone is away: false if there is no such shop
	struct ShopCard
	{
		std::string name, type, quote;  // quote: the newest good review that holds now (may be empty)
		double      avg = 0;
		int         count = 0;
	};
	bool ReviewsShopCard(int a_shop, ShopCard& a_card);

	// StarSpot's own story for this character, kept and saved by the game side (shops.cpp): the reviews that came in
	// over game days, reviews written from templates when things happened, the player's own reviews and the shops
	// whose merchants are dead
	struct StarSpotState
	{
		bool known = false;  // false: nothing from the game side (no game, or a load): the first reviews only
		struct Shop
		{
			int                      shown = -1;  // reviews without conditions that show (oldest first)
			std::vector<std::string> dates;       // the game day each of the last dates.size() of those came in
			int                      seen = 0;    // of those, how many the player has seen (the rest are new)
		};
		std::vector<Shop> shops;  // per Reviews::Shops() index
		struct Gen
		{
			int         shop = -1, tmpl = -1;  // Reviews::Templates() index
			std::string date;                  // YYYY-MM-DD, game date
		};
		struct Mine
		{
			int         shop = -1, stars = 5, phrase = -1;  // Reviews::Phrases() index
			std::string date;
			double      at = -1;  // game hours it was posted (Reviews::Answers)
		};
		std::vector<Gen>  gens;
		std::vector<Mine> mine;  // one per shop at most
		std::vector<int>  closed;
		std::string       player;  // the player's name
	};
	// game side, any thread. The app sends back OS commands "starspot:post:<shop>:<stars>:<phrase>" (the player's
	// review) and "starspot:seen:<shop>:<n>" (the first n of the shop's dates were seen), handled by Shops::Command
	void ReviewsSetState(StarSpotState a_state);
}
