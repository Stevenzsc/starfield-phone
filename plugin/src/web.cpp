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
			for (auto it = a_j.begin(); it != a_j.end(); ++it) {
				if (!it->is_string()) continue;
				if (it.key() == "zh") t.zh = it->get<std::string>();
				else if (it.key() == "en") t.en = it->get<std::string>();
				else t.more.emplace_back(it.key(), it->get<std::string>());
			}
		} else if (a_j.is_number()) {
			t.zh = a_j.dump();
		}
		return t;
	}

	// "size": "s" / "m" / "l" / "xl" or a number (0.7 .. 1.6)
	float SizeOf(const json& a_j)
	{
		const auto it = a_j.find("size");
		if (it == a_j.end()) return 1.0f;
		if (it->is_number()) return std::clamp(it->get<float>(), 0.7f, 1.6f);
		if (!it->is_string()) return 1.0f;
		const auto s = it->get<std::string>();
		return s == "s" ? 0.85f : s == "l" ? 1.2f : s == "xl" ? 1.45f : 1.0f;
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
			b.scale = SizeOf(a_j);
		} else if (auto itr = a_j.find("rich"); itr != a_j.end()) {
			b.kind = Web::Kind::kRich;
			b.text = TextOf(*itr);
			b.scale = SizeOf(a_j);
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
			if (auto ic = a_j.find("icon"); ic != a_j.end()) {
				if (ic->is_number_integer()) b.icon = ic->get<int>();
				else if (ic->is_string()) b.icon = int(std::strtol(ic->get<std::string>().c_str(), nullptr, 16));
			}
			if (auto th = a_j.find("thumb"); th != a_j.end() && th->is_string()) b.thumb = th->get<std::string>();
		} else if (a_j.contains("hr") || a_j.contains("rule")) {
			b.kind = Web::Kind::kRule;
		} else if (auto it5 = a_j.find("img"); it5 != a_j.end() && it5->is_string()) {
			b.kind = Web::Kind::kImage;
			b.target = it5->get<std::string>();
		} else if (auto it6 = a_j.find("note"); it6 != a_j.end()) {
			b.kind = Web::Kind::kNote;
			b.text = TextOf(*it6);
			b.scale = SizeOf(a_j);
		} else if (auto it7 = a_j.find("include"); it7 != a_j.end() && it7->is_string()) {
			b.kind = Web::Kind::kInclude;
			b.target = it7->get<std::string>();
		} else if (auto it8 = a_j.find("chart"); it8 != a_j.end() && it8->is_array()) {
			b.kind = Web::Kind::kChart;
			for (const auto& v : *it8) {
				if (v.is_number()) b.series.push_back(v.get<float>());
			}
			if (auto t = a_j.find("title"); t != a_j.end()) b.text = TextOf(*t);
		} else if (auto it9 = a_j.find("slider"); it9 != a_j.end()) {
			// number picker: { "slider": label, "to": target, "sub": line, "min", "max", "start", "unit" }
			auto num = [&](const char* a_key, int a_default) {
				const auto n = a_j.find(a_key);
				return n != a_j.end() && n->is_number() ? int(n->get<double>()) : a_default;
			};
			const int lo = num("min", 0), hi = std::max(lo, num("max", 100));
			b.kind = Web::Kind::kSlider;
			b.text = TextOf(*it9);
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto sub = a_j.find("sub"); sub != a_j.end()) b.value = TextOf(*sub);
			b.series = { float(lo), float(hi), float(std::clamp(num("start", lo), lo, hi)), float(num("unit", 0)) };
		} else if (auto it10 = a_j.find("toggle"); it10 != a_j.end()) {
			// switch: { "toggle": label, "to": "wifi:{on}", "on": true, "sub": line }
			b.kind = Web::Kind::kToggle;
			b.text = TextOf(*it10);
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto sub = a_j.find("sub"); sub != a_j.end()) b.value = TextOf(*sub);
			const auto on = a_j.find("on");
			b.fraction = on != a_j.end() && ((on->is_boolean() && on->get<bool>()) || (on->is_number() && on->get<double>() != 0)) ? 1.0f : 0.0f;
		} else if (auto it11 = a_j.find("input"); it11 != a_j.end()) {
			// text field: { "input": label, "to": "name", "value": "text", "hint": T, "max": 64 }
			b.kind = Web::Kind::kInput;
			b.text = TextOf(*it11);
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto v = a_j.find("value"); v != a_j.end() && v->is_string()) b.value.zh = v->get<std::string>();
			if (auto h = a_j.find("hint"); h != a_j.end()) b.hint = TextOf(*h);
			const auto mx = a_j.find("max");
			b.series = { float(std::clamp(mx != a_j.end() && mx->is_number() ? int(mx->get<double>()) : 64, 1, 256)) };
		} else if (auto it12 = a_j.find("choice"); it12 != a_j.end() && it12->is_array() && !it12->empty()) {
			// one of: { "choice": [T, T, ...], "to": "tab:{i}", "selected": 0, "label": T, "tabs": true }
			b.kind = Web::Kind::kChoice;
			for (const auto& o : *it12) {
				if (b.options.size() < 6) b.options.push_back(TextOf(o));
			}
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto l = a_j.find("label"); l != a_j.end()) b.text = TextOf(*l);
			const auto sel = a_j.find("selected");
			const auto tabs = a_j.find("tabs");
			b.series = { float(std::clamp(sel != a_j.end() && sel->is_number() ? int(sel->get<double>()) : 0, 0, int(b.options.size()) - 1)),
				tabs != a_j.end() && tabs->is_boolean() && tabs->get<bool>() ? 1.0f : 0.0f };
		} else if (auto it13 = a_j.find("ring"); it13 != a_j.end() && it13->is_number()) {
			// progress ring: { "ring": 0.6, "title": T, "sub": T }
			b.kind = Web::Kind::kRing;
			b.fraction = std::clamp(it13->get<float>(), 0.0f, 1.0f);
			if (auto t = a_j.find("title"); t != a_j.end()) b.text = TextOf(*t);
			if (auto sub = a_j.find("sub"); sub != a_j.end()) b.value = TextOf(*sub);
		} else if (auto it15 = a_j.find("tile"); it15 != a_j.end() && it15->is_string()) {
			// masonry picture: { "tile": "photo.png", "to": target, "on": true, "sub": T }
			b.kind = Web::Kind::kTile;
			b.thumb = it15->get<std::string>();
			if (auto to = a_j.find("to"); to != a_j.end() && to->is_string()) b.target = to->get<std::string>();
			if (auto sub = a_j.find("sub"); sub != a_j.end()) b.value = TextOf(*sub);
			const auto on = a_j.find("on");
			b.fraction = on != a_j.end() && ((on->is_boolean() && on->get<bool>()) || (on->is_number() && on->get<double>() != 0)) ? 1.0f : 0.0f;
			if (auto cols = a_j.find("cols"); cols != a_j.end() && cols->is_number()) b.series = { float(std::clamp(int(cols->get<double>()), 1, 4)) };
		} else if (auto it14 = a_j.find("map"); it14 != a_j.end() && it14->is_array()) {
			// points: { "map": [[x, y, T], ...], "title": T, "img": "background.png" }, x / y 0..1 from the top left
			b.kind = Web::Kind::kMap;
			for (const auto& pt : *it14) {
				if (b.options.size() >= 64 || !pt.is_array() || pt.size() < 2 || !pt[0].is_number() || !pt[1].is_number()) continue;
				b.series.push_back(std::clamp(pt[0].get<float>(), 0.0f, 1.0f));
				b.series.push_back(std::clamp(pt[1].get<float>(), 0.0f, 1.0f));
				b.options.push_back(pt.size() >= 3 ? TextOf(pt[2]) : Web::Text{});
			}
			if (auto t = a_j.find("title"); t != a_j.end()) b.text = TextOf(*t);
			if (auto im = a_j.find("img"); im != a_j.end() && im->is_string()) b.target = im->get<std::string>();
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
 "sub": { "zh": "定居新闻台：头条 · 滚动新闻 · 专栏", "en": "Settled Systems News Network: headlines, news, columns" },
 "icon": "E8A5",
 "pages": {
  "home": { "title": { "zh": "SSNN 新闻", "en": "SSNN News" }, "blocks": [
   { "img": "solnet_news.png" },
   { "include": "@ssnn" },
   { "h": { "zh": "专栏", "en": "Columns" } },
   { "link": { "zh": "重力推动器保养：出发前的五项检查", "en": "Grav drive care: five checks before you jump" }, "to": "grav",
     "sub": { "zh": "航行", "en": "Travel" } },
   { "link": { "zh": "信用币去哪儿了？星际旅行者的记账法", "en": "Where did the credits go? Bookkeeping for spacers" }, "to": "credits",
     "sub": { "zh": "理财", "en": "Money" } },
   { "link": { "zh": "为什么你的手机在荒野没有信号", "en": "Why your phone has no signal in the wild" }, "to": "wiki:signal",
     "sub": { "zh": "科技", "en": "Tech" } }
  ] },
  "grav": { "title": { "zh": "重力推动器保养", "en": "Grav Drive Care" }, "blocks": [
   { "note": { "zh": "定居快讯 · 航行专栏", "en": "Settled News · Travel" } },
   { "p": { "zh": "每一次跃迁都是在时空上打一个小小的褶。驱动状态良好时，乘客几乎感觉不到；状态不好时，你可能会在错误的星系醒来。",
            "en": "Every jump folds a small crease into spacetime. A healthy drive makes it painless; a neglected one may wake you up in the wrong system." } },
   { "h": { "zh": "五项检查", "en": "Five checks" } },
   { "p": { "zh": "一、跃迁燃料是否充足。二、反应堆功率是否分配给了重力推动器。三、船体是否完好。四、货舱是否超重。五、船员是否都已登船。",
            "en": "One: enough grav fuel. Two: reactor power routed to the grav drive. Three: hull intact. Four: cargo within limits. Five: the whole crew aboard." } },
   { "p": { "zh": "{name}，你的飞船数据可以在“星系百科 → 我的飞船”实时查看。", "en": "{name}, your ship's live data is on Settled Wiki → My ship." } },
   { "link": { "zh": "查看我的飞船", "en": "Open My ship" }, "to": "wiki:@ship" }
  ] },
  "credits": { "title": { "zh": "信用币去哪儿了？", "en": "Where Did the Credits Go?" }, "blocks": [
   { "note": { "zh": "定居快讯 · 理财专栏", "en": "Settled News · Money" } },
   { "p": { "zh": "弹药、医疗包、造船厂维修、哨站材料……星际旅行者的钱总是悄悄溜走。记账的第一步，是知道自己现在有多少。",
            "en": "Ammo, med packs, shipyard repairs, outpost materials... a spacer's money slips away quietly. Step one of bookkeeping is knowing what you have." } },
   { "kv": [ { "zh": "当前余额", "en": "Balance" }, { "zh": "{credits} 信用币", "en": "{credits} credits" } ] },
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
   { "link": { "zh": "个人档案", "en": "My profile" }, "to": "@me", "sub": { "zh": "等级、经验、信用币", "en": "Level, XP, credits" } },
   { "h": { "zh": "指南", "en": "Guides" } },
   { "link": { "zh": "星网信号", "en": "SolNet signal" }, "to": "signal" },
   { "link": { "zh": "氧气与负重", "en": "Oxygen and carry weight" }, "to": "o2" },
   { "link": { "zh": "为星网投稿（模组作者）", "en": "Publish on SolNet (mod authors)" }, "to": "dev" }
  ] },
  "signal": { "title": { "zh": "星网信号", "en": "SolNet Signal" }, "blocks": [
   { "p": { "zh": "星网没有覆盖整个星系的基站。你的手机通过三种方式上网：城镇和空间站的网络、附近人们的设备组成的网络，以及家园飞船的中继。",
            "en": "SolNet has no towers covering whole systems. Your phone gets online three ways: the networks of towns and stations, the mesh of devices carried by people nearby, and your home ship's relay." } },
   { "kv": [ { "zh": "城市、城镇", "en": "City, town" }, "{bars:4}" ] },
   { "kv": [ { "zh": "人群中（附近 12 人以上）", "en": "In a crowd (12+ people near)" }, "{bars:4}" ] },
   { "kv": [ { "zh": "空间站 / 飞船上", "en": "Space station / aboard a ship" }, "{bars:3}" ] },
   { "kv": [ { "zh": "哨站、自己的房产", "en": "Outpost, your own home" }, "{bars:2}" ] },
   { "kv": [ { "zh": "飞船附近（800 米内）", "en": "Near your ship (within 800 m)" }, "{bars:3-1}" ] },
   { "kv": [ { "zh": "有人定居的星球，城镇以外", "en": "Settled planet, outside towns" }, "{bars:1}" ] },
   { "kv": [ { "zh": "荒野、深处室内", "en": "Wilderness, deep inside" }, "{bars:0}" ] },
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
   { "p": { "zh": "文字可以写成 \"...\"，也可以写成 {\"zh\": \"...\", \"en\": \"...\", \"ru\": \"...\"}（键是语言代码）。", "en": "Text is \"...\" or {\"zh\": \"...\", \"en\": \"...\", \"ru\": \"...\"} (keys are language codes)." } },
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
   { "p": { "zh": "\"@buy:0000ABF9:5:400\" 是一件商品：物品 ID、数量、价格（信用币）。打开后显示确认页，付款后送到家园飞船货舱（没有飞船时送到背包）。",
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
   { "p": { "zh": "你的余额：{credits} 信用币", "en": "Your balance: {credits} credits" } },
   { "h": { "zh": "医疗", "en": "Medical" } },
   { "link": { "zh": "医疗包 ×5", "en": "Med Pack ×5" }, "to": "@buy:0000ABF9:5:400", "sub": { "zh": "400 信用币", "en": "400 credits" } },
   { "link": { "zh": "创伤包 ×3", "en": "Trauma Pack ×3" }, "to": "@buy:0029A847:3:600", "sub": { "zh": "600 信用币", "en": "600 credits" } },
   { "link": { "zh": "急救包 ×2", "en": "Emergency Kit ×2" }, "to": "@buy:002A9DE8:2:900", "sub": { "zh": "900 信用币", "en": "900 credits" } },
   { "h": { "zh": "飞船", "en": "Ship" } },
   { "link": { "zh": "飞船零件 ×3", "en": "Ship Parts ×3" }, "to": "@buy:0003FB19:3:1200", "sub": { "zh": "1200 信用币", "en": "1200 credits" } },
   { "h": { "zh": "弹药", "en": "Ammo" } },
   { "link": "7.77mm ×100", "to": "@buy:0004AD3E:100:250", "sub": { "zh": "250 信用币", "en": "250 credits" } },
   { "link": "11mm ×100", "to": "@buy:002B5595:100:300", "sub": { "zh": "300 信用币", "en": "300 credits" } },
   { "link": "7.62mm ×100", "to": "@buy:002B558D:100:350", "sub": { "zh": "350 信用币", "en": "350 credits" } },
   { "link": "6.5mm ×100", "to": "@buy:002B5590:100:350", "sub": { "zh": "350 信用币", "en": "350 credits" } },
   { "link": ".45 ×100", "to": "@buy:002B5598:100:300", "sub": { "zh": "300 信用币", "en": "300 credits" } },
   { "link": ".43 Ultramag ×50", "to": "@buy:002B5599:50:450", "sub": { "zh": "450 信用币", "en": "450 credits" } },
   { "link": { "zh": "霰弹 ×50", "en": "Shotgun shells ×50" }, "to": "@buy:000547A1:50:300", "sub": { "zh": "300 信用币", "en": "300 credits" } },
   { "link": "40mm XPL ×10", "to": "@buy:002B5592:10:500", "sub": { "zh": "500 信用币", "en": "500 credits" } },
   { "rule": 1 },
   { "note": { "zh": "确认页会显示游戏里的物品名称。没有家园飞船时，商品直接放进背包。", "en": "The confirmation page shows the item's in-game name. Without a home ship, items go straight into your pack." } }
  ] }
 }
})JSON";

	// Crewline: companions' posts and affinity (Stats::Social).
	constexpr const char* kSocial = R"JSON({
 "id": "social",
 "title": { "zh": "星友圈", "en": "Crewline" },
 "sub": { "zh": "同伴的动态与亲密度", "en": "Your companions' posts and affinity" },
 "icon": "E716",
 "pages": {
  "home": { "title": { "zh": "星友圈", "en": "Crewline" }, "blocks": [
   { "include": "@social" }
  ] }
 }
})JSON";

	// SolNet Search: "#search" opens the on-screen keyboard; results are "@search:<query>" (Net::Search).
	constexpr const char* kSearch = R"JSON({
 "id": "search",
 "title": { "zh": "星搜", "en": "SolSearch" },
 "sub": { "zh": "搜索网页、论坛、邮件和你的物品", "en": "Search pages, the forum, mail and your items" },
 "icon": "E721",
 "pages": {
  "home": { "title": { "zh": "星搜", "en": "SolSearch" }, "blocks": [
   { "link": { "zh": "输入关键词…", "en": "Type to search..." }, "to": "#search", "sub": { "zh": "英文按整词，拼音输全部首字母或完整拼音（如 ylb 或 yiliao = 医疗包）", "en": "Whole English words, or pinyin: all initials or full syllables (ylb or yiliao = 医疗包)" } },
   { "h": { "zh": "热搜榜", "en": "Trending" } },
   { "include": "@trending" }
  ] }
 }
})JSON";

	// Forum: boards and threads written from game events (Net::Forum).
	constexpr const char* kForum = R"JSON({
 "id": "forum",
 "title": { "zh": "星际论坛", "en": "Starboard Forum" },
 "sub": { "zh": "旅行者们的讨论区", "en": "Where spacers talk" },
 "icon": "E8F2",
 "pages": {
  "home": { "title": { "zh": "星际论坛", "en": "Starboard Forum" }, "blocks": [
   { "include": "@forum" }
  ] }
 }
})JSON";

	// Mail (Net::Inbox).
	constexpr const char* kMail = R"JSON({
 "id": "mail",
 "title": { "zh": "星邮", "en": "SolMail" },
 "sub": { "zh": "订单、收据和来信", "en": "Orders, receipts and letters" },
 "icon": "E715",
 "pages": {
  "home": { "title": { "zh": "收件箱", "en": "Inbox" }, "blocks": [
   { "include": "@mail" }
  ] }
 }
})JSON";

	// Second-hand market: sell what the player carries (Stats::Market).
	constexpr const char* kMarket = R"JSON({
 "id": "market",
 "title": { "zh": "二手市场", "en": "Used Market" },
 "sub": { "zh": "把背包里的东西卖给全星系的买家", "en": "Sell what you carry to buyers across the systems" },
 "icon": "E8C8",
 "pages": {
  "home": { "title": { "zh": "二手市场", "en": "Used Market" }, "blocks": [
   { "p": { "zh": "你的余额：{credits} 信用币", "en": "Your balance: {credits} credits" } },
   { "include": "@sell" },
   { "rule": 1 },
   { "note": { "zh": "挂单价和游戏里商店的收购价相同。物品留在背包里，买家在几个小时（游戏时间）内付款时才扣除，信用币自动到账；到时背包里不够，交易失败。可以出售武器、装备、资源、垃圾、杂物、补给和弹药；任务物品和身上穿戴的不会列出。", "en": "Listings are priced like a trader would pay you. Listed items stay in your pack until a buyer pays, within a few in-game hours; if they are gone by then, the sale fails. Weapons, apparel, resources, junk, misc items, aid and ammo can be sold; quest items and what you wear are not listed." } }
  ] }
 }
})JSON";

	// Bounties: crime gold per faction, paid online (Stats::Bounty).
	constexpr const char* kBounty = R"JSON({
 "id": "bounty",
 "title": { "zh": "星联执法", "en": "Settled Systems Law" },
 "sub": { "zh": "通缉查询与在线缴罚款", "en": "Bounty lookup and online fines" },
 "icon": "E83D",
 "pages": {
  "home": { "title": { "zh": "通缉查询", "en": "Bounty Lookup" }, "blocks": [
   { "include": "@bounty" },
   { "rule": 1 },
   { "note": { "zh": "在线缴纳罚款后，相应势力的通缉会被清除，不需要坐牢。赃物不会被没收。", "en": "Paying online clears that faction's bounty without jail. Stolen items are not confiscated." } }
  ] }
 }
})JSON";

	// Planet weather (Stats::Planet).
	constexpr const char* kWeather = R"JSON({
 "id": "weather",
 "title": { "zh": "星球天气", "en": "Planet Weather" },
 "sub": { "zh": "当前星球的环境和预报", "en": "Conditions and forecast where you are" },
 "icon": "E9CA",
 "pages": {
  "home": { "title": { "zh": "星球天气", "en": "Planet Weather" }, "blocks": [
   { "include": "@planet" }
  ] }
 }
})JSON";

	// Real estate (Stats::Homes).
	constexpr const char* kHomes = R"JSON({
 "id": "homes",
 "title": { "zh": "星际地产", "en": "Settled Realty" },
 "sub": { "zh": "可购买的住宅和你的房产", "en": "Homes for sale and the ones you own" },
 "icon": "E80F",
 "pages": {
  "home": { "title": { "zh": "星际地产", "en": "Settled Realty" }, "blocks": [
   { "p": { "zh": "你的余额：{credits} 信用币", "en": "Your balance: {credits} credits" } },
   { "include": "@homes" },
   { "rule": 1 },
   { "note": { "zh": "房屋需要在当地向房东或中介当面购买。持有房门钥匙即视为已拥有。", "en": "Homes are bought in person from the local landlord or agent. Holding the key counts as owning it." } }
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

	// the hidden "ads" site: one page per ad ("0", "1", ...) with its copy and a link to the advertised site
	void AddAdsSite()
	{
		Web::Site site;
		site.id = "ads";
		site.title = { "星网广告", "SolNet Ads" };
		site.icon = 0xE789;
		site.hidden = true;
		site.dir = g_folder;
		const auto& ads = Web::Ads();
		Web::Page   home;
		home.title = site.title;
		for (std::size_t i = 0; i < ads.size(); ++i) {
			const auto& ad = ads[i];
			Web::Page   page;
			page.title = ad.title;
			page.blocks.push_back({ Web::Kind::kNote, { "广告 · 赞助内容", "Ad · Sponsored" } });
			page.blocks.push_back({ Web::Kind::kHeading, ad.title });
			page.blocks.push_back({ Web::Kind::kParagraph, ad.sub });
			for (const auto& par : ad.body) page.blocks.push_back({ Web::Kind::kParagraph, par });
			page.blocks.push_back({ Web::Kind::kRule });
			page.blocks.push_back({ Web::Kind::kLink, ad.action, {}, ad.to });
			site.pages[std::to_string(i)] = std::move(page);
			home.blocks.push_back({ Web::Kind::kLink, ad.title, ad.sub, std::to_string(i) });
		}
		site.pages["home"] = std::move(home);
		g_sites.push_back(std::move(site));
	}
}

namespace Web
{
	const std::string& Text::Get() const
	{
		if (Lang::Chinese()) return zh.empty() ? en : zh;
		if (const auto& code = Lang::Code(); code != "en") {
			for (const auto& [c, t] : more) {
				if (c == code) return t;
			}
			// by the Chinese text; text that has only English (a mod's own) by that
			if (const auto* s = Lang::Find(zh.empty() ? en : zh); s && !(zh.empty() && en.empty())) return *s;
		}
		return en.empty() ? zh : en;
	}

	void Load(const char* a_folder, void (*a_log)(const char*))
	{
		g_log = a_log;
		g_sites.clear();
		g_folder = a_folder ? a_folder : "";
		AddBuiltIn(kSearch);
		AddBuiltIn(kNews);
		AddBuiltIn(kMail);
		AddBuiltIn(kForum);
		AddBuiltIn(kWiki);
		AddBuiltIn(kBank);
		AddBuiltIn(kShop);
		AddBuiltIn(kSocial);
		AddBuiltIn(kMarket);
		AddBuiltIn(kBounty);
		AddBuiltIn(kWeather);
		AddBuiltIn(kHomes);
		AddAdsSite();
		if (!a_folder || !*a_folder) return;
		namespace fs = std::filesystem;
		std::error_code ec;
		std::vector<fs::path> files;
		for (fs::directory_iterator it(fs::path(a_folder), ec), end; !ec && it != end; it.increment(ec)) {
			if (it->is_regular_file(ec) && it->path().extension() == ".json") files.push_back(it->path());
		}
		std::sort(files.begin(), files.end());
		for (const auto& f : files) {
			// the file name as UTF-8 (path::string() throws for characters outside the system code page)
			const auto        nameU8 = f.filename().u8string();
			const std::string name(nameU8.begin(), nameU8.end());
			try {
				std::ifstream in(f, std::ios::binary);
				std::stringstream ss;
				ss << in.rdbuf();
				Site        site;
				std::string error;
				if (!SiteOf(json::parse(ss.str(), nullptr, true, true), site, error)) {
					Log("web: " + name + ": " + error);
					continue;
				}
				const auto u8 = f.parent_path().u8string();
				site.dir.assign(u8.begin(), u8.end());
				const int at = Find(site.id);
				Log("web: site '" + site.id + "' from " + name + (at >= 0 ? " (replaces built-in)" : ""));
				if (at >= 0) g_sites[std::size_t(at)] = std::move(site);
				else g_sites.push_back(std::move(site));
			} catch (const std::exception& e) {
				Log("web: " + name + ": " + e.what());
			}
		}
	}

	const std::vector<Ad>& Ads()
	{
		static const std::vector<Ad> ads = [] {
			std::vector<Ad> v = {
				{ { "Oishi 拉面：深夜也营业", "Oishi Noodles: open late" }, { "霓虹城和新亚特兰蒂斯城均有门店", "In Neon and New Atlantis" },
					{ { "跑完一趟货，最想吃的是什么？一碗热汤面。Oishi 的汤底每天现熬十二小时，面条在店里手工拉制。",
						  "Back from a cargo run, what do you want most? A hot bowl of noodles. Oishi simmers its broth for twelve hours a day and pulls the noodles by hand." },
						{ "霓虹城的 Oishi 二十四小时营业，新亚特兰蒂斯城的门店营业到午夜。出示星联驾照，第二碗半价。",
						  "Oishi in Neon never closes; the New Atlantis shop stays open until midnight. Show your pilot's licence for half off a second bowl." } },
					{ "在星搜里查找门店", "Find a shop on SolSearch" }, "search:@search:oishi" },
				{ { "环宇新星：为探索而造", "Nova Galactic: built to explore" }, { "新船体现已上市，去造船厂看看", "New hulls now at your shipyard" },
					{ { "环宇新星的船体从月面造船厂出厂，每一块装甲板都经过真空测试。我们不造最快的船，我们造能把你带回家的船。",
						  "Nova Galactic hulls leave our lunar yards vacuum-tested plate by plate. We don't build the fastest ships. We build the ones that bring you home." },
						{ "新款驾驶舱和居住舱已在各大造船厂上架。来星际论坛的飞船版看看船长们的真实评价。",
						  "New cockpits and habs are at every major shipyard. See what real captains say on the forum's ships board." } },
					{ "去飞船版看看", "Visit the ships board" }, "forum:@board:ships" },
				{ { "太阳航宇：更远，更快", "Taiyo Astroneering: further, faster" }, { "重力推动器限时九折", "Grav drives 10% off for a limited time" },
					{ { "太阳航宇重力推动器：同样的燃料，多跳一个星系。龙神集团工程师推荐的长途航线首选。",
						  "Taiyo grav drives: the same fuel, one more system per jump. The long-haul choice of Ryujin engineers." },
						{ "限时九折，在任何造船厂的改装台都能安装。补给和零件可以在星网商城下单，直接送到货舱。",
						  "10% off for a limited time, fitted at any shipyard. Order supplies and parts on SolMart, delivered to your hold." } },
					{ "去星网商城", "Go to SolMart" }, "shop:" },
				{ { "火卫二造船厂：军规品质", "Deimos Staryard: military grade" }, { "火星原厂零件", "Factory parts from Mars" },
					{ { "联合殖民地舰队用的是什么，你也可以用。火卫二造船厂 的护盾和武器模块全部在火星原厂生产，十年质保。",
						  "What the UC fleet flies, you can fly. Every Deimos shield and weapon module is made in our Mars plant, with a ten-year warranty." },
						{ "火卫二造船厂位于火星轨道，营业时间与联合殖民地标准时间一致。",
						  "Deimos Staryard orbits Mars and keeps UC standard hours." } },
					{ "看看船长们怎么说", "See what captains say" }, "forum:@board:ships" },
				{ { "斯特劳艾克伦集团：奢华之选", "Stroud-Eklund: the luxury choice" }, { "你的下一艘船，应该更舒适", "Your next ship should be comfier" },
					{ { "真皮座椅，静音推进器，宽敞的船员舱。斯特劳艾克伦集团相信，星辰之间的旅程也可以很舒服。",
						  "Leather seats, quiet thrusters, roomy crew quarters. Stroud-Eklund believes a trip between the stars can be comfortable." },
						{ "新亚特兰蒂斯城展厅现已开放预约试驾。",
						  "Test flights can now be booked at our New Atlantis showroom." } },
					{ "去飞船版看看", "Visit the ships board" }, "forum:@board:ships" },
				{ { "星际地产：在城市里安个家", "Settled Realty: a home in the city" }, { "新亚特兰蒂斯城、阿基拉城、霓虹城房源", "Listings in New Atlantis, Akila City, Neon" },
					{ { "在飞船上睡久了，想要一扇能看到城市的窗吗？星际地产整理了新亚特兰蒂斯城、阿基拉城和霓虹城的在售房源。",
						  "Tired of sleeping on your ship? Want a window over a city? Settled Realty lists homes for sale in New Atlantis, Akila City and Neon." },
						{ "从霓虹城的胶囊公寓到阿基拉城的独栋住宅，价格和地点一目了然。",
						  "From Neon sleepcrates to houses in Akila, see every price and place at a glance." } },
					{ "查看房源", "See the listings" }, "homes:" },
				{ { "货舱太满？挂到二手市场", "Hold too full? List it on the market" }, { "按商店收购价，几小时内成交", "Trader prices, sold within hours" },
					{ { "背包里的资源、武器和杂物，不用跑到商店也能卖。挂单价和商店收购价一样，你的商贸技能同样有效。",
						  "Sell the resources, weapons and odds and ends in your pack without finding a trader. Listings pay what a trader would, Commerce skill included." },
						{ "挂出后买家会在几个小时（游戏时间）内付款，信用币自动到账。成交前随时可以撤回。",
						  "A buyer pays within a few in-game hours and the credits arrive by themselves. Withdraw any time before it sells." } },
					{ "去二手市场", "Go to the Used Market" }, "market:" },
				{ { "海神叉豪华造船厂", "Trident Luxury Lines" }, { "在星辰间度个假", "A holiday among the stars" },
					{ { "海神叉的星际邮轮带你游览殖民地最美的风景：从天堂乐园的海滩到木卫二的冰原。",
						  "Trident's star liners take you to the colonies' finest views, from the beaches of Paradiso to the ice of Europa." },
						{ "出发前查一下目的地的天气和环境，旅途会更愉快。",
						  "Check the weather where you're going before you leave; the trip will be all the better for it." } },
					{ "查看星球天气", "Check planet weather" }, "weather:" },
				{ { "块餐：一块就够", "Chunks: one is enough" }, { "营养均衡，形状可疑", "Balanced nutrition, questionable shape" },
					{ { "块餐把一顿饭的营养压缩成一块。早餐味、午餐味、晚餐味，还有神秘的“混合味”。",
						  "Chunks packs a whole meal into one block. Breakfast flavour, lunch flavour, dinner flavour, and the mysterious \"mixed\"." },
						{ "不好看，但能填饱肚子。星网商城有售医疗包和补给。",
						  "Not pretty, but filling. SolMart stocks med packs and supplies." } },
					{ "去星网商城", "Go to SolMart" }, "shop:" },
				{ { "星联执法提醒您", "A message from Settled Systems Law" }, { "有通缉？在线缴罚款，免坐牢", "Wanted? Pay online, skip jail" },
					{ { "一时冲动留下了案底？不用等到被保安拦下。星联执法支持在线查询通缉并缴纳罚款。",
						  "A moment of weakness on your record? Don't wait for security to stop you. Look up and pay your bounties online." },
						{ "缴清罚款后通缉即刻清除，不需要坐牢。",
						  "Once the fine is paid the bounty is cleared at once. No jail time." } },
					{ "查询通缉", "Look up bounties" }, "bounty:" },
				{ { "船型亮船体清洗：2468:SHIPSHAPE", "Shipshape Hull Wash: 2468:SHIPSHAPE" }, { "洗左舷，送右舷", "Wash port, get starboard free" },
					{ { "陨石坑、烧蚀痕、不明黏液，一次搞定。两位资深技师，三十年经验（合计）。", "Micrometeorites, scorch marks, unidentified slime, all gone in one go. Two senior technicians with thirty years of experience between them." },
						{ "请注意：本公司不再清洗正在移动的飞船。", "Please note that we no longer wash ships in motion." } },
					{ "拨打这个号码", "Call this number" }, "app:dial/wash" },
				{ { "每日星象热线：5550:STARSIGN", "Daily Star Sign line: 5550:STARSIGN" }, { "群星知道，但不解释", "The stars know. They won't explain" },
					{ { "今天宜跳跃，还是宜落地？拨打之前别起飞。", "Is today a day for jumping or for landing? Call before you take off." },
						{ "录音服务，全星系可用。结果不作为飞行计划依据。", "A recorded service, available in every system. Not to be used as a flight plan." } },
					{ "拨打这个号码", "Call this number" }, "app:dial/stars" },
				{ { "咖啡师科学学院：致电 CAFFIEND", "Barista Sciences Institute: call CAFFIEND" }, { "一份香气扑鼻的事业", "A career with an aroma" },
					{ { "厌倦了枪林弹雨？改学奶泡吧。保证安置，全额还清学费（详见条款）。", "Tired of being shot at? Learn to foam milk. Placement guaranteed, full tuition payoff (terms apply)." },
						{ "号码里没有数字？按键上有字母：CAFF 就是 2233。", "No digits in the number? The keys have letters: CAFF is 2233." } },
					{ "拨打这个号码", "Call this number" }, "app:dial/bsi" },
				{ { "精英美食配送小队：7359:PIZZA", "Elite Cuisine Delivery Squad: 7359:PIZZA" }, { "披萨不会自己穿过火线", "Pizza won't cross the line of fire by itself" },
					{ { "我们送到你的飞船，无论它停在哪儿，无论谁在开枪。", "We deliver to your ship, wherever it's parked, and whoever is shooting." },
						{ "小队正在招募，也接受多余的信用币。", "The squad is recruiting. Spare credits are welcome too." } },
					{ "拨打这个号码", "Call this number" }, "app:dial/pizza" },
			};
			for (std::size_t i = 0; i < v.size(); ++i) v[i].target = "ads:" + std::to_string(i);
			return v;
		}();
		return ads;
	}

	const std::vector<Site>& Sites() { return g_sites; }

	bool ParsePage(const std::string& a_json, Page& a_page, PageExtra& a_extra, std::string& a_error)
	{
		const json j = json::parse(a_json, nullptr, false);
		if (j.is_discarded()) {
			a_error = "not valid JSON";
			return false;
		}
		const json* blocks = &j;
		Page        page;
		PageExtra   extra;
		if (j.is_object()) {
			if (auto it = j.find("title"); it != j.end()) page.title = TextOf(*it);
			if (auto it = j.find("id"); it != j.end() && it->is_string()) extra.id = it->get<std::string>();
			if (auto it = j.find("back"); it != j.end() && it->is_string()) extra.back = it->get<std::string>();
			if (auto it = j.find("canvas"); it != j.end() && it->is_string()) extra.canvas = it->get<std::string>();
			if (auto it = j.find("prompts"); it != j.end() && it->is_array()) {
				for (const auto& p : *it) {
					if (extra.prompts.size() < 4 && p.is_array() && p.size() >= 2 && p[0].is_string()) extra.prompts.push_back({ p[0].get<std::string>(), TextOf(p[1]) });
				}
			}
			if (auto it = j.find("anim"); it != j.end() && it->is_string()) {
				const auto a = it->get<std::string>();
				extra.anim = a == "push" ? 1 : a == "pop" ? -1 : 0;
			}
			static const json kNoBlocks = json::array();
			const auto        it = j.find("blocks");
			if (it != j.end() && it->is_array()) {
				blocks = &*it;
			} else if (!extra.canvas.empty() && it == j.end()) {
				blocks = &kNoBlocks;  // a canvas page needs no blocks
			} else {
				a_error = "needs \"blocks\" (array)";
				return false;
			}
		} else if (!j.is_array()) {
			a_error = "needs an object with \"blocks\", or a block array";
			return false;
		}
		for (const auto& bj : *blocks) {
			auto b = BlockOf(bj);
			if (b.kind == Kind::kInclude) continue;  // live pages are the browser's
			page.blocks.push_back(std::move(b));
		}
		a_page = std::move(page);
		a_extra = std::move(extra);
		return true;
	}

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

	Block Slider(std::string a_label, std::string a_target, std::string a_sub, int a_min, int a_max, int a_start, int a_unit)
	{
		Block b{ Kind::kSlider, { std::move(a_label), {} }, { std::move(a_sub), {} }, std::move(a_target) };
		a_max = std::max(a_min, a_max);
		b.series = { float(a_min), float(a_max), float(std::clamp(a_start, a_min, a_max)), float(a_unit) };
		return b;
	}

	std::string SliderText(const std::string& a_text, int a_n, int a_unit)
	{
		std::string out = a_text;
		auto        put = [&](const std::string& a_key, const std::string& a_value) {
			for (auto at = out.find(a_key); at != std::string::npos; at = out.find(a_key, at + a_value.size())) out.replace(at, a_key.size(), a_value);
		};
		put("{n}", std::to_string(a_n));
		put("{total}", std::to_string(static_cast<long long>(a_n) * a_unit));
		return out;
	}
}
