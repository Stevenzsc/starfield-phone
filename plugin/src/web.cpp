// SolNet site model: JSON loading and the built-in sites. See web.h; the format is documented on the built-in
// wiki page "wiki:dev" (below).
//
// Site JSON:
//   { "id": "news", "title": T, "sub": T, "icon": "E8A5", "home": "home",
//     "pages": { "home": { "title": T, "blocks": [ ... ] }, ... } }
//   T = "text" or { "zh": "...", "en": "..." }
//   blocks: { "h": T } heading, { "p": T } paragraph, { "kv": [T, T] } label / value, { "link": T, "to": "page",
//           "sub": T } link, { "hr": 1 } rule, { "img": "file.png" } image, { "note": T } note,
//           { "include": "@news" } live page, { "chart": [1, 2, 3], "title": T } line chart
//   link targets: "page" (same site), "site:page", "site:" (that site's home), "@live" (a live page);
//   "@buy:<form ID hex>:<count>:<price>" opens a purchase (paid in credits, delivered to the home ship)

#include "web.h"
#include "lang.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace
{
	using json = nlohmann::json;

	std::vector<Web::Site> g_sites;

	void (*g_log)(const char*) = nullptr;

	void Log(const std::string& a_text)
	{
		if (g_log) g_log(a_text.c_str());
	}

	Web::Text TextOf(const json& a_j)
	{
		Web::Text t;
		if (a_j.is_string()) {
			t.zh = a_j.get<std::string>();
		} else if (a_j.is_object()) {
			if (auto it = a_j.find("zh"); it != a_j.end() && it->is_string()) t.zh = it->get<std::string>();
			if (auto it = a_j.find("en"); it != a_j.end() && it->is_string()) t.en = it->get<std::string>();
		} else if (a_j.is_number()) {
			t.zh = a_j.dump();
		}
		return t;
	}

	Web::Block BlockOf(const json& a_j)
	{
		Web::Block b;
		if (!a_j.is_object()) {
			b.text = TextOf(a_j);
			return b;
		}
		if (auto it = a_j.find("h"); it != a_j.end()) {
			b.kind = Web::Kind::kHeading;
			b.text = TextOf(*it);
		} else if (auto it2 = a_j.find("p"); it2 != a_j.end()) {
			b.kind = Web::Kind::kParagraph;
			b.text = TextOf(*it2);
		} else if (auto it3 = a_j.find("kv"); it3 != a_j.end() && it3->is_array() && it3->size() >= 2) {
			b.kind = Web::Kind::kPair;
			b.text = TextOf((*it3)[0]);
			b.value = TextOf((*it3)[1]);
			if (it3->size() >= 3 && (*it3)[2].is_number()) b.fraction = std::clamp((*it3)[2].get<float>(), 0.0f, 1.0f);
		} else if (auto it4 = a_j.find("link"); it4 != a_j.end()) {
			b.kind = Web::Kind::kLink;
			b.text = TextOf(*it4);
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto sub = a_j.find("sub"); sub != a_j.end()) b.value = TextOf(*sub);
		} else if (a_j.contains("hr") || a_j.contains("rule")) {
			b.kind = Web::Kind::kRule;
		} else if (auto it5 = a_j.find("img"); it5 != a_j.end() && it5->is_string()) {
			b.kind = Web::Kind::kImage;
			b.target = it5->get<std::string>();
		} else if (auto it6 = a_j.find("note"); it6 != a_j.end()) {
			b.kind = Web::Kind::kNote;
			b.text = TextOf(*it6);
		} else if (auto it7 = a_j.find("include"); it7 != a_j.end() && it7->is_string()) {
			b.kind = Web::Kind::kInclude;
			b.target = it7->get<std::string>();
		} else if (auto it8 = a_j.find("chart"); it8 != a_j.end() && it8->is_array()) {
			b.kind = Web::Kind::kChart;
			for (const auto& v : *it8) {
				if (v.is_number()) b.series.push_back(v.get<float>());
			}
			if (auto t = a_j.find("title"); t != a_j.end()) b.text = TextOf(*t);
		} else {
			b.kind = Web::Kind::kNote;
			b.text.zh = "?";
		}
		return b;
	}

	bool SiteOf(const json& a_j, Web::Site& a_site, std::string& a_error)
	{
		if (!a_j.is_object() || !a_j.contains("id") || !a_j["id"].is_string() || !a_j.contains("pages") || !a_j["pages"].is_object()) {
			a_error = "needs \"id\" (string) and \"pages\" (object)";
			return false;
		}
		a_site.id = a_j["id"].get<std::string>();
		if (a_site.id.empty() || a_site.id.find(':') != std::string::npos || a_site.id[0] == '@') {
			a_error = "bad id";
			return false;
		}
		a_site.title = a_j.contains("title") ? TextOf(a_j["title"]) : Web::Text{ a_site.id, {} };
		if (a_j.contains("sub")) a_site.sub = TextOf(a_j["sub"]);
		if (a_j.contains("home") && a_j["home"].is_string()) a_site.home = a_j["home"].get<std::string>();
		if (a_j.contains("icon")) {
			const auto& ic = a_j["icon"];
			if (ic.is_number_integer()) a_site.icon = ic.get<int>();
			else if (ic.is_string()) a_site.icon = int(std::strtol(ic.get<std::string>().c_str(), nullptr, 16));
		}
		for (const auto& [key, pj] : a_j["pages"].items()) {
			Web::Page page;
			if (pj.is_object()) {
				if (pj.contains("title")) page.title = TextOf(pj["title"]);
				if (pj.contains("blocks") && pj["blocks"].is_array()) {
					for (const auto& bj : pj["blocks"]) page.blocks.push_back(BlockOf(bj));
				}
			} else if (pj.is_array()) {  // a page can be just its block list
				for (const auto& bj : pj) page.blocks.push_back(BlockOf(bj));
			}
			a_site.pages[key] = std::move(page);
		}
		if (!a_site.pages.count(a_site.home)) {
			a_error = "no home page \"" + a_site.home + "\"";
			return false;
		}
		return true;
	}

	// ---- built-in sites ----
	// News: live headlines made from the player's quest log (Quests::News), plus columns.
	constexpr const char* kNews = R"JSON({
 "id": "news",
 "title": { "zh": "SSNN 新闻", "en": "SSNN News" },
 "sub": { "zh": "星联新闻网：头条 · 滚动新闻 · 专栏", "en": "Settled Systems News Network: headlines, news, columns" },
 "icon": "E8A5",
 "pages": {
  "home": { "title": { "zh": "SSNN 新闻", "en": "SSNN News" }, "blocks": [
   { "img": "solnet_news.png" },
   { "include": "@ssnn" },
   { "h": { "zh": "专栏", "en": "Columns" } },
   { "link": { "zh": "跃迁驱动保养：出发前的五项检查", "en": "Grav drive care: five checks before you jump" }, "to": "grav",
     "sub": { "zh": "航行", "en": "Travel" } },
   { "link": { "zh": "信用点去哪儿了？星际旅行者的记账法", "en": "Where did the credits go? Bookkeeping for spacers" }, "to": "credits",
     "sub": { "zh": "理财", "en": "Money" } },
   { "link": { "zh": "为什么你的手机在荒野没有信号", "en": "Why your phone has no signal in the wild" }, "to": "wiki:signal",
     "sub": { "zh": "科技", "en": "Tech" } }
  ] },
  "grav": { "title": { "zh": "跃迁驱动保养", "en": "Grav Drive Care" }, "blocks": [
   { "note": { "zh": "星联快讯 · 航行专栏", "en": "Settled News · Travel" } },
   { "p": { "zh": "每一次跃迁都是在时空上打一个小小的褶。驱动状态良好时，乘客几乎感觉不到；状态不好时，你可能会在错误的星系醒来。",
            "en": "Every jump folds a small crease into spacetime. A healthy drive makes it painless; a neglected one may wake you up in the wrong system." } },
   { "h": { "zh": "五项检查", "en": "Five checks" } },
   { "p": { "zh": "一、跃迁燃料是否充足。二、反应堆功率是否分配给了跃迁驱动。三、船体是否完好。四、货舱是否超重。五、船员是否都已登船。",
            "en": "One: enough grav fuel. Two: reactor power routed to the grav drive. Three: hull intact. Four: cargo within limits. Five: the whole crew aboard." } },
   { "p": { "zh": "{name}，你的飞船数据可以在“星系百科 → 我的飞船”实时查看。", "en": "{name}, your ship's live data is on Settled Wiki → My ship." } },
   { "link": { "zh": "查看我的飞船", "en": "Open My ship" }, "to": "wiki:@ship" }
  ] },
  "credits": { "title": { "zh": "信用点去哪儿了？", "en": "Where Did the Credits Go?" }, "blocks": [
   { "note": { "zh": "星联快讯 · 理财专栏", "en": "Settled News · Money" } },
   { "p": { "zh": "弹药、医疗包、船坞维修、前哨站材料……星际旅行者的钱总是悄悄溜走。记账的第一步，是知道自己现在有多少。",
            "en": "Ammo, med packs, shipyard repairs, outpost materials... a spacer's money slips away quietly. Step one of bookkeeping is knowing what you have." } },
   { "kv": [ { "zh": "当前余额", "en": "Balance" }, { "zh": "{credits} 信用点", "en": "{credits} credits" } ] },
   { "p": { "zh": "建议：每次着陆前给自己定一个预算，把多余的战利品卖给商人，而不是全部塞进货舱。",
            "en": "Tip: set a budget before each landing, and sell spare loot to traders instead of filling the cargo hold." } }
  ] }
 }
})JSON";

	// Wiki: live pages about the player, ship and location, plus guides.
	constexpr const char* kWiki = R"JSON({
 "id": "wiki",
 "title": { "zh": "星系百科", "en": "Settled Wiki" },
 "sub": { "zh": "实时数据与旅行指南", "en": "Live data and travel guides" },
 "icon": "E8F1",
 "pages": {
  "home": { "title": { "zh": "星系百科", "en": "Settled Wiki" }, "blocks": [
   { "p": { "zh": "欢迎，{name}。你现在位于 {place}。", "en": "Welcome, {name}. You are at {place}." } },
   { "h": { "zh": "实时数据", "en": "Live data" } },
   { "link": { "zh": "当前位置", "en": "Where am I" }, "to": "@here", "sub": { "zh": "星系、星球、坐标", "en": "System, planet, coordinates" } },
   { "link": { "zh": "我的飞船", "en": "My ship" }, "to": "@ship", "sub": { "zh": "船体、护盾、燃料", "en": "Hull, shields, fuel" } },
   { "link": { "zh": "个人档案", "en": "My profile" }, "to": "@me", "sub": { "zh": "等级、经验、信用点", "en": "Level, XP, credits" } },
   { "h": { "zh": "指南", "en": "Guides" } },
   { "link": { "zh": "星网信号", "en": "SolNet signal" }, "to": "signal" },
   { "link": { "zh": "氧气与负重", "en": "Oxygen and carry weight" }, "to": "o2" },
   { "link": { "zh": "为星网投稿（模组作者）", "en": "Publish on SolNet (mod authors)" }, "to": "dev" }
  ] },
  "signal": { "title": { "zh": "星网信号", "en": "SolNet Signal" }, "blocks": [
   { "p": { "zh": "星网没有覆盖整个星系的基站。你的手机通过两种方式上网：附近人们的设备组成的网络，以及家园飞船的中继。",
            "en": "SolNet has no towers covering whole systems. Your phone gets online two ways: the mesh of devices carried by people nearby, and your home ship's relay." } },
   { "kv": [ { "zh": "城市", "en": "City" }, "●●●●" ] },
   { "kv": [ { "zh": "定居点 / 飞船上", "en": "Settlement / aboard a ship" }, "●●●○" ] },
   { "kv": [ { "zh": "飞船附近（数公里内）", "en": "Near your ship (a few km)" }, "●●○○ – ●○○○" ] },
   { "kv": [ { "zh": "荒野、深处室内", "en": "Wilderness, deep inside" }, { "zh": "无服务", "en": "No service" } ] },
   { "p": { "zh": "没有信号时，你仍然可以看到本次已经打开过的页面（离线缓存），但实时数据不会更新。",
            "en": "Without a signal you can still read pages you opened before (offline cache), but live data stops updating." } }
  ] },
  "o2": { "title": { "zh": "氧气与负重", "en": "Oxygen and Carry Weight" }, "blocks": [
   { "p": { "zh": "奔跑会消耗氧气，氧气耗尽后开始消耗二氧化碳耐受。超重时氧气消耗更快。",
            "en": "Running uses oxygen; once it is gone, CO2 builds up. Being over-encumbered burns oxygen faster." } },
   { "p": { "zh": "把不需要的物品存进飞船货舱，或者交给同伴携带。", "en": "Store what you don't need in the ship's cargo hold, or hand it to a companion." } },
   { "link": { "zh": "查看我的档案", "en": "Open My profile" }, "to": "@me" }
  ] },
  "dev": { "title": { "zh": "为星网投稿", "en": "Publish on SolNet" }, "blocks": [
   { "p": { "zh": "任何人都可以给星网添加网站：在 Data\\SFSE\\Plugins\\PhoneTest\\web\\ 放一个 .json 文件，重启游戏后它会出现在书签里。",
            "en": "Anyone can add a site: put a .json file in Data\\SFSE\\Plugins\\PhoneTest\\web\\ and it shows up in the bookmarks after a game restart." } },
   { "h": { "zh": "文件格式", "en": "Format" } },
   { "p": "{ \"id\": \"mysite\", \"title\": \"...\", \"sub\": \"...\", \"icon\": \"E909\", \"pages\": { \"home\": { \"title\": \"...\", \"blocks\": [ ... ] } } }" },
   { "p": { "zh": "文字可以写成 \"...\"，也可以写成 {\"zh\": \"...\", \"en\": \"...\"}。", "en": "Text is \"...\" or {\"zh\": \"...\", \"en\": \"...\"}." } },
   { "h": { "zh": "内容块", "en": "Blocks" } },
   { "kv": [ "{\"h\": T}", { "zh": "小标题", "en": "heading" } ] },
   { "kv": [ "{\"p\": T}", { "zh": "段落", "en": "paragraph" } ] },
   { "kv": [ "{\"kv\": [T, T]}", { "zh": "名称 / 数值", "en": "label / value" } ] },
   { "kv": [ "{\"link\": T, \"to\": \"page\"}", { "zh": "链接", "en": "link" } ] },
   { "kv": [ "{\"img\": \"a.png\"}", { "zh": "图片", "en": "image" } ] },
   { "kv": [ "{\"note\": T}  {\"hr\": 1}", { "zh": "注释 / 分隔线", "en": "note / rule" } ] },
   { "kv": [ "{\"include\": \"@news\"}", { "zh": "嵌入实时页面", "en": "live page" } ] },
   { "kv": [ "{\"chart\": [1, 2, 3]}", { "zh": "折线图", "en": "line chart" } ] },
   { "h": { "zh": "链接目标", "en": "Link targets" } },
   { "p": { "zh": "\"page\" 本站页面；\"site:page\" 其他网站；\"site:\" 其他网站首页；\"@news\" \"@here\" \"@ship\" \"@me\" \"@bank\" \"@social\" \"@missions\" 实时页面。",
            "en": "\"page\" this site; \"site:page\" another site; \"site:\" its home; \"@news\" \"@here\" \"@ship\" \"@me\" \"@bank\" \"@social\" \"@missions\" live pages." } },
   { "p": { "zh": "\"@buy:0000ABF9:5:400\" 是一件商品：物品 ID、数量、价格（信用点）。打开后显示确认页，付款后送到家园飞船货舱（没有飞船时送到背包）。",
            "en": "\"@buy:0000ABF9:5:400\" sells an item: form ID, count, price in credits. It opens a confirmation page; paid items go to the home ship's cargo hold (or your pack without a ship)." } },
   { "h": { "zh": "变量", "en": "Variables" } },
   { "p": "{{name} {{level} {{credits} {{system} {{planet} {{place} {{date}" }
  ] }
 }
})JSON";


	// Bank: balance history from the credits ledger (Stats::Bank).
	constexpr const char* kBank = R"JSON({
 "id": "bank",
 "title": { "zh": "星际银行", "en": "Stellar Bank" },
 "sub": { "zh": "余额与收支记录", "en": "Balance and transactions" },
 "icon": "E8C7",
 "pages": {
  "home": { "title": { "zh": "星际银行", "en": "Stellar Bank" }, "blocks": [
   { "include": "@bank" },
   { "rule": 1 },
   { "note": { "zh": "记录从你第一次带着手机开始。读取存档时的余额变化不计入收支。", "en": "Records start when you first carry the phone. Balance changes from loading a save are not counted." } }
  ] }
 }
})JSON";

	// Shop: items paid in credits and delivered to the home ship (live pages "@buy" / "@pay", Stats::Shop).
	constexpr const char* kShop = R"JSON({
 "id": "shop",
 "title": { "zh": "星网商城", "en": "SolMart" },
 "sub": { "zh": "下单后送到你的飞船货舱", "en": "Delivered to your ship's cargo hold" },
 "icon": "E7BF",
 "pages": {
  "home": { "title": { "zh": "星网商城", "en": "SolMart" }, "blocks": [
   { "p": { "zh": "你的余额：{credits} 信用点", "en": "Your balance: {credits} credits" } },
   { "h": { "zh": "医疗", "en": "Medical" } },
   { "link": { "zh": "医疗包 ×5", "en": "Med Pack ×5" }, "to": "@buy:0000ABF9:5:400", "sub": { "zh": "400 信用点", "en": "400 credits" } },
   { "link": { "zh": "创伤包 ×3", "en": "Trauma Pack ×3" }, "to": "@buy:0029A847:3:600", "sub": { "zh": "600 信用点", "en": "600 credits" } },
   { "link": { "zh": "急救箱 ×2", "en": "Emergency Kit ×2" }, "to": "@buy:002A9DE8:2:900", "sub": { "zh": "900 信用点", "en": "900 credits" } },
   { "h": { "zh": "飞船", "en": "Ship" } },
   { "link": { "zh": "飞船零件 ×3", "en": "Ship Parts ×3" }, "to": "@buy:0003FB19:3:1200", "sub": { "zh": "1200 信用点", "en": "1200 credits" } },
   { "h": { "zh": "弹药", "en": "Ammo" } },
   { "link": "7.77mm ×100", "to": "@buy:0004AD3E:100:250", "sub": { "zh": "250 信用点", "en": "250 credits" } },
   { "link": "11mm ×100", "to": "@buy:002B5595:100:300", "sub": { "zh": "300 信用点", "en": "300 credits" } },
   { "link": "7.62mm ×100", "to": "@buy:002B558D:100:350", "sub": { "zh": "350 信用点", "en": "350 credits" } },
   { "link": "6.5mm ×100", "to": "@buy:002B5590:100:350", "sub": { "zh": "350 信用点", "en": "350 credits" } },
   { "link": ".45 ×100", "to": "@buy:002B5598:100:300", "sub": { "zh": "300 信用点", "en": "300 credits" } },
   { "link": ".43 Ultramag ×50", "to": "@buy:002B5599:50:450", "sub": { "zh": "450 信用点", "en": "450 credits" } },
   { "link": { "zh": "霰弹 ×50", "en": "Shotgun shells ×50" }, "to": "@buy:000547A1:50:300", "sub": { "zh": "300 信用点", "en": "300 credits" } },
   { "link": "40mm XPL ×10", "to": "@buy:002B5592:10:500", "sub": { "zh": "500 信用点", "en": "500 credits" } },
   { "rule": 1 },
   { "note": { "zh": "确认页会显示游戏里的物品名称。没有家园飞船时，商品直接放进背包。", "en": "The confirmation page shows the item's in-game name. Without a home ship, items go straight into your pack." } }
  ] }
 }
})JSON";

	// Crewline: companions' posts and affinity (Stats::Social).
	constexpr const char* kSocial = R"JSON({
 "id": "social",
 "title": { "zh": "星友圈", "en": "Crewline" },
 "sub": { "zh": "同伴的动态与好感度", "en": "Your companions' posts and affinity" },
 "icon": "E716",
 "pages": {
  "home": { "title": { "zh": "星友圈", "en": "Crewline" }, "blocks": [
   { "include": "@social" }
  ] }
 }
})JSON";

	// Job board: mission-board quests (Quests::Missions).
	constexpr const char* kJobs = R"JSON({
 "id": "jobs",
 "title": { "zh": "任务板", "en": "Job Board" },
 "sub": { "zh": "已接任务与可接任务", "en": "Accepted and open missions" },
 "icon": "E7C1",
 "pages": {
  "home": { "title": { "zh": "任务板", "en": "Job Board" }, "blocks": [
   { "include": "@boards" },
   { "rule": 1 },
   { "note": { "zh": "每个阵营的任务板只列出它自己的任务。打开可接任务可以远程接取，游戏会弹出确认框，接取后自动追踪。", "en": "Each faction's board lists its own missions. Open a mission to accept it remotely; the game asks you to confirm, and the mission is tracked once accepted." } }
  ] }
 }
})JSON";

	std::string g_folder;  // the web folder (UTF-8); built-in sites take their images from it

	void AddBuiltIn(const char* a_json)
	{
		try {
			Web::Site   site;
			std::string error;
			if (SiteOf(json::parse(a_json), site, error)) {
				site.dir = g_folder;
				g_sites.push_back(std::move(site));
			} else {
				Log("web: built-in site: " + error);
			}
		} catch (const std::exception& e) {
			Log(std::string("web: built-in site: ") + e.what());
		}
	}
}

namespace Web
{
	const std::string& Text::Get() const
	{
		if (Lang::English()) return en.empty() ? zh : en;
		return zh.empty() ? en : zh;
	}

	void Load(const char* a_folder, void (*a_log)(const char*))
	{
		g_log = a_log;
		g_sites.clear();
		g_folder = a_folder ? a_folder : "";
		AddBuiltIn(kNews);
		AddBuiltIn(kWiki);
		AddBuiltIn(kBank);
		AddBuiltIn(kShop);
		AddBuiltIn(kSocial);
		AddBuiltIn(kJobs);
		if (!a_folder || !*a_folder) return;
		namespace fs = std::filesystem;
		std::error_code ec;
		std::vector<fs::path> files;
		for (fs::directory_iterator it(fs::path(a_folder), ec), end; !ec && it != end; it.increment(ec)) {
			if (it->is_regular_file(ec) && it->path().extension() == ".json") files.push_back(it->path());
		}
		std::sort(files.begin(), files.end());
		for (const auto& f : files) {
			try {
				std::ifstream in(f, std::ios::binary);
				std::stringstream ss;
				ss << in.rdbuf();
				Site        site;
				std::string error;
				if (!SiteOf(json::parse(ss.str(), nullptr, true, true), site, error)) {
					Log("web: " + f.filename().string() + ": " + error);
					continue;
				}
				const auto u8 = f.parent_path().u8string();
				site.dir.assign(u8.begin(), u8.end());
				const int at = Find(site.id);
				Log("web: site '" + site.id + "' from " + f.filename().string() + (at >= 0 ? " (replaces built-in)" : ""));
				if (at >= 0) g_sites[std::size_t(at)] = std::move(site);
				else g_sites.push_back(std::move(site));
			} catch (const std::exception& e) {
				Log("web: " + f.filename().string() + ": " + e.what());
			}
		}
	}

	const std::vector<Site>& Sites() { return g_sites; }

	int Find(const std::string& a_id)
	{
		for (std::size_t i = 0; i < g_sites.size(); ++i) {
			if (g_sites[i].id == a_id) return int(i);
		}
		return -1;
	}

	std::string Expand(const std::string& a_text, const std::map<std::string, std::string>& a_vars)
	{
		if (a_text.find('{') == std::string::npos) return a_text;
		std::string out;
		out.reserve(a_text.size());
		for (std::size_t i = 0; i < a_text.size();) {
			if (a_text[i] == '{' && i + 1 < a_text.size() && a_text[i + 1] == '{') {  // "{{" = a literal "{"
				out += '{';
				i += 2;
				continue;
			}
			if (a_text[i] == '{') {
				const auto end = a_text.find('}', i + 1);
				if (end != std::string::npos && end - i <= 24) {
					if (auto it = a_vars.find(a_text.substr(i + 1, end - i - 1)); it != a_vars.end()) {
						out += it->second;
						i = end + 1;
						continue;
					}
				}
			}
			out += a_text[i++];
		}
		return out;
	}

	Block Heading(std::string a_text) { return { Kind::kHeading, { std::move(a_text), {} } }; }
	Block Paragraph(std::string a_text) { return { Kind::kParagraph, { std::move(a_text), {} } }; }
	Block Pair(std::string a_label, std::string a_value, float a_fraction)
	{
		return { Kind::kPair, { std::move(a_label), {} }, { std::move(a_value), {} }, {}, a_fraction };
	}
	Block Link(std::string a_text, std::string a_target, std::string a_sub)
	{
		return { Kind::kLink, { std::move(a_text), {} }, { std::move(a_sub), {} }, std::move(a_target) };
	}
	Block Rule() { return { Kind::kRule }; }
	Block Note(std::string a_text) { return { Kind::kNote, { std::move(a_text), {} } }; }
	Block Chart(std::string a_caption, std::vector<float> a_series)
	{
		Block b{ Kind::kChart, { std::move(a_caption), {} } };
		b.series = std::move(a_series);
		return b;
	}
}
