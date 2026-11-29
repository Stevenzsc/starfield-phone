#pragma once

#include <map>
#include <string>
#include <vector>

// SolNet, the phone's in-game web: sites are pages of simple blocks (heading, paragraph, label / value, link, rule,
// image, note). Built-in sites are compiled in (web.cpp); more come from Data\SFSE\Plugins\PhoneTest\web\*.json.
// Pages can include live pages that the game thread fills ("@news", "@here", ...; see Ui::WantsWeb / Ui::SetWeb).
// This file does not use CommonLibSF.
namespace Web
{
	// text in both UI languages; Get() picks the current one (falls back to the other when one is missing)
	struct Text
	{
		std::string zh, en;

		const std::string& Get() const;
		bool               Empty() const { return zh.empty() && en.empty(); }
	};

	enum class Kind
	{
		kHeading,    // section heading
		kParagraph,  // wrapped text
		kPair,       // label left, value right (value wraps under the label when long); optional bar
		kLink,       // selectable row: text, optional sub line; target = "page", "site:page" or "@live[:arg]"
		kRule,       // thin line
		kImage,      // picture file next to the site's JSON (PNG / JPG)
		kNote,       // small dim text
		kInclude,    // replaced by the live page named in target ("@news")
		kChart,      // line chart of series (text = caption)
		kAd,         // sponsored link (text, value = sub line, target), drawn with a tag; inserted by the browser
	};

	struct Block
	{
		Kind        kind = Kind::kParagraph;
		Text        text;   // heading / paragraph / link / note text, pair label
		Text        value;  // pair value, link sub line
		std::string target; // link target, image file, include id
		float       fraction = -1.0f;  // pair: 0..1 draws a bar
		std::vector<float> series;     // chart values, oldest first
	};

	struct Page
	{
		Text               title;
		std::vector<Block> blocks;
	};

	struct Site
	{
		std::string                 id;
		Text                        title, sub;
		int                         icon = 0xE774;  // Segoe Fluent / MDL2 code point
		std::string                 home = "home";
		std::string                 dir;  // folder of the site's JSON (images; built-in sites: the web folder), UTF-8
		std::map<std::string, Page> pages;
	};

	// sponsored content shown on pages and in pop-ups (in-game brands)
	struct Ad
	{
		Text        title, sub;
		std::string target;  // link target like a site page link ("shop:", "homes:")
	};
	const std::vector<Ad>& Ads();

	// built-in sites, then every *.json in a_folder (a file whose id matches a built-in site replaces it)
	void Load(const char* a_folder, void (*a_log)(const char*));
	const std::vector<Site>& Sites();
	int                      Find(const std::string& a_id);  // index in Sites(), -1 if none

	// "{name}" etc. -> a_vars values; unknown names stay as they are; "{{" is a literal "{"
	std::string Expand(const std::string& a_text, const std::map<std::string, std::string>& a_vars);

	// helpers for live pages: plain text (already in the current language)
	Block Heading(std::string a_text);
	Block Paragraph(std::string a_text);
	Block Pair(std::string a_label, std::string a_value, float a_fraction = -1.0f);
	Block Link(std::string a_text, std::string a_target, std::string a_sub = {});
	Block Rule();
	Block Note(std::string a_text);
	Block Chart(std::string a_caption, std::vector<float> a_series);
}
