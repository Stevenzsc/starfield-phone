#pragma once

#include <string>
#include <string_view>
#include <vector>

// UI language. Game text (quest, place, character names) always comes from the game in its own language; this only
// translates the phone's own strings. Source strings are Chinese. Chinese and English are built in; every other
// language is a file Data\SFSE\Plugins\PhoneTest\lang\<code>.tsv (format: tools/lang_strings.py) and/or the files in a
// folder lang\<code> (StarSpot reviews and other data by their Chinese text: tools/review_strings.py), read by Init. A
// string missing from them falls back to English.
// This file does not use CommonLibSF.
namespace Lang
{
	struct Language
	{
		std::string code;  // "zhhans", "en", or the file name ("ru")
		std::string name;  // in that language: "中文", "English", "Русский"
	};

	// read the names of the language files in a_folder (the folder is optional); call before SetMode
	void Init(const char* a_folder);
	const std::vector<Language>& Languages();  // [0] Chinese, [1] English, then the files sorted by code

	// mode: 0 auto (follow the game's text language), i >= 1 = Languages()[i - 1]; so 1 Chinese, 2 English (default)
	void        SetMode(int a_mode);
	int         Mode();
	int         ModeCount();                     // 1 + Languages().size()
	const char* ModeName(int a_mode);            // "Auto" in the current language, else the language's own name
	int         ModeOf(std::string_view a_ini);  // ini value: "auto", a code, or the old numbers 0 / 1 / 2; -1 unknown
	std::string ModeIni(int a_mode);             // "auto" or the code

	// auto mode: the game's text language as a code ("zhhans", "en", "ru", "de", ...); one without a file = English
	void        SetGameLanguage(const std::string& a_code);
	std::string GameCode();  // what SetGameLanguage got ("en" before it)

	// the game's own strings files (strings/starfield_<code>.ilstrings) exist for these codes only
	bool IsGameStringsCode(std::string_view a_code);
	// the language of the strings files the game loads: the game's sLanguage:General setting (main.cpp)
	void SetStringsLanguage(const std::string& a_code);
	// the strings language of the game's text: what SetStringsLanguage got if it is one of those codes, else GameCode()
	// if it is, else "en" (community translations such as Russian replace the English files)
	std::string StringsCode();

	const std::string& Code();  // the language shown now
	bool               Chinese();

	// a string with its English text (tables, sites): Chinese -> a_zh, English -> a_en, other languages -> the
	// file's translation of a_zh, else a_en (a_zh when a_en is empty or null)
	const char*        Pick(const char* a_zh, const char* a_en);
	const std::string& Pick(const std::string& a_zh, const std::string& a_en);
	// the current language file's translation of a_zh, nullptr if none (also for Chinese and English)
	const std::string* Find(std::string_view a_zh);

	// dates of the in-game calendar (a_m0 = 0-based month)
	std::string Date(unsigned a_year, unsigned a_m0, unsigned a_day);  // "2330年11月28日" / "Nov 28, 2330"
	std::string MonthDay(unsigned a_m0, unsigned a_day);              // "11月28日" / "Nov 28"
	std::string Month(unsigned a_m0);                                 // "11月" / "November"
	std::string Year(unsigned a_year);                                // "2330年" / "2330"
	const char* WeekdayShort(int a_wd);                               // 0 = Sunday: "日" / "Su"
	const char* WeekdayLong(int a_wd);                                // "星期日" / "Sunday"

	// add a translation at runtime (names of external apps, StarPhoneAPI.h); any thread. A Chinese text that already
	// has one keeps it (Tr hands out pointers into the stored strings)
	void AddRuntime(const std::string& a_zh, const std::string& a_en);
}

// translate a phone UI string (Chinese source text): the language file, else English, else the text unchanged
const char* Tr(const char* a_zh);
