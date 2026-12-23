#pragma once

#include <filesystem>

#include "gallery.h"
#include "ui.h"
#include "web.h"

#include <map>

#include <string>
#include <vector>

// Player, home ship and location data for the Character / Ship / Star map apps, read through the game's own
// Papyrus native implementations (their VM arguments are unused, so they are called directly). Game thread only.
namespace Stats
{
	std::vector<Ui::InfoRow> Character();
	std::vector<Ui::InfoRow> Ship();
	std::vector<Ui::InfoRow> Location();

	// player level (0 if the player is not ready); used for the level-up message
	int PlayerLevel();

	// where the player is: star system, planet, location, and planet lat / lon on a surface ("GPS")
	Gallery::Geo CurrentGeo();
	// the planet the player is on: temperature (deg C), pressure (atm), gravity (g); false in space or before a planet
	// is known. Height of the player on the planet's local map (metres, NAN without gps). Game thread.
	bool  PlanetWeather(float& a_celsius, float& a_atm, float& a_g);
	float PlayerAltitude();

	std::vector<Ui::Contact> Contacts();             // home ship crew
	std::vector<Ui::Contact> CompanionsWaiting();    // the four companions who wait to talk in person
	// the phone plays their conversation (call.h; a_incoming: they call the player). Only reads the game; somebody next
	// to the player looks at a slate (an idle of the game) and declines.
	bool                     StartCall(std::uint32_t a_formID, bool a_incoming = false);
	bool                     Summon(std::uint32_t a_formID);  // console "<id>.moveto player"
	std::vector<Ui::Blip>    Radar(float a_range);    // loaded actors within a_range metres
	std::vector<Ui::InfoRow> Outposts();              // the player's outpost beacons

	// photo mode: record the location (photo camera position) at the shutter press (Gallery::QueueShotGeo)
	void InstallPhotoModeHook();

	// SolNet signal: the mesh of friendly people nearby (city / settlement), the home ship's relay (aboard, or outside
	// within a few km on the same planet); a_source is a Chinese source string for Tr()
	struct Signal
	{
		int         bars = 0;  // 0..4
		const char* source = "无服务";
	};
	Signal NetSignal();
	// SolNet page variables: name, level, credits, system, planet, place, date
	std::map<std::string, std::string> WebVars();
	Signal LocationNetwork();  // from the location keywords alone (city, station, outpost, settled planet)
	// bank ledger: record credit changes (a_silent: a save was loaded, not a transaction); once a second
	void                    BankTick(bool a_silent);
	std::vector<Web::Block> Bank();                                // "@bank"
	std::vector<Web::Block> History(std::size_t a_page);           // "@history:<page>", 30 entries a page
	std::vector<Web::Block> Timeline();                            // "@timeline": the ledger's branches
	std::vector<Web::Block> ShopOrder(const std::string& a_id);    // "@buy:<item>:<count>:<price>"
	std::vector<Web::Block> ShopPay(const std::string& a_id);      // "@pay:...:<token>", pays once per token
	std::vector<Web::Block> Social();                              // "@social": posts by the people the player knows
	std::vector<Web::Block> Friend(std::uint32_t a_formID);        // "@friend:<id>"
	std::vector<Web::Block> FeedPost(std::uint64_t a_n);           // "@post:<n>": a post the player can answer
	std::vector<Web::Block> FeedReply(const std::string& a_arg);   // "@reply:<n>:<answer>", answers once per post
	std::vector<Web::Block> News(const std::string& a_list);       // "@ssnn" front page, "@ssnnlist:top|news" full lists
	std::vector<Web::Block> NewsStory(std::uint32_t a_scene);      // "@ssnn:<scene>"
	// Crewline events (quest_new / quest_done / quest_fail / level / arrive / buy / photo / mission / meet / ssnn)
	void FeedEvent(const std::string& a_kind, const std::string& a_a, const std::string& a_b);
	void MeetTalker();               // a conversation started: the nearest named person becomes someone the player knows
	void FeedTick(bool a_silent);    // once a second: crew sync, places reached, SSNN stories going on the air
	// SolNet game pages
	std::vector<Web::Block> Market(const std::string& a_query = {});  // "@sell" / "@sell:<query>": what the player can sell
	std::vector<Web::Block> MarketItem(const std::string& a_arg);   // "@sellitem:<id>:<version hash>"
	std::vector<Web::Block> MarketSell(const std::string& a_id);    // "@list:<id>:<count>:<price>:<token>": list for sale
	std::vector<Web::Block> MarketCancel(const std::string& a_id);  // "@unlist:<n>:<token>"
	void                    MarketTick();  // once a second: buyers pay for listings
	std::vector<Web::Block> Bounty();                               // "@bounty": crime gold per faction
	std::vector<Web::Block> PayBounty(const std::string& a_id);     // "@paybounty:<faction>:<token>"
	std::vector<Web::Block> Planet();                               // "@planet": conditions and forecast
	std::vector<Web::Block> Homes();                                // "@homes"
	std::vector<Web::Block> Search(const std::string& a_query);     // "@search:<query>"
	std::vector<Web::Block> Trending();                             // "@trending"
	double                  NetHours();                             // game time for Net pages (hides later entries)
	// info rows (Character / Ship / Star map) as SolNet blocks
	std::vector<Web::Block> Blocks(const std::vector<Ui::InfoRow>& a_rows);

	void          Console(const std::string& a_line, bool a_log = true);  // run a console command line (Debug.ExecuteConsole)
	// Dice app: the player's credits (-1 while they can't be read), and one round settled with the console: the stake
	// a_stake (refused, false, when the player has less) and a_payout back (0 = lost; main.cpp works it out from the
	// bets and the dice, apps/dice_rules.h). Labelled in the bank ledger.
	long long PlayerCredits();
	int       TotalBounty();   // the player's crime gold with every law faction together
	std::string PlayerName();  // "" before a game runs
	bool      DiceBet(long long a_stake, long long a_payout);
	std::uint32_t CurrentLocationId();                 // the player's location form ID (0 if none)

	// Charge app: the player is at one of their outposts, in a player house, or aboard the home ship
	bool CanCharge();
	// the current character's data folder (...\PhoneBank\<character ID>); empty until BankTick opened it
	std::filesystem::path CharacterDir();
	// a character's data folder by ID ("6567F5C6"); the game's save folder (...\My Games\Starfield\Saves); empty if unknown
	std::filesystem::path CharacterDirOf(const std::string& a_id);
	std::filesystem::path SaveFolder();
	// per-save state replaced the character's folder: drop what was read from it (ledger, Crewline, SolNet mail and
	// forum, messages, SSNN, market listings); BankTick opens it again
	void ForgetCharacter();

	// dial pad (dial.h): the numbers as this character knows them; call one ("pdin"), false: no such number; and once a
	// second: chapters that were heard, parcels that reach the ship
	std::vector<Ui::DialState> DialStates();
	bool                       DialCall(const std::string& a_key, bool a_incoming = false);
	// numbers of quests (dial.h). Ring, text and drop: any thread; the rest: game thread
	void DialRing(const std::string& a_key);   // they call the player as soon as it can ring
	void DialText(const std::string& a_key, std::string a_zh, std::string a_en);
	bool DialCaller(Ui::Contact& a_out);       // who waits to call and can be reached now
	void DialMissed(const std::string& a_key);  // the player did not take their call
	void DialDropQuests();                     // a save is loading
	void                       DialTick();
	// whole-game fade to black (a_out) and back, Papyrus Game.FadeOutGame. The native's Address Library ID comes from
	// fade_id= in PhoneTest.ini (SetFadeNative); with no ID it does nothing and returns false.
	void SetFadeNative(std::uint64_t a_id);
	bool FadeGame(bool a_out);

	// show a line in the game's HUD notification area (Papyrus Debug.Notification)
	void HudNotify(const std::string& a_utf8);

	// the player's weapon state: 0 sheathed, 1-2 drawing, 3 drawn, 4+ sheathing (Actor +0xFC & 7)
	int WeaponState();
	// put the player's weapon away (Papyrus Actor.SheatheWeapon)
	void SheatheWeapon();
	// the player crouches (Actor.IsSneaking)
	bool IsSneaking();

	// play a game UI sound by its Wwise event name ("UIMenuGeneralFocus"; Papyrus WwiseEvent.PlayMenuSound)
	void PlayUiSound(const char* a_id);

	// controller rumble (Papyrus Game.ShakeController); strengths 0..1
	void Rumble(float a_small, float a_big, float a_seconds);

	// StarPhoneAPI data (extdata.cpp)
	struct Item
	{
		std::uint32_t formID = 0;
		std::uint8_t  type = 0;   // form type byte (form +0x2E)
		int           count = 0;
		bool          quest = false;  // a stack is a quest item
	};
	std::vector<Item> Items(std::uint8_t a_type = 0);  // the player's pack, one line per base item; 0 = every type
	std::string       FormName(std::uint32_t a_formID);
	const char*       TypeCode(std::uint8_t a_type);  // "BOOK", "MISC", "WEAP", "ARMO", "AMMO", "KEYM", "ALCH", "OTHR"
}
