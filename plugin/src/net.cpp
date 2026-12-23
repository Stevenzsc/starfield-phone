// SolNet forum, mailbox and search (see net.h).

#include "net.h"
#include "lang.h"

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <utility>

namespace
{
	void (*g_log)(const char*) = nullptr;
	void Log(const std::string& a_text)
	{
		if (g_log) g_log(a_text.c_str());
	}

	// text in both languages
	struct T
	{
		const char* zh;
		const char* en;
	};
	const char* L(const T& a_t) { return Lang::Pick(a_t.zh, a_t.en); }

	std::string Fill(std::string a_text, std::initializer_list<std::pair<const char*, std::string>> a_vars)
	{
		for (const auto& [key, value] : a_vars) {
			const std::string k = std::string("{") + key + "}";
			for (std::size_t at = a_text.find(k); at != std::string::npos; at = a_text.find(k, at + value.size())) {
				a_text.replace(at, k.size(), value);
			}
		}
		return a_text;
	}

	std::uint64_t Mix(std::uint64_t a_a, std::uint64_t a_b)
	{
		std::uint64_t x = a_a * 0x9E3779B97F4A7C15ull ^ (a_b + 0x632BE59BD9B4E019ull);
		x ^= x >> 31;
		x *= 0xBF58476D1CE4E5B9ull;
		x ^= x >> 29;
		return x;
	}

	std::uint64_t Hash(const std::string& a_s)
	{
		std::uint64_t h = 1469598103934665603ull;
		for (const unsigned char ch : a_s) h = (h ^ ch) * 1099511628211ull;
		return h;
	}

	// ---- forum ----
	struct BoardDef
	{
		const char* id;
		T           name, sub;
	};
	constexpr BoardDef kBoards[] = {
		{ "news", { "新闻讨论", "News talk" }, { "SSNN 报道和各地传闻", "SSNN stories and rumours" } },
		{ "explore", { "探索与旅行", "Exploration" }, { "星球、城市、景点和生存技巧", "Planets, cities, sights and survival tips" } },
		{ "jobs", { "任务与委托", "Jobs & contracts" }, { "委托、悬赏和任务求助", "Contracts, bounties and quest help" } },
		{ "ships", { "飞船与改装", "Ships & mods" }, { "造船厂、零件和配装", "Shipyards, parts and builds" } },
		{ "trade", { "交易", "Trading" }, { "买卖、行情和砍价", "Buying, selling and prices" } },
		{ "talk", { "闲聊", "Off-topic" }, { "什么都能聊", "Anything goes" } },
	};

	struct StaticThread
	{
		const char*    board;
		T              title, body;
		std::vector<T> replies;
		int            likes;
		T              link{};            // a link under the post (target to)
		const char*    to = nullptr;
		bool           hot = false;       // also listed on the forum's front page
	};
	const std::vector<StaticThread>& Statics()
	{
		static const std::vector<StaticThread> t = {
			{ "talk", { "【置顶】论坛规则（发帖前必读）", "[Pinned] Forum rules (read before posting)" },
				{ "1. 不要发布飞船注册码。2. 不要在交易区卖违禁品，执法部门也在看。3. 吵架请去私信。4. 新人提问请先用星搜。",
					"1. Don't post ship registration codes. 2. No contraband in Trading; the authorities read this too. 3. Take fights to DMs. 4. New here? Try SolNet Search first." },
				{ { "收到。", "Got it." }, { "第二条是认真的吗？", "Is rule 2 serious?" }, { "是认真的。", "It is." } }, 412 },
			{ "ships", { "新手第一艘船：先升级什么？", "First ship: what to upgrade first?" },
				{ "刚攒了点钱，想改一下船。护盾、引擎还是货舱？", "Saved up a bit and want to improve my ship. Shields, engines or cargo?" },
				{ { "护盾。活下来才能谈别的。", "Shields. You need to survive first." },
					{ "货舱。钱是赚出来的。", "Cargo. Money comes from hauling." },
					{ "重力推动器！跳得远才能去好地方。", "Grav drive! Range takes you to the good places." },
					{ "先把反应堆功率分配搞明白。", "Learn reactor power allocation first." } }, 233 },
			{ "ships", { "有人在霓虹城的造船厂改过船吗？", "Anyone modded a ship at the Neon shipyard?" },
				{ "听说那边零件便宜，但是质量……", "I hear parts are cheap there, but the quality..." },
				{ { "便宜没好货。", "You get what you pay for." }, { "我在那装的引擎用了三年。", "My engine from there lasted three years." },
					{ "价格还行，排队太久。", "Prices are fine, the queue is not." } }, 58 },
			{ "explore", { "哪个星球的日落最好看？", "Which planet has the best sunsets?" },
				{ "收集一下大家拍的日落，我先来：杰米森星的海边。", "Let's collect sunsets. I'll start: the coast on Jemison." },
				{ { "阿基拉星的平原，没有之一。", "The plains of Akila. No contest." },
					{ "在没有大气的卫星上看恒星升起也很震撼。", "A star rising over an airless moon is something too." },
					{ "我在气态巨行星旁边的卫星上拍过，绝了。", "Shot one on a moon of a gas giant. Unreal." } }, 187 },
			{ "explore", { "氧气总是不够用怎么办？", "Always running out of oxygen?" },
				{ "跑两步就喘，是我体质太差吗？", "A few steps and I'm out of breath. Is it me?" },
				{ { "货物太重了吧，看看负重。", "You're probably over-encumbered." },
					{ "练一下体能技能。", "Train the fitness skill." }, { "少跑多走，或者别背那么多石头。", "Walk more, run less, and stop carrying rocks." } }, 96 },
			{ "jobs", { "任务板上的委托靠谱吗？", "Are the mission board contracts legit?" },
				{ "报酬看着不错，但总觉得有坑。", "The pay looks good, but something feels off." },
				{ { "运货的最稳。", "Cargo runs are the safest." }, { "清剿海盗的报酬高，但要带好医疗包。", "Pirate clearing pays well. Bring med packs." },
					{ "用手机的任务板可以远程接，太方便了。", "You can accept them remotely from the phone's job board. So handy." } }, 141 },
			{ "trade", { "资源价格行情帖（每日更新）", "Resource price thread (updated daily)" },
				{ "铁和铝还是老价格，稀有资源在涨。卖东西之前先来看看。", "Iron and aluminium are flat; rare resources are rising. Check here before you sell." },
				{ { "二手市场要等几个小时才成交，急用钱就别指望了。", "The market takes hours to sell. No good if you need cash now." },
					{ "但是不用找商人，躺着就能卖。", "But you don't have to find a trader. Sell from your bunk." },
					{ "商人的钱是有限的，二手市场不限。", "Traders run out of credits; the market doesn't." } }, 75 },
			{ "trade", { "求购：任何能修重力推动器的零件", "WTB: anything that fixes a grav drive" },
				{ "价格好商量，私信我。", "Price negotiable, DM me." }, { { "顶。", "Bump." }, { "你确定不是被骗了？", "Sure you're not being scammed?" } }, 12 },
			{ "news", { "SSNN 的主播是真人吗？", "Are the SSNN anchors real people?" },
				{ "声音太完美了，我怀疑是合成的。", "The voices are too perfect. I suspect they're synthetic." },
				{ { "是真人，我在新亚特兰蒂斯城见过。", "They're real. Saw one in New Atlantis." }, { "谁在乎，新闻是真的就行。", "Who cares, as long as the news is true." } }, 64 },
			{ "talk", { "你们手机都装了什么应用？", "What apps do you have on your phone?" },
				{ "我主要用星网和相机，偶尔听听歌。", "Mostly SolNet and the camera, sometimes music." },
				{ { "二手市场，一天看八遍。", "The second-hand market. Eight times a day." }, { "星友圈，看同伴吐槽我。", "Crewline, to read my crew complaining about me." },
					{ "扫描仪，安全第一。", "Scanner. Safety first." } }, 120 },
			{ "talk", { "大家最想去哪个星系度假？", "Where would you go on holiday?" },
				{ "预算有限，但想去个安静的地方。", "Limited budget, but I want somewhere quiet." },
				{ { "天堂乐园，度假村就是为这个造的。", "Paradiso. The resort is made for it." }, { "随便找颗没人的星球，搭个哨站。", "Any empty planet. Build an outpost." } }, 88 },
			{ "jobs", { "通缉金怎么消？", "How do I clear a bounty?" },
				{ "不小心在城里拔枪了，现在到处被追。", "Drew a weapon in town by accident and now everyone's after me." },
				{ { "星联执法的网站可以在线缴罚款。", "The Settled Systems Law site lets you pay fines online." },
					{ "去自首，或者躲远一点。", "Turn yourself in, or stay far away." }, { "网上缴最省事，不用坐牢。", "Paying online is easiest. No jail." } }, 203 },
			// the hidden dice app (apps/dice.cpp): its only way in. New threads go after it, so all keep their "@thread:s<n>"
			{ "talk", { "Starfield首家线上赌场上线啦！性感荷官在线发牌。", "The Settled Systems' first online casino is live! A gorgeous dealer at your table." },
				{ "「星河骰宝」开张了：押大押小，信用币直接下注，荷官小姐姐全程在线摇骰子，还会陪你聊天。手机点下面的链接就能装上。",
					"Starlight Sic Bo is open: bet Big or Small with your credits, a lovely dealer shakes the dice live and chats with you. Tap the link below to install it on your phone." },
				{ { "真的假的？", "Is this for real?" }, { "我昨天赢了五千信用币！", "I won five thousand credits yesterday!" },
					{ "荷官小姐姐好看是好看，就是太会说话，钱全没了。", "The dealer is gorgeous, and so smooth with words. My credits are all gone." },
					{ "星联执法部门知道这个吗……", "Does Settled Systems law enforcement know about this..." },
					{ "小赌怡情，量力而行。", "A little bet is fun. Know your limits." } },
				666, { "安装「星河骰宝」", "Install Starlight Sic Bo" }, "app:dice", true },
			// phone numbers (dial.h); after the dice thread for the same reason: only add at the end
			{ "jobs", { "雇佣兵推荐：1957:PDIN", "Merc for hire: 1957:PDIN" },
				{ "新亚特兰蒂斯城一块白板上贴着字条：“受雇佣兵。有枪，肯出远门。SSCOM 1957:PDIN。”有人打过吗？", "There's a note on a whiteboard in New Atlantis: \"Merc for hire. Have gun, will travel. SSCOM 1957:PDIN.\" Anyone called him?" },
				{ { "打过。他先问我是不是要讨债，我说不是，他听起来挺高兴。", "I did. He asked if it was debt collecting. I said no, and he sounded pleased." },
					{ "他在杰米森星和火星之间跑。隔着星系打不通，光都没那么快。", "He works between Jemison and Mars. You can't reach him from another system; not even light is that quick." },
					{ "我表哥请他看过农场。付的是土豆。", "My cousin hired him to watch a farm. Paid him in potatoes." } },
				173, { "拨打这个号码", "Call this number" }, "app:dial/pdin" },
			{ "talk", { "【寻物】玫瑰金骷髅耳环，请联系 7312:SVER", "[Lost] Rose gold skull earring, please call 7312:SVER" },
				{ "在新亚特兰蒂斯城丢了一只耳环：玫瑰金，中间一颗合成蓝宝石。不值钱，但对我很重要。", "I lost an earring in New Atlantis: rose gold, with a synthetic sapphire in the centre. It isn't worth much, but it means a lot to me." },
				{ { "顶上去，希望能找到。", "Bumping this. Hope you find it." },
					{ "问过捷运的失物招领处了吗？", "Have you asked the NAT lost and found?" },
					{ "小心骗子。先问清楚特征再给钱。", "Watch out for scammers. Ask for details before you pay anyone." } },
				241, { "拨打这个号码", "Call this number" }, "app:dial/sver" },
			{ "talk", { "殖民地战争支援团队：3010:HELPISHERE", "Colony War support group: 3010:HELPISHERE" },
				{ "免费，保密。联殖的、自由星的，都可以来。不想说话也可以打，她们会陪你安静一会儿。", "Free and confidential. UC or Freestar, everybody's welcome. You can call even if you don't want to talk; they'll sit quietly with you." },
				{ { "去年打过。现在每周去一次。谢谢发帖。", "I called last year. I go every week now. Thanks for posting this." },
					{ "咖啡很难喝，人很好。", "The coffee's awful. The people aren't." },
					{ "杰米森星、阿基拉星和火星都有人接。", "They answer on Jemison, Akila and Mars." } },
				388, { "拨打这个号码", "Call this number" }, "app:dial/help" },
			{ "explore", { "杰米森星是平的。证据请致电 1100:ICEWALLED", "Jemison is flat. For proof, call 1100:ICEWALLED" },
				{ "平坦杰米森协会诚邀有识之士。放飞思想！诚心者请致电。", "The Flat Jemison Society welcomes thinking people. Free your mind! Serious inquiries only." },
				{ { "我昨天刚绕着它飞了三圈。", "I flew round it three times yesterday." },
					{ "“绕着”。你听听你自己说的话。——B.T.", "\"Round it.\" Listen to yourself. - B.T." },
					{ "打了，聊了半小时，没被说服，但是很开心。", "I called. Half an hour. I'm not convinced, but I had a lovely time." } },
				97, { "拨打这个号码", "Call this number" }, "app:dial/flat" },
			{ "trade", { "新开的外卖小队，会送到飞船：7359:PIZZA", "New delivery squad, they come to your ship: 7359:PIZZA" },
				{ "自称“精英美食配送小队”，还说有多余的信用币就支持一下。有人收到过披萨吗？", "They call themselves the elite Cuisine Delivery Squad, and ask for spare credits. Has anyone actually received a pizza?" },
				{ { "我点了，他说正在“执行任务”。", "I ordered. He said he was \"on a mission.\"" },
					{ "队长接的电话。我怀疑只有队长。", "The captain picked up. I suspect there's only the captain." },
					{ "他是我儿子，请大家多多支持。", "That's my son. Please order something." } },
				156, { "拨打这个号码", "Call this number" }, "app:dial/pizza" },
			{ "jobs", { "咖啡师科学学院靠谱吗？电话是 CAFFIEND", "Is the Barista Sciences Institute legit? The number is CAFFIEND" },
				{ "广告说保证安置到地球经典咖啡，还有“全额还清学费”。号码里没有数字，怎么拨？", "The ad promises placement at TerraBrew and \"full tuition payoff.\" The number has no digits in it. How do I even dial it?" },
				{ { "看拨号盘上的字母：C、A、F、F 就是 2233。", "Look at the letters on the keys: C, A, F, F is 2233." },
					{ "教授讲了二十分钟牛奶。我居然听完了。", "The professor talked about milk for twenty minutes. I stayed for all of it." },
					{ "“安置”和“雇用”不是一个词，朋友们。", "\"Placement\" and \"employment\" are different words, friends." } },
				64, { "拨打这个号码", "Call this number" }, "app:dial/bsi" },
			{ "news", { "RE-939 星际站遇袭，官方有说法吗？", "Starstation RE-939 was attacked. Any official word?" },
				{ "名片上行政官的号码是 1327:HCHA。我姐夫在那里工作过，想问问情况。", "The administrator's card says 1327:HCHA. My brother-in-law used to work there, and I'd like to ask what happened." },
				{ { "是她的助理接的。很客气，听起来几天没睡了。", "Her assistant answers. Very polite. Sounds like he hasn't slept in days." },
					{ "办公室在新亚特兰蒂斯城，要在杰米森星附近才打得通。", "The office is in New Atlantis. You have to be near Jemison to get through." },
					{ "愿逝者安息。", "Rest in peace, all of them." } },
				129, { "拨打这个号码", "Call this number" }, "app:dial/hcha" },
			{ "trade", { "矿业公司订货电话：3974:CMSTFE13、3974:CMSTW5、2535:SSMST227", "Mining company order lines: 3974:CMSTFE13, 3974:CMSTW5, 2535:SSMST227" },
				{ "在一张旧货单上看到的。前两个是联合采矿公司，铁和钨。第三个是六姐妹。都在火星上。", "Found them on an old shipping order. The first two are Consolidated Mining, iron and tungsten. The third is Six Sisters. All on Mars." },
				{ { "铁矿那边是真人，叫格蕾塔。人不错。", "Iron is a real person, Greta. She's nice." },
					{ "钨矿那边是机器。我前面还有四百零二位。", "Tungsten is a machine. There are four hundred and two callers ahead of me." },
					{ "六姐妹那位勘测员跟我聊了一小时石头。我是打去卖保险的。", "The surveyor at Six Sisters talked rocks with me for an hour. I was calling to sell insurance." } },
				52, { "打开拨号盘", "Open the dial pad" }, "app:dial/" },
			{ "talk", { "好玩的热线号码合集", "Fun numbers to call: a collection" },
				{ "每日星象 5550:STARSIGN，走失宠物 4141:LOSTPAWS，船体清洗 2468:SHIPSHAPE。都是录音，在哪儿都能打通。", "Daily star sign 5550:STARSIGN, lost pets 4141:LOSTPAWS, hull wash 2468:SHIPSHAPE. All recordings, so they work anywhere." },
				{ { "星象说我背的东西太多。它怎么知道的？", "My star sign said I carry too much. How did it know?" },
					{ "走失宠物那条，请务必听到猫的那段。", "On the lost pets line, make sure you hear the one about the cat." },
					{ "拨号盘在手机的联系人里，输四位数字就行，字母会自己出来。", "The dial pad is in the phone's Contacts. Four digits are enough; the letters come up by themselves." } },
				205, { "打开拨号盘", "Open the dial pad" }, "app:dial/" },
		};
		return t;
	}

	struct EventDef
	{
		const char*    kind;
		const char*    board;
		int            chance;  // percent
		bool           once;    // one thread per argument
		std::vector<T> titles, bodies;
	};
	const std::vector<EventDef>& EventDefs()
	{
		static const std::vector<EventDef> d = {
			{ "ssnn", "news", 100, true,
				{ { "【讨论】{a}", "[Discuss] {a}" }, { "有人看了今天的 SSNN 吗？{a}", "Anyone see today's SSNN? {a}" }, { "{a}——大家怎么看？", "{a} - thoughts?" } },
				{ { "刚在 SSNN 上看到的，消息靠谱吗？", "Just saw it on SSNN. Is it legit?" }, { "这事会影响航线吗？", "Will this affect the shipping lanes?" },
					{ "我在 {place} 也听人说起这件事。", "I heard people talk about it in {place} too." } } },
			{ "arrive", "explore", 70, true,
				{ { "刚到 {a}，有什么推荐的？", "Just arrived at {a}. Any tips?" }, { "{a} 生存指南（新人向）", "{a}: a survival guide for newcomers" },
					{ "{a} 的风景，谁拍过照片？", "Who has photos of {a}?" } },
				{ { "第一次来，想知道哪里值得去、哪里别去。", "First time here. Where should I go, where shouldn't I?" },
					{ "整理了一些注意事项，欢迎补充。", "Collected a few tips. Add yours." }, { "求美图，我的相机拍不出那种感觉。", "Show me your shots. Mine never look right." } } },
			{ "mission", "jobs", 100, true,
				{ { "接了「{a}」，有人做过吗？", "Took \"{a}\". Anyone done it?" }, { "「{a}」报酬值不值？", "Is \"{a}\" worth the pay?" } },
				{ { "想先问问有没有坑。", "Want to know the catch first." }, { "看描述挺简单的，但我不信。", "Sounds easy. I don't believe it." } } },
			{ "quest_new", "jobs", 25, true,
				{ { "「{a}」：{b}——怎么做？", "\"{a}\": {b} - how?" }, { "「{a}」求助", "Help with \"{a}\"" } },
				{ { "卡了好久了，求大佬指点。", "Stuck for ages. Help appreciated." }, { "目标写的是“{b}”，可我完全没头绪。", "It says \"{b}\" and I have no idea." } } },
			{ "level", "talk", 50, true,
				{ { "{a} 级了，技能点该怎么加？", "Level {a}. Where do I put my skill point?" }, { "庆祝一下：{a} 级！", "Celebrating: level {a}!" } },
				{ { "纠结很久了，大家给点建议。", "Can't decide. Suggestions?" }, { "一路走来不容易。", "It's been a long road." } } },
			{ "buy", "trade", 35, false,
				{ { "星网商城买{a}划算吗？", "Is {a} from SolMart a good deal?" }, { "晒单：{a}", "Haul: {a}" } },
				{ { "送货到船上确实方便，就是贵了点。", "Delivery to the ship is handy, just pricey." }, { "下单五秒，到货五秒。", "Five seconds to order, five to deliver." } } },
			{ "sell", "trade", 35, false,
				{ { "二手市场收货价太低了吧", "The Used Market pays too little" }, { "刚卖了{a}", "Just sold {a}" } },
				{ { "价格和商店一样，就是要等几个小时。", "Same price as a trader, you just wait a few hours." }, { "清货舱真舒服。", "Clearing the hold feels great." } } },
		};
		return d;
	}

	const std::vector<T>& Replies(const std::string& a_kind)
	{
		static const std::map<std::string, std::vector<T>> r = {
			{ "ssnn",
				{ { "我觉得是真的。", "I think it's true." }, { "SSNN 又在制造焦虑。", "SSNN fearmongering again." }, { "坐等后续。", "Waiting for the follow-up." },
					{ "这事我朋友亲眼看见了。", "A friend of mine saw it happen." }, { "又是这种新闻。", "This kind of news again." }, { "转发了。", "Shared." } } },
			{ "arrive",
				{ { "别在晚上乱逛。", "Don't wander around at night." }, { "当地的面条一定要尝。", "Try the local noodles." }, { "带够氧气。", "Bring enough oxygen." },
					{ "那边信号不太好。", "Signal there is bad." }, { "我上个月刚去过，挺好的。", "Was there last month. Nice place." }, { "注意当地的执法。", "Mind the local law." } } },
			{ "mission",
				{ { "做过，很简单。", "Done it, easy." }, { "带上同伴。", "Bring a companion." }, { "报酬还行。", "Pay is OK." }, { "有坑，小心埋伏。", "It's a trap, watch for an ambush." },
					{ "我放弃了。", "I gave up on it." } } },
			{ "quest_new",
				{ { "先看看任务目标的位置。", "Check where the objective is first." }, { "去问问附近的人。", "Ask around nearby." }, { "我当时也卡了，后来自己就通了。", "I was stuck too, then it just clicked." },
					{ "扫描仪能帮上忙。", "The scanner helps." } } },
			{ "level",
				{ { "恭喜！", "Congrats!" }, { "加潜行，相信我。", "Stealth. Trust me." }, { "加说服，省钱。", "Persuasion. Saves credits." }, { "飞船驾驶！", "Piloting!" },
					{ "我都 60 级了还没想好。", "I'm level 60 and still undecided." } } },
			{ "buy", { { "贵了。", "Overpriced." }, { "我也买了。", "Bought it too." }, { "去商人那里买更便宜。", "Cheaper at a trader." }, { "方便就是钱。", "Convenience is worth it." } } },
			{ "sell", { { "+1", "+1" }, { "商人那边能多卖一点。", "Traders pay a bit more." }, { "卖得好。", "Good sale." }, { "我全卖了。", "I sold everything." } } },
		};
		static const std::vector<T> none;
		const auto it = r.find(a_kind);
		return it == r.end() ? none : it->second;
	}

	std::string Handle(std::uint64_t a_seed)
	{
		static const T kNames[] = {
			{ "星尘旅人", "Stardust" }, { "货舱满了", "HoldIsFull" }, { "跃迁新手", "GravNewbie" }, { "UC老兵", "UCVeteran" }, { "霓虹夜猫", "NeonCat" },
			{ "阿基拉牛仔", "AkilaCowboy" }, { "先锋队粉丝", "VanguardFan" }, { "深红舰队不是我", "NotCrimsonFleet" }, { "哨站大师", "OutpostPro" },
			{ "扫描仪", "ScannerGuy" }, { "咖啡因星人", "Caffeinated" }, { "慢慢飞", "SlowFlyer" }, { "氧气不够", "LowOxygen" }, { "矿工老王", "MinerWang" },
			{ "星图收藏家", "MapCollector" }, { "深夜船长", "MidnightCaptain" },
		};
		const auto& n = kNames[a_seed % std::size(kNames)];
		return std::string(L(n)) + std::to_string(10 + (a_seed >> 8) % 90);
	}

	// ---- mail ----
	struct MailDef
	{
		const char* kind;
		T           from, subject, body;
		const char* target;  // link at the bottom ("" none)
		T           link;
	};
	const std::vector<MailDef>& MailDefs()
	{
		static const std::vector<MailDef> m = {
			{ "welcome", { "星网", "SolNet" }, { "欢迎使用星邮", "Welcome to SolMail" },
				{ "你好！这是你的星邮邮箱。订单、收据、委托确认和各地的消息都会寄到这里。小心陌生人发来的“中奖通知”。",
					"Hello! This is your SolMail inbox. Orders, receipts, contract confirmations and news from around the Settled Systems arrive here. Beware of \"prize notifications\" from strangers." },
				"search:", { "打开星搜", "Open SolNet Search" } },
			{ "level", { "星系职业协会", "Settled Careers Guild" }, { "恭喜升到 {a} 级", "Congratulations on level {a}" },
				{ "我们注意到你的经验又增长了。新的等级意味着新的技能点，祝你在星系中一帆风顺。", "We noticed your experience has grown again. A new level means a new skill point. Safe travels." },
				"forum:@board:talk", { "去论坛聊聊", "Chat on the forum" } },
			{ "buy", { "星网商城", "SolMart" }, { "订单确认：{a}", "Order confirmed: {a}" },
				{ "感谢你的购买！商品已经送达。如有问题，请联系我们的客服（客服目前不在线）。", "Thank you for your purchase! Your items have been delivered. For help, contact customer service (currently offline)." },
				"shop:", { "继续购物", "Keep shopping" } },
			{ "sell", { "二手市场", "Used Market" }, { "成交通知：{a}", "Sold: {a}" },
				{ "你出售的物品已被买家收走，{b} 信用币已到账。", "Your items were picked up by the buyer. {b} credits have been paid in." }, "market:", { "回到二手市场", "Back to the market" } },
			{ "sellfail", { "二手市场", "Used Market" }, { "交易失败：{a}", "Sale failed: {a}" },
				{ "买家来取货时，你的背包里没有足够的物品（只找到 {b} 件），这笔交易已取消。物品需要一直留在背包里，直到成交。",
					"When the buyer came to collect, your pack did not hold enough (only {b} found), so the sale was called off. Listed items must stay in your pack until they sell." },
				"market:", { "回到二手市场", "Back to the market" } },
			{ "sellfailv", { "二手市场", "Used Market" }, { "交易失败：{a}", "Sale failed: {a}" },
				{ "买家来取货时，你的背包里有这件物品的多个不同版本，无法确定该交出哪一件，这笔交易已取消。",
					"When the buyer came to collect, your pack held several versions of this item and it was unclear which one to hand over, so the sale was called off." },
				"market:", { "回到二手市场", "Back to the market" } },
			{ "bounty", { "星联执法", "Settled Systems Law" }, { "罚款已缴清：{a}", "Fine paid: {a}" },
				{ "我们已收到你缴纳的 {b} 信用币罚款，你在{a}的通缉记录已清除。请遵守当地法律。",
					"We received your fine of {b} credits. Your record with {a} is clear. Please obey local laws." }, "bounty:", { "查看通缉记录", "Check your record" } },
			{ "mission", { "任务板", "Job Board" }, { "委托确认：{a}", "Contract accepted: {a}" },
				{ "委托方已收到你的确认。完成任务后，报酬会自动到账。", "The client has your confirmation. The reward is paid automatically when the job is done." }, "", { "", "" } },
			{ "arrive", { "{a}旅游局", "{a} Tourism Board" }, { "欢迎来到{a}！", "Welcome to {a}!" },
				{ "欢迎光临{a}！本地商户期待你的光临。请注意安全，带够氧气。", "Welcome to {a}! Local businesses look forward to your visit. Stay safe and bring oxygen." }, "weather:",
				{ "查看当地天气", "Local weather" } },
			{ "ssnn", { "SSNN 每日简报", "SSNN Daily Brief" }, { "今日头条：{a}", "Today's headline: {a}" },
				{ "今天最受关注的报道：{a}。点击阅读全文，或去论坛参与讨论。", "Today's top story: {a}. Read it in full, or join the discussion on the forum." }, "news:", { "阅读新闻", "Read the news" } },
			{ "spam0", { "幸运星抽奖中心", "Lucky Star Draw" }, { "恭喜！你中了 1,000,000 信用币！！！", "Congratulations! You won 1,000,000 credits!!!" },
				{ "只需先支付 500 信用币手续费，大奖立即到账！名额有限！", "Just pay a 500-credit processing fee and the prize is yours! Limited spots!" }, "", { "", "" } },
			{ "spam1", { "重力推动器保修部", "Grav Drive Warranty Dept." }, { "你的重力推动器保修即将到期", "Your grav drive warranty is about to expire" },
				{ "我们多次尝试联系你，关于你的重力推动器的延长保修……", "We've been trying to reach you about your grav drive's extended warranty..." }, "", { "", "" } },
			{ "spam2", { "霓虹城夜生活", "Neon Nightlife" }, { "今晚星光酒廊全场半价", "Half price at the Astral Lounge tonight" },
				{ "带上这封邮件，第一杯免费。仅限今晚。", "Show this mail for a free first drink. Tonight only." }, "", { "", "" } },
			{ "spam3", { "星际地产", "Settled Realty" }, { "你的梦想之家正在等你", "Your dream home is waiting" },
				{ "新亚特兰蒂斯城、阿基拉城、霓虹城均有房源。现在入手，享受无敌景观！", "Homes in New Atlantis, Akila City and Neon. Buy now for unbeatable views!" }, "homes:", { "看房源", "View listings" } },
			{ "spam4", { "某位王子", "A Prince" }, { "紧急：需要你的帮助", "Urgent: your help is needed" },
				{ "我是一个遥远星系的王子，我的资产被冻结了，只要你帮我转一笔小钱……", "I am a prince of a faraway system, and my assets are frozen. If you could transfer a small sum..." }, "", { "", "" } },
			{ "spam5", { "星网商城", "SolMart" }, { "限时特惠：医疗包买五送零", "Flash sale: buy five med packs, get zero free" },
				{ "价格不变，但现在有限时特惠的感觉。", "Same price, but now it feels like a sale." }, "shop:", { "去看看", "Take a look" } },
		};
		return m;
	}
	constexpr int kSpamKinds = 6;

	const MailDef* MailDefOf(const std::string& a_kind)
	{
		for (const auto& m : MailDefs()) {
			if (a_kind == m.kind) return &m;
		}
		return nullptr;
	}

	// ---- storage ----
	struct Entry
	{
		std::uint64_t n = 0;
		double        hours = -1;
		std::string   date, place, kind, a, b;
		std::uint64_t seed = 0;
		std::string   board;  // forum entries
	};

	std::filesystem::path   g_dir;
	bool                    g_open = false;
	std::vector<Entry>      g_threads, g_mails;
	std::set<std::uint64_t> g_read;
	std::set<std::uint64_t> g_deleted;  // mails the player deleted (maildeleted.tsv; 0 = the welcome mail)
	std::set<std::string>   g_onceKeys;  // "kind|a" of forum threads already started
	double                  g_lastDaily = -1;

	std::string Clean(std::string a_s)
	{
		for (auto& ch : a_s) {
			if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
		}
		return a_s;
	}

	std::vector<std::string> Split(const std::string& a_line)
	{
		std::vector<std::string> f;
		std::size_t              start = 0;
		for (std::size_t i = 0; i <= a_line.size(); ++i) {
			if (i == a_line.size() || a_line[i] == '\t') {
				f.push_back(a_line.substr(start, i - start));
				start = i + 1;
			}
		}
		return f;
	}

	// n hours date place kind a b seed board
	std::vector<Entry> LoadEntries(const std::filesystem::path& a_file)
	{
		std::vector<Entry> out;
		std::ifstream      in(a_file, std::ios::binary);
		std::string        line;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const auto f = Split(line);
			if (f.size() < 8) continue;
			Entry e;
			e.n = std::strtoull(f[0].c_str(), nullptr, 10);
			e.hours = std::strtod(f[1].c_str(), nullptr);
			e.date = f[2];
			e.place = f[3];
			e.kind = f[4];
			e.a = f[5];
			e.b = f[6];
			e.seed = std::strtoull(f[7].c_str(), nullptr, 10);
			if (f.size() > 8) e.board = f[8];
			if (e.n) out.push_back(std::move(e));
		}
		return out;
	}

	void Append(const std::filesystem::path& a_file, const Entry& a_e)
	{
		std::ofstream out(a_file, std::ios::binary | std::ios::app);
		char          num[96];
		std::snprintf(num, sizeof(num), "%llu\t%.4f\t", static_cast<unsigned long long>(a_e.n), a_e.hours);
		out << num << Clean(a_e.date) << '\t' << Clean(a_e.place) << '\t' << Clean(a_e.kind) << '\t' << Clean(a_e.a) << '\t' << Clean(a_e.b) << '\t'
			<< a_e.seed << '\t' << Clean(a_e.board) << '\n';
	}

	bool Visible(const Entry& a_e, double a_maxHours) { return a_maxHours < 0 || a_e.hours <= a_maxHours + 0.01; }

	void AddThread(const EventDef& a_def, const std::string& a_a, const std::string& a_b, const Net::Ctx& a_ctx, std::uint64_t a_seed)
	{
		Entry e;
		e.n = g_threads.empty() ? 1 : g_threads.back().n + 1;
		e.hours = a_ctx.hours;
		e.date = a_ctx.date;
		e.place = a_ctx.place;
		e.kind = a_def.kind;
		e.a = a_a;
		e.b = a_b;
		e.seed = a_seed;
		e.board = a_def.board;
		Append(g_dir / L"forum.tsv", e);
		g_threads.push_back(std::move(e));
		if (a_def.once) g_onceKeys.insert(std::string(a_def.kind) + "|" + a_a);
		Log("net: forum thread '" + std::string(a_def.kind) + "' " + a_a);
	}

	void AddMail(const std::string& a_kind, const std::string& a_a, const std::string& a_b, const Net::Ctx& a_ctx, std::uint64_t a_seed)
	{
		if (!MailDefOf(a_kind)) return;
		Entry e;
		e.n = g_mails.empty() ? 1 : g_mails.back().n + 1;
		e.hours = a_ctx.hours;
		e.date = a_ctx.date;
		e.place = a_ctx.place;
		e.kind = a_kind;
		e.a = a_a;
		e.b = a_b;
		e.seed = a_seed;
		Append(g_dir / L"mail.tsv", e);
		g_mails.push_back(std::move(e));
		Log("net: mail '" + a_kind + "' " + a_a);
	}

	// thread text
	struct ThreadText
	{
		std::string title, body;
		const char* board = "talk";
		int         likes = 0;
		std::string author, when;
	};

	ThreadText TextOf(const Entry& a_e)
	{
		ThreadText t;
		for (const auto& d : EventDefs()) {
			if (a_e.kind != d.kind) continue;
			const std::initializer_list<std::pair<const char*, std::string>> vars = { { "a", a_e.a }, { "b", a_e.b }, { "place", a_e.place } };
			t.title = Fill(L(d.titles[a_e.seed % d.titles.size()]), vars);
			t.body = Fill(L(d.bodies[(a_e.seed >> 4) % d.bodies.size()]), vars);
			t.board = d.board;
			break;
		}
		t.likes = int(a_e.seed % 180);
		t.author = Handle(Mix(a_e.seed, 1));
		t.when = a_e.date;
		return t;
	}

	const char* BoardName(const std::string& a_id)
	{
		for (const auto& b : kBoards) {
			if (a_id == b.id) return L(b.name);
		}
		return a_id.c_str();
	}

	std::string Likes(int a_n)
	{
		return Fill(Tr("{n} 赞"), { { "n", std::to_string(a_n) } });
	}

	// GB2312 level-1 characters are sorted by pinyin: the code of the first character of each initial
	char InitialOf(wchar_t a_ch)
	{
		char gb[4] = {};
		BOOL bad = FALSE;
		if (WideCharToMultiByte(936, 0, &a_ch, 1, gb, sizeof(gb), nullptr, &bad) != 2 || bad) return 0;
		const int code = (int(static_cast<unsigned char>(gb[0])) << 8) | static_cast<unsigned char>(gb[1]);
		static const int  kStart[] = { 0xB0A1, 0xB0C5, 0xB2C1, 0xB4EE, 0xB6EA, 0xB7A2, 0xB8C1, 0xB9FE, 0xBBF7, 0xBFA6, 0xC0AC, 0xC2E8,
			                           0xC4C3, 0xC5B6, 0xC5BE, 0xC6DA, 0xC8BB, 0xC8F6, 0xCBFA, 0xCDDA, 0xCEF4, 0xD1B9, 0xD4D1, 0xD7FA };
		static const char kLetter[] = "abcdefghjklmnopqrstwxyz";
		if (code < kStart[0] || code >= kStart[std::size(kStart) - 1]) return 0;
		for (std::size_t i = 0; i + 1 < std::size(kStart); ++i) {
			if (code < kStart[i + 1]) return kLetter[i];
		}
		return 0;
	}

	std::string Lower(std::string a_s)
	{
		for (auto& ch : a_s) {
			if (ch >= 'A' && ch <= 'Z') ch = char(ch - 'A' + 'a');
		}
		return a_s;
	}

	bool Latin(const std::string& a_s)
	{
		return std::all_of(a_s.begin(), a_s.end(), [](char a_c) { return static_cast<unsigned char>(a_c) < 0x80; });
	}

	bool Han(wchar_t a_ch) { return a_ch >= 0x4E00 && a_ch <= 0x9FFF; }

	std::wstring Wide(const std::string& a_utf8)
	{
		const int    n = MultiByteToWideChar(CP_UTF8, 0, a_utf8.c_str(), int(a_utf8.size()), nullptr, 0);
		std::wstring w(std::size_t(std::max(n, 0)), L'\0');
		if (n > 0) MultiByteToWideChar(CP_UTF8, 0, a_utf8.c_str(), int(a_utf8.size()), w.data(), n);
		return w;
	}

	// Full pinyin of a Han character ("tie" for 铁), from the ICU that ships with Windows 10 1903+ (icu.dll,
	// transliterator "Han-Latin; Latin-ASCII; Lower"); "" when there is no icu.dll. Game thread only.
	std::string PinyinOf(wchar_t a_ch)
	{
		using open_t = void* (__cdecl*)(const wchar_t*, std::int32_t, int, const wchar_t*, std::int32_t, void*, int*);
		using trans_t = void(__cdecl*)(const void*, wchar_t*, std::int32_t*, std::int32_t, std::int32_t, std::int32_t*, int*);
		static void*   trans = nullptr;
		static trans_t transU = nullptr;
		static bool    tried = false;
		if (!tried) {
			tried = true;
			if (HMODULE icu = LoadLibraryW(L"icu.dll")) {
				const auto openU = reinterpret_cast<open_t>(GetProcAddress(icu, "utrans_openU"));
				transU = reinterpret_cast<trans_t>(GetProcAddress(icu, "utrans_transUChars"));
				if (openU && transU) {
					const wchar_t id[] = L"Han-Latin; Latin-ASCII; Lower";
					int           err = 0;
					trans = openU(id, std::int32_t(std::size(id) - 1), 0, nullptr, -1, nullptr, &err);
					if (err > 0) trans = nullptr;
				}
			}
			Log(trans ? "net: pinyin from icu.dll" : "net: no icu.dll, search by initials only");
		}
		if (!trans || !Han(a_ch)) return {};
		static std::map<wchar_t, std::string> cache;
		if (const auto it = cache.find(a_ch); it != cache.end()) return it->second;
		wchar_t      buf[32] = { a_ch };
		std::int32_t len = 1, limit = 1;
		int          err = 0;
		transU(trans, buf, &len, std::int32_t(std::size(buf)), 0, &limit, &err);
		std::string out;
		for (std::int32_t i = 0; err <= 0 && i < len && i < 31; ++i) {
			if (buf[i] >= L'a' && buf[i] <= L'z') out += char(buf[i]);
		}
		cache[a_ch] = out;
		return out;
	}

	char Initial(wchar_t a_ch)
	{
		const auto py = PinyinOf(a_ch);
		return py.empty() ? InitialOf(a_ch) : py[0];
	}
}

namespace Net
{
	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	void Open(const std::filesystem::path& a_dir)
	{
		g_dir = a_dir;
		std::error_code ec;
		std::filesystem::create_directories(a_dir, ec);
		g_threads = LoadEntries(a_dir / L"forum.tsv");
		g_mails = LoadEntries(a_dir / L"mail.tsv");
		g_read.clear();
		g_deleted.clear();
		g_onceKeys.clear();
		g_lastDaily = -1;
		for (const auto& t : g_threads) g_onceKeys.insert(t.kind + "|" + t.a);
		for (const auto& m : g_mails) {
			if (m.kind == "daily") g_lastDaily = std::max(g_lastDaily, m.hours);
		}
		std::ifstream in(a_dir / L"mailread.tsv", std::ios::binary);
		std::string   line;
		while (std::getline(in, line)) g_read.insert(std::strtoull(line.c_str(), nullptr, 10));
		std::ifstream del(a_dir / L"maildeleted.tsv", std::ios::binary);
		while (std::getline(del, line)) g_deleted.insert(std::strtoull(line.c_str(), nullptr, 10));
		g_open = true;
		Log("net: " + std::to_string(g_threads.size()) + " forum threads, " + std::to_string(g_mails.size()) + " mails");
	}

	bool IsOpen() { return g_open; }
	void Close() { g_open = false; }

	void OnEvent(const std::string& a_kind, const std::string& a_a, const std::string& a_b, const Ctx& a_ctx)
	{
		if (!g_open || a_a.empty()) return;
		const auto seed = Mix(Hash(a_kind + a_a + a_b), std::uint64_t(a_ctx.hours * 60.0));
		for (const auto& d : EventDefs()) {
			if (a_kind != d.kind) continue;
			if (d.once && g_onceKeys.count(a_kind + "|" + a_a)) break;
			if (int(seed % 100) >= d.chance) {
				if (d.once) g_onceKeys.insert(a_kind + "|" + a_a);  // decided: no thread about this one
				break;
			}
			AddThread(d, a_a, a_b, a_ctx, seed);
			break;
		}
		// mails
		if (a_kind == "level" || a_kind == "buy" || a_kind == "mission") {
			AddMail(a_kind, a_a, a_b, a_ctx, seed);
		} else if (a_kind == "arrive" && a_b == "settled") {  // a tourism board only where there are towns
			for (const auto& m : g_mails) {
				if (m.kind == "arrive" && m.a == a_a) return;  // one welcome per place
			}
			AddMail("arrive", a_a, a_b, a_ctx, seed);
		}
	}

	bool HasMail(const std::string& a_kind, const std::string& a_a)
	{
		for (const auto& m : g_mails) {
			if (m.kind == a_kind && m.a == a_a) return true;
		}
		return false;
	}

	void SendMail(const std::string& a_kind, const std::string& a_a, const std::string& a_b, const Ctx& a_ctx)
	{
		if (!g_open) return;
		AddMail(a_kind, a_a, a_b, a_ctx, Mix(Hash(a_kind + a_a), std::uint64_t(a_ctx.hours * 60.0)));
	}

	void Daily(const Ctx& a_ctx)
	{
		if (!g_open || a_ctx.hours < 0) return;
		const auto day = std::int64_t(a_ctx.hours / 24.0);
		if (g_lastDaily >= 0 && std::int64_t(g_lastDaily / 24.0) >= day && g_lastDaily <= a_ctx.hours) return;
		g_lastDaily = a_ctx.hours;
		const auto seed = Mix(std::uint64_t(day), 0x5A11);
		// the marker of this day's round (not shown)
		Entry e;
		e.n = g_mails.empty() ? 1 : g_mails.back().n + 1;
		e.hours = a_ctx.hours;
		e.kind = "daily";
		Append(g_dir / L"mail.tsv", e);
		g_mails.push_back(e);
		if (seed % 100 < 55) {
			AddMail("spam" + std::to_string((seed >> 8) % kSpamKinds), "", "", a_ctx, seed);
		}
	}

	int UnreadMail(double a_maxHours)
	{
		int n = g_read.count(0) || g_deleted.count(0) ? 0 : 1;  // the welcome mail
		for (const auto& m : g_mails) {
			if (m.kind != "daily" && Visible(m, a_maxHours) && !g_read.count(m.n) && !g_deleted.count(m.n)) ++n;
		}
		return n;
	}

	std::vector<Web::Block> Forum(double a_maxHours)
	{
		std::vector<Web::Block> out;
		out.push_back(Web::Heading(Tr("版块")));
		for (const auto& b : kBoards) {
			int n = 0;
			for (const auto& s : Statics()) n += std::string(s.board) == b.id;
			for (const auto& t : g_threads) n += t.board == b.id && Visible(t, a_maxHours);
			out.push_back(Web::Link(L(b.name), std::string("@board:") + b.id, std::string(L(b.sub)) + " · " + Fill(Tr("{n} 个帖子"), { { "n", std::to_string(n) } })));
		}
		// hot threads
		const auto& st = Statics();
		bool        hot = false;
		for (std::size_t i = 0; i < st.size(); ++i) {
			if (!st[i].hot) continue;
			if (!hot) out.push_back(Web::Heading(Tr("热帖")));
			hot = true;
			out.push_back(Web::Link(L(st[i].title), "@thread:s" + std::to_string(i), std::string(BoardName(st[i].board)) + " · " + Likes(st[i].likes)));
		}
		// newest event threads
		std::vector<const Entry*> fresh;
		for (auto it = g_threads.rbegin(); it != g_threads.rend() && fresh.size() < 5; ++it) {
			if (Visible(*it, a_maxHours)) fresh.push_back(&*it);
		}
		if (!fresh.empty()) {
			out.push_back(Web::Heading(Tr("最新帖子")));
			for (const auto* e : fresh) {
				const auto t = TextOf(*e);
				out.push_back(Web::Link(t.title, "@thread:e" + std::to_string(e->n), std::string(BoardName(t.board)) + " · " + t.author + " · " + t.when));
			}
		}
		return out;
	}

	std::vector<Web::Block> Board(const std::string& a_id, double a_maxHours)
	{
		std::vector<Web::Block> out;
		const BoardDef*         def = nullptr;
		for (const auto& b : kBoards) {
			if (a_id == b.id) def = &b;
		}
		if (!def) return { Web::Paragraph(Tr("版块不存在。")), Web::Link(Tr("返回论坛"), "forum:") };
		out.push_back(Web::Note(L(def->sub)));
		for (auto it = g_threads.rbegin(); it != g_threads.rend(); ++it) {
			if (it->board != a_id || !Visible(*it, a_maxHours)) continue;
			const auto t = TextOf(*it);
			const auto replies = std::min<std::size_t>(Replies(it->kind).size(), 2 + (it->seed >> 20) % 4);
			out.push_back(Web::Link(t.title, "@thread:e" + std::to_string(it->n),
				t.author + " · " + t.when + " · " + Fill(Tr("{n} 回复"), { { "n", std::to_string(replies) } }) + " · " + Likes(t.likes)));
		}
		const auto& st = Statics();
		for (std::size_t i = 0; i < st.size(); ++i) {
			if (a_id != st[i].board) continue;
			out.push_back(Web::Link(L(st[i].title), "@thread:s" + std::to_string(i),
				Handle(Mix(i, 7)) + " · " + Fill(Tr("{n} 回复"), { { "n", std::to_string(st[i].replies.size()) } }) + " · " + Likes(st[i].likes)));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回论坛"), "forum:"));
		return out;
	}

	std::vector<Web::Block> Thread(const std::string& a_id, double a_maxHours)
	{
		std::vector<Web::Block> out;
		const auto              n = a_id.size() > 1 ? std::strtoull(a_id.c_str() + 1, nullptr, 10) : 0;
		if (!a_id.empty() && a_id[0] == 's' && n < Statics().size()) {
			const auto& s = Statics()[std::size_t(n)];
			out.push_back(Web::Heading(L(s.title)));
			out.push_back(Web::Note(Handle(Mix(n, 7)) + " · " + BoardName(s.board) + " · " + Likes(s.likes)));
			out.push_back(Web::Paragraph(L(s.body)));
			if (s.to) out.push_back(Web::Link(L(s.link), s.to));
			out.push_back(Web::Heading(Fill(Tr("回复（{n}）"), { { "n", std::to_string(s.replies.size()) } })));
			for (std::size_t i = 0; i < s.replies.size(); ++i) {
				out.push_back(Web::Pair(Handle(Mix(n * 31 + i, 9)), L(s.replies[i])));
			}
			out.push_back(Web::Rule());
			out.push_back(Web::Link(Tr("返回版块"), std::string("@board:") + s.board));
			return out;
		}
		const Entry* e = nullptr;
		for (const auto& t : g_threads) {
			if (t.n == n && Visible(t, a_maxHours)) e = &t;
		}
		if (a_id.empty() || a_id[0] != 'e' || !e) return { Web::Paragraph(Tr("帖子不存在或已被删除。")), Web::Link(Tr("返回论坛"), "forum:") };
		const auto t = TextOf(*e);
		out.push_back(Web::Heading(t.title));
		out.push_back(Web::Note(t.author + " · " + t.when + (e->place.empty() ? "" : " · " + e->place) + " · " + Likes(t.likes)));
		out.push_back(Web::Paragraph(t.body));
		const auto& pool = Replies(e->kind);
		const auto  count = std::min<std::size_t>(pool.size(), 2 + (e->seed >> 20) % 4);
		out.push_back(Web::Heading(Fill(Tr("回复（{n}）"), { { "n", std::to_string(count) } })));
		std::set<std::size_t> used;
		for (std::size_t i = 0, k = 0; i < count && k < 64; ++k) {
			const auto pick = Mix(e->seed, k + 3) % pool.size();
			if (!used.insert(pick).second) continue;
			out.push_back(Web::Pair(Handle(Mix(e->seed, k + 40)), L(pool[pick])));
			++i;
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回版块"), std::string("@board:") + t.board));
		return out;
	}

	MailHead LatestMail(double a_maxHours)
	{
		auto head = [&](std::uint64_t a_n, const MailDef& a_def, const std::string& a_a, const std::string& a_b, const std::string& a_date) {
			const std::initializer_list<std::pair<const char*, std::string>> vars = { { "a", a_a }, { "b", a_b } };
			return MailHead{ Fill(L(a_def.subject), vars), Fill(L(a_def.from), vars), a_date, g_read.count(a_n) != 0 };
		};
		for (auto it = g_mails.rbegin(); it != g_mails.rend(); ++it) {
			if (it->kind == "daily" || !Visible(*it, a_maxHours) || g_deleted.count(it->n)) continue;
			if (const auto* d = MailDefOf(it->kind)) return head(it->n, *d, it->a, it->b, it->date);
		}
		if (g_deleted.count(0)) return {};  // every mail deleted
		return head(0, *MailDefOf("welcome"), "", "", "");
	}

	std::vector<Web::Block> Inbox(double a_maxHours)
	{
		std::vector<Web::Block> out;
		const int               unread = UnreadMail(a_maxHours);
		out.push_back(Web::Note(unread ? Fill(Tr("{n} 封未读"), { { "n", std::to_string(unread) } }) : std::string(Tr("没有未读邮件"))));
		auto row = [&](std::uint64_t a_n, const MailDef& a_def, const std::string& a_a, const std::string& a_b, const std::string& a_date) {
			const std::initializer_list<std::pair<const char*, std::string>> vars = { { "a", a_a }, { "b", a_b } };
			const bool spam = std::string(a_def.kind).rfind("spam", 0) == 0;
			std::string title = (g_read.count(a_n) ? "" : "● ") + Fill(L(a_def.subject), vars);
			std::string sub = Fill(L(a_def.from), vars) + (a_date.empty() ? "" : " · " + a_date) + (spam ? std::string(" · ") + Tr("可能是垃圾邮件") : "");
			out.push_back(Web::Link(std::move(title), "@mail:" + std::to_string(a_n), std::move(sub)));
		};
		std::size_t shown = 0;
		for (auto it = g_mails.rbegin(); it != g_mails.rend(); ++it) {
			if (it->kind == "daily" || !Visible(*it, a_maxHours) || g_deleted.count(it->n)) continue;
			if (const auto* d = MailDefOf(it->kind)) row(it->n, *d, it->a, it->b, it->date), ++shown;
		}
		if (!g_deleted.count(0)) row(0, *MailDefOf("welcome"), "", "", ""), ++shown;
		if (!shown) out.push_back(Web::Paragraph(Tr("收件箱是空的。")));
		return out;
	}

	std::vector<Web::Block> Message(std::uint64_t a_n, double a_maxHours)
	{
		const MailDef* def = nullptr;
		std::string    a, b, date;
		if (g_deleted.count(a_n)) {
		} else if (a_n == 0) {
			def = MailDefOf("welcome");
		} else {
			for (const auto& m : g_mails) {
				if (m.n == a_n && m.kind != "daily" && Visible(m, a_maxHours)) {
					def = MailDefOf(m.kind);
					a = m.a, b = m.b, date = m.date;
				}
			}
		}
		if (!def) return { Web::Paragraph(Tr("邮件不存在。")), Web::Link(Tr("返回收件箱"), "mail:") };
		if (g_read.insert(a_n).second && g_open) {
			std::ofstream out(g_dir / L"mailread.tsv", std::ios::binary | std::ios::app);
			out << a_n << '\n';
		}
		const std::initializer_list<std::pair<const char*, std::string>> vars = { { "a", a }, { "b", b } };
		std::vector<Web::Block> out;
		out.push_back(Web::Heading(Fill(L(def->subject), vars)));
		out.push_back(Web::Pair(Tr("发件人"), Fill(L(def->from), vars)));
		if (!date.empty()) out.push_back(Web::Pair(Tr("日期"), date));
		out.push_back(Web::Rule());
		out.push_back(Web::Paragraph(Fill(L(def->body), vars)));
		if (std::string(def->kind).rfind("spam", 0) == 0) out.push_back(Web::Note(Tr("星邮提示：这封邮件可能是垃圾邮件，请勿付款或回复。")));
		out.push_back(Web::Rule());
		if (*def->target) out.push_back(Web::Link(L(def->link), def->target));
		out.push_back(Web::Link(Tr("删除这封邮件"), "@maildel:" + std::to_string(a_n)));
		out.push_back(Web::Link(Tr("返回收件箱"), "mail:"));
		return out;
	}

	std::vector<Web::Block> DeleteMail(std::uint64_t a_n, bool a_confirmed)
	{
		if (!a_confirmed) {  // ask first: a deleted mail does not come back
			return { Web::Heading(Tr("删除这封邮件？")), Web::Paragraph(Tr("删除后无法恢复。")),
				Web::Link(Tr("确认删除"), "@maildelok:" + std::to_string(a_n)), Web::Link(Tr("返回邮件"), "@mail:" + std::to_string(a_n)) };
		}
		if (g_open && g_deleted.insert(a_n).second) {
			std::ofstream out(g_dir / L"maildeleted.tsv", std::ios::binary | std::ios::app);
			out << a_n << '\n';
		}
		return { Web::Paragraph(Tr("邮件已删除。")), Web::Link(Tr("返回收件箱"), "mail:") };
	}

	std::string Initials(const std::string& a_utf8)
	{
		const int    n = MultiByteToWideChar(CP_UTF8, 0, a_utf8.c_str(), int(a_utf8.size()), nullptr, 0);
		std::wstring w(std::size_t(std::max(n, 0)), L'\0');
		if (n > 0) MultiByteToWideChar(CP_UTF8, 0, a_utf8.c_str(), int(a_utf8.size()), w.data(), n);
		std::string out;
		for (const wchar_t ch : w) {
			if ((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9')) out += char(ch);
			else if (ch >= L'A' && ch <= L'Z') out += char(ch - L'A' + L'a');
			else if (ch >= 0x4E00 && ch <= 0x9FFF) {
				if (const char c = Initial(ch)) out += c;
			}
		}
		return out;
	}

	// Every word of the query must match: an English word or number of the text as a whole word, the initials of all
	// the Chinese characters of the text or of one run of them ("ylb" = 医疗包), or the full pinyin of one or more
	// characters in a row ("tie" = 铁, "yiliao" = 医疗). A Chinese query matches as a substring.
	bool Matches(const std::string& a_text, const std::string& a_query)
	{
		if (a_query.empty() || a_text.empty()) return false;
		const auto q = Lower(a_query);
		if (!Latin(q)) return Lower(a_text).find(q) != std::string::npos;
		const auto w = Wide(a_text);
		// the text's words (ASCII letters and digits) and its runs of Chinese characters
		std::set<std::string>     words;
		std::vector<std::wstring> runs;
		std::string               word;
		std::wstring              run;
		for (std::size_t i = 0; i <= w.size(); ++i) {
			const wchar_t ch = i < w.size() ? w[i] : L' ';
			if ((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9')) word += char(ch);
			else if (ch >= L'A' && ch <= L'Z') word += char(ch - L'A' + L'a');
			else if (!word.empty()) words.insert(std::exchange(word, {}));
			if (Han(ch)) run += ch;
			else if (!run.empty()) runs.push_back(std::exchange(run, {}));
		}
		std::string all;  // initials of every Chinese character
		for (const auto& r : runs) {
			for (const wchar_t ch : r) {
				if (const char c = Initial(ch)) all += c;
			}
		}
		auto token = [&](const std::string& a_t) {
			if (words.count(a_t) || a_t == all) return true;
			for (const auto& r : runs) {
				std::string initials;
				for (const wchar_t ch : r) {
					if (const char c = Initial(ch)) initials += c;
				}
				if (a_t == initials) return true;
				for (std::size_t i = 0; i < r.size(); ++i) {  // full pinyin of characters i.. in a row
					std::string py;
					for (std::size_t k = i; k < r.size() && py.size() < a_t.size(); ++k) {
						const auto one = PinyinOf(r[k]);
						if (one.empty()) break;
						py += one;
						if (py == a_t) return true;
					}
				}
			}
			return false;
		};
		std::istringstream in(q);
		bool               any = false;
		for (std::string t; in >> t;) {
			if (!token(t)) return false;
			any = true;
		}
		return any;
	}

	bool LooseMatches(const std::string& a_text, const std::string& a_query)
	{
		if (a_query.empty() || a_text.empty()) return false;
		const auto q0 = Lower(a_query);
		if (!Latin(q0)) return Lower(a_text).find(q0) != std::string::npos;
		std::string q;
		for (const char ch : q0) {
			if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) q += ch;
		}
		if (q.empty()) return false;
		// the text three ways: its ASCII letters and digits, its initials, its full pinyin (Latin parts kept)
		std::string plain, initials, pinyin;
		for (const wchar_t ch : Wide(a_text)) {
			if ((ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9')) {
				plain += char(ch), initials += char(ch), pinyin += char(ch);
			} else if (ch >= L'A' && ch <= L'Z') {
				const char c = char(ch - L'A' + L'a');
				plain += c, initials += c, pinyin += c;
			} else if (Han(ch)) {
				if (const char c = Initial(ch)) initials += c;
				pinyin += PinyinOf(ch);
			}
		}
		auto subsequence = [&](const std::string& a_s) {
			std::size_t i = 0;
			for (const char ch : a_s) {
				if (i < q.size() && ch == q[i]) ++i;
			}
			return i == q.size();
		};
		return subsequence(plain) || subsequence(initials) || subsequence(pinyin);
	}

	std::vector<Web::Block> Search(const std::string& a_query, const std::vector<Item>& a_extra, double a_maxHours)
	{
		std::vector<Web::Block> out;
		std::string             q = a_query;
		while (!q.empty() && q.back() == ' ') q.pop_back();
		while (!q.empty() && q.front() == ' ') q.erase(0, 1);
		if (q.empty()) return { Web::Paragraph(Tr("请输入关键词。")), Web::Link(Tr("重新搜索"), "#search") };
		struct Hit
		{
			int         score;
			std::string title, sub, target;
		};
		std::vector<Hit>      hits;
		std::set<std::string> seen;
		auto                  add = [&](int a_score, std::string a_title, std::string a_sub, std::string a_target) {
            if (a_target.empty() || !seen.insert(a_target).second) return;
            hits.push_back({ a_score, std::move(a_title), std::move(a_sub), std::move(a_target) });
		};
		auto both = [](const Web::Text& a_t) { return a_t.zh + " " + a_t.en; };
		// SolNet sites, pages and links
		for (const auto& site : Web::Sites()) {
			if (site.hidden) continue;  // ad pages
			const std::string siteName = site.title.Get();
			if (Matches(both(site.title), q)) add(5, siteName, site.sub.Get(), site.id + ":");
			else if (Matches(both(site.sub), q)) add(2, siteName, site.sub.Get(), site.id + ":");
			for (const auto& [key, page] : site.pages) {
				std::string words;
				for (const auto& blk : page.blocks) {
					if (blk.kind == Web::Kind::kLink) {
						if (Matches(both(blk.text), q) || Matches(both(blk.value), q)) {
							std::string target = blk.target;
							if (!target.empty() && target[0] != '@' && target[0] != '#' && target.find(':') == std::string::npos) target = site.id + ":" + target;
							add(4, blk.text.Get(), siteName + (blk.value.Empty() ? "" : " · " + blk.value.Get()), target);
						}
					} else if (blk.kind == Web::Kind::kParagraph || blk.kind == Web::Kind::kHeading || blk.kind == Web::Kind::kPair) {
						words += both(blk.text) + " " + both(blk.value) + " ";
					}
				}
				const bool title = Matches(both(page.title), q);
				if (title || Matches(words, q)) {
					add(title ? 3 : 1, page.title.Empty() ? siteName : page.title.Get(), siteName, site.id + ":" + key);
				}
			}
		}
		// forum threads and mails
		for (std::size_t i = 0; i < Statics().size(); ++i) {
			const auto& s = Statics()[i];
			if (Matches(std::string(s.title.zh) + " " + s.title.en + " " + s.body.zh + " " + s.body.en, q)) {
				add(2, L(s.title), std::string(Tr("星际论坛")) + " · " + BoardName(s.board), "forum:@thread:s" + std::to_string(i));
			}
		}
		for (const auto& e : g_threads) {
			if (!Visible(e, a_maxHours)) continue;
			const auto t = TextOf(e);
			if (Matches(t.title + " " + t.body, q)) add(2, t.title, std::string(Tr("星际论坛")) + " · " + t.when, "forum:@thread:e" + std::to_string(e.n));
		}
		for (const auto& m : g_mails) {
			const auto* d = MailDefOf(m.kind);
			if (!d || !Visible(m, a_maxHours) || g_deleted.count(m.n)) continue;
			const auto subject = Fill(L(d->subject), { { "a", m.a }, { "b", m.b } });
			if (Matches(subject, q)) add(2, subject, std::string(Tr("星邮")) + " · " + m.date, "mail:@mail:" + std::to_string(m.n));
		}
		// game items
		for (const auto& it : a_extra) {
			if (Matches(it.title, q)) add(4, it.title, it.sub, it.target);
			else if (Matches(it.text + " " + it.sub, q)) add(1, it.title, it.sub, it.target);
		}
		std::stable_sort(hits.begin(), hits.end(), [](const Hit& a_l, const Hit& a_r) { return a_l.score > a_r.score; });
		if (hits.size() > 40) hits.resize(40);
		out.push_back(Web::Note(hits.empty() ? Fill(Tr("没有找到与“{q}”相关的结果。"), { { "q", q } }) :
		                                       Fill(Tr("找到 {n} 条与“{q}”相关的结果"), { { "n", std::to_string(hits.size()) }, { "q", q } })));
		for (auto& h : hits) out.push_back(Web::Link(std::move(h.title), std::move(h.target), std::move(h.sub)));
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("重新搜索"), "#search"));
		if (hits.empty()) out.push_back(Web::Link(Tr("去论坛提问"), "forum:"));
		return out;
	}

	std::vector<Web::Block> Trending(const std::vector<Web::Block>& a_headlines, const std::string& a_place, double a_maxHours)
	{
		std::vector<Web::Block> out;
		int                     rank = 0;
		auto                    add = [&](std::string a_text, std::string a_target, std::string a_sub) {
            out.push_back(Web::Link(std::to_string(++rank) + "  " + a_text, std::move(a_target), std::move(a_sub)));
		};
		for (const auto& h : a_headlines) {
			if (rank >= 3) break;
			if (h.kind == Web::Kind::kLink && !h.target.empty()) add(h.text.Get(), h.target, "SSNN");
		}
		std::vector<const Entry*> threads;
		for (const auto& e : g_threads) {
			if (Visible(e, a_maxHours)) threads.push_back(&e);
		}
		std::sort(threads.begin(), threads.end(), [](const Entry* a_l, const Entry* a_r) { return a_l->seed % 180 > a_r->seed % 180; });
		for (std::size_t i = 0; i < threads.size() && i < 2; ++i) {
			const auto t = TextOf(*threads[i]);
			add(t.title, "forum:@thread:e" + std::to_string(threads[i]->n), std::string(Tr("星际论坛")) + " · " + Likes(t.likes));
		}
		if (!a_place.empty()) add(a_place, "@search:" + a_place, Tr("你附近"));
		static const T kTerms[] = { { "医疗包", "Med Pack" }, { "重力推动器", "Grav drive" }, { "通缉", "Bounty" }, { "公寓", "Apartment" }, { "天气", "Weather" } };
		for (const auto& term : kTerms) {
			if (rank >= 10) break;
			add(L(term), std::string("@search:") + L(term), Tr("热门搜索"));
		}
		return out;
	}
}
