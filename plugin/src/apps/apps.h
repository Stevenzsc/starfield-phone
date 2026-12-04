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

	// StarSpot's own story for this character, kept and saved by the game side (shops.cpp): how much of the review
	// data has unlocked with play time, reviews written from templates when things happened, the player's own
	// reviews and the shops whose merchants are dead
	struct StarSpotState
	{
		double unlock = 1.0;  // share of the reviews without conditions that show
		// how they unlocked: share and game date per step ("" for the first: those keep their own dates)
		std::vector<std::pair<double, std::string>> steps;
		struct Gen
		{
			int         shop = -1, tmpl = -1;  // Reviews::Templates() index
			std::string date;                  // YYYY-MM-DD, game date
		};
		struct Mine
		{
			int         shop = -1, stars = 5, phrase = -1;  // Reviews::Phrases() index
			std::string date;
		};
		std::vector<Gen>  gens;
		std::vector<Mine> mine;  // one per shop at most
		std::vector<int>  closed;
		std::string       player;  // the player's name
	};
	void ReviewsSetState(StarSpotState a_state);  // game side, any thread
	// the reviews the player posted in the app since the last call (the game side takes and saves them)
	struct ReviewPost
	{
		int shop = -1, stars = 5, phrase = -1;
	};
	std::vector<ReviewPost> ReviewsTakePosts();
}
