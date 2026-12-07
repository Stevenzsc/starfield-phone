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
	// text in the UI languages; Get() picks the current one. Other languages: the JSON's own key ("ru"), else the
	// language file's translation of zh (Lang::Find), else English; Chinese and English fall back to each other.
	struct Text
	{
		std::string                                      zh, en;
		std::vector<std::pair<std::string, std::string>> more;  // { language code, text } from JSON keys besides zh / en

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
		kSlider,     // number picker: text = label, value = line under it, target = link; "{n}" / "{total}" in both are
		             // the picked number and number x unit; series = { min, max, start, unit }. Left / Right change it
		// external app pages only (StarPhoneAPI.h); Enter / Left / Right on them are handled by apps/ext.cpp
		kToggle,  // on / off switch row: text = label, value = sub line, target = link ("{on}" = 1 / 0), fraction = 1 on
		kInput,   // text field: text = label, value = the text, hint = shown while empty, target = the text event's
		          // target; series = { max length }
		kChoice,  // one of options (buttons in a row): text = label above (may be empty), target = link ("{i}" = the
		          // option's index), series = { selected, 1 = tabs: a Left / Right sends the link at once }
		kRing,    // progress ring: fraction 0..1, text = title, value = line under the title
		kMap,     // points on a panel: series = x, y pairs (0..1), options = their labels, text = caption,
		          // target = background picture ("" = a plain panel)
		kRich,    // paragraph with markup (os/rich.h): text; scale = size
		kTile,    // picture in a masonry grid (like the Gallery's): target = link ("" a picture only), thumb = picture, value = caption,
		          // fraction = 1 marked (a check badge), series = { columns } (the grid's first tile; default 2 upright, 3 wide);
		          // blocks in a row of tiles share one grid, Left / Right move across it
	};

	struct Block
	{
		Kind        kind = Kind::kParagraph;
		Text        text;   // heading / paragraph / link / note text, pair label
		Text        value;  // pair value, link sub line
		std::string target; // link target, image file, include id
		float       fraction = -1.0f;  // pair: 0..1 draws a bar
		std::vector<float> series;     // chart values, oldest first
		Text              hint;     // kInput: placeholder
		std::vector<Text> options;  // kChoice, kMap labels
		int               icon = 0;      // kLink: icon code point drawn left of the text (0 none)
		std::string       thumb;         // kLink: small picture left of the text ("" none; "mem:" too)
		float             scale = 1.0f;  // kParagraph / kNote: text size ("size": "s" 0.85, "l" 1.2, "xl" 1.45)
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
		bool                        hidden = false;  // not on the start page (pages reached by links only)
		std::map<std::string, Page> pages;
	};

	// sponsored content shown on pages and in pop-ups (in-game brands); each ad has its own page on the hidden
	// "ads" site with the full copy and a link to the advertised site
	struct Ad
	{
		Text              title, sub;
		std::vector<Text> body;    // the ad page's paragraphs
		Text              action;  // label of the link to the advertised site
		std::string       to;      // that link's target ("shop:", "homes:")
		std::string       target;  // the ad page ("ads:3")
	};
	const std::vector<Ad>& Ads();

	// built-in sites, then every *.json in a_folder (a file whose id matches a built-in site replaces it)
	void Load(const char* a_folder, void (*a_log)(const char*));
	const std::vector<Site>& Sites();
	int                      Find(const std::string& a_id);  // index in Sites(), -1 if none

	// one page from JSON (a site page's format: { "title", "blocks": [...] } or just the block array), for the pages
	// of external apps (StarPhoneAPI.h); "include" blocks are dropped
	struct PageExtra
	{
		std::string id;    // "id": a new id resets the scroll position
		std::string back;  // "back": link target sent on Back instead of leaving the app
		int         anim = 0;  // "anim": 1 "push", -1 "pop", 0 none
		std::string canvas;    // "canvas": "mem:<name>": the whole page is that picture (the app draws it); blocks
		                       // are not needed then
		std::vector<std::pair<std::string, Text>> prompts;  // "prompts": [[key, label], ...] replace the key hints
	};
	bool ParsePage(const std::string& a_json, Page& a_page, PageExtra& a_extra, std::string& a_error);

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
	Block Slider(std::string a_label, std::string a_target, std::string a_sub, int a_min, int a_max, int a_start, int a_unit);

	// "{n}" -> a_n and "{total}" -> a_n * a_unit (slider targets and lines)
	std::string SliderText(const std::string& a_text, int a_n, int a_unit);
}
