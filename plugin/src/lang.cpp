// Phone UI translations (Chinese source text -> English).

#include "lang.h"

#include <atomic>
#include <cstdio>
#include <string_view>
#include <unordered_map>

namespace
{
	std::atomic_int  g_mode{ 2 };  // English unless the ini says otherwise
	std::atomic_bool g_gameEnglish{ false };

	const std::unordered_map<std::string_view, const char*>& Table()
	{
		static const std::unordered_map<std::string_view, const char*> t = {
			// apps
			{ "消息", "Messages" },
			{ "任务", "Quests" },
			{ "角色", "Character" },
			{ "飞船", "Ship" },
			{ "星图", "Star Map" },
			{ "日历", "Calendar" },
			{ "相机", "Camera" },
			{ "相册", "Gallery" },
			{ "音乐", "Music" },
			{ "联系人", "Contacts" },
			{ "前哨站", "Outposts" },
			{ "扫描仪", "Scanner" },
			{ "设置", "Settings" },
			// button prompts
			{ "选择", "Select" },
			{ "打开", "Open" },
			{ "调整", "Adjust" },
			{ "退格", "Bksp" },
			{ "返回", "Back" },
			{ "滚动", "Scroll" },
			{ "详情", "Details" },
			{ "翻看", "Browse" },
			{ "删除", "Delete" },
			{ "确认删除", "Confirm" },
			{ "全部清除", "Clear all" },
			{ "确认清除", "Confirm" },
			{ "呼叫", "Call" },
			{ "叫过来", "Come here" },
			{ "让对方传送到你身边", "Brings them to where you are" },
			{ "挂断", "Hang up" },
			{ "拍照", "Shoot" },
			{ "拍照模式", "Photo mode" },
			{ "变焦", "Zoom" },
			{ "滤镜", "Filter" },
			{ "原图", "Original" },
			{ "黑白", "Mono" },
			{ "怀旧", "Sepia" },
			{ "鲜艳", "Vivid" },
			{ "冷调", "Cool" },
			{ "暖调", "Warm" },
			{ "胶片", "Film" },
			{ "追踪", "Track" },
			{ "取消追踪", "Untrack" },
			{ "切歌", "Track" },
			{ "暂停", "Pause" },
			{ "播放", "Play" },
			{ "音量", "Volume" },
			// status bar / common
			{ "星联", "SolNet" },
			{ "读取中…", "Loading…" },
			{ "加载中…", "Loading…" },
			{ "即将推出", "Coming soon" },
			{ "暂无数据", "No data" },
			{ "开", "On" },
			{ "关", "Off" },
			{ "，", ", " },
			{ "未知", "Unknown" },
			// settings
			{ "屏幕亮度", "Brightness" },
			{ "打开手机", "Open key" },
			{ "按键音效", "Key sounds" },
			{ "手柄震动", "Rumble" },
			{ "语言", "Language" },
			{ "自动", "Auto" },
			{ "中文", "中文" },
			{ "手柄打开", "Pad opens" },
			{ "长按十字键下", "Hold D-pad down" },
			{ "长按 View", "Hold View" },
			{ "按下双摇杆", "Click both sticks" },
			// camera / gallery
			{ "取景中…", "Framing…" },
			{ "已保存", "Saved" },
			{ "已保存 · ", "Saved · " },
			{ "保存失败", "Save failed" },
			{ "全部", "All" },
			{ "手机", "Phone" },
			{ "照片", " photos" },
			{ "全部照片", "All photos" },
			{ "未知位置", "Unknown location" },
			{ "没有位置记录的照片", "Photos without a location" },
			{ "%d 张", "%d photos" },
			{ "查看", "View" },
			{ "未知日期", "Unknown date" },
			{ "还没有照片", "No photos yet" },
			{ "手机相机或拍照模式拍的照片会出现在这里", "Phone camera and photo mode shots appear here" },
			{ "这个相册是空的", "This album is empty" },
			{ "无法打开", "Cannot open" },
			{ "再按 Enter 删除（移到回收站）", "Enter again: delete (Recycle Bin)" },
			{ "位置未知", "Location unknown" },
			{ "GPS 无信号", "GPS no signal" },
			{ "北纬", "N" },
			{ "南纬", "S" },
			{ "东经", "E" },
			{ "西经", "W" },
			{ "照片已保存（位置未知）", "Photo saved (location unknown)" },
			{ "照片已记录位置：", "Photo location saved: " },
			// quests / messages
			{ "主线", "Main" },
			{ "派系", "Faction" },
			{ "支线", "Side" },
			{ "任务板", "Missions" },
			{ "活动", "Activities" },
			{ "其他", "Other" },
			{ "新目标：", "New: " },
			{ "已完成：", "Completed: " },
			{ "已失败：", "Failed: " },
			{ "没有进行中的任务", "No active quests" },
			{ "任务详情", "Quest details" },
			{ "◆ 正在追踪", "◆ Tracking" },
			{ "未追踪", "Not tracked" },
			{ "%d 条", "%d" },
			{ "没有消息", "No messages" },
			{ "任务目标更新、升级会出现在这里", "Quest updates and level-ups appear here" },
			{ "升级到 ", "Reached level " },
			{ " 级", "" },
			// character / ship / map / outposts
			{ "姓名", "Name" },
			{ "等级", "Level" },
			{ "经验", "XP" },
			{ "信用点", "Credits" },
			{ "状态", "Status" },
			{ "生命", "Health" },
			{ "氧气", "Oxygen" },
			{ "负重上限", "Carry limit" },
			{ "名称", "Name" },
			{ "位置", "Location" },
			{ "船体", "Hull" },
			{ "护盾", "Shield" },
			{ "跃迁燃料", "Grav fuel" },
			{ "性能", "Performance" },
			{ "跃迁距离", "Jump range" },
			{ " 光年", " LY" },
			{ "货舱容量", "Cargo" },
			{ "反应堆", "Reactor" },
			{ "船员", "Crew" },
			{ "乘客舱位", "Passenger slots" },
			{ "没有家园飞船", "No home ship" },
			{ "当前位置", "Current location" },
			{ "星系", "System" },
			{ "星球", "Planet" },
			{ "太空", "Space" },
			{ "地点", "Place" },
			{ "在飞船上", "Aboard ship" },
			{ "太空中", "In space" },
			{ "地面", "On the ground" },
			{ "无信号", "No signal" },
			{ "家园飞船", "Home ship" },
			{ "停靠", "Docked at" },
			{ "前哨站 ", "Outpost " },
			{ "距离", "Distance" },
			{ "没有找到前哨站", "No outposts found" },
			// contacts
			{ "%d 人", "%d" },
			{ "没有船员", "No crew" },
			{ "分配到家园飞船的船员会出现在这里", "Ship crew and companions appear here" },
			{ "附近 ", "Nearby " },
			{ "已阵亡", "Dead" },
			{ "无法接通", "Unreachable" },
			{ "通话中…", "In call…" },
			{ "正在请求…", "Requesting…" },
			{ "已呼叫，正在赶来", "Called, on the way" },
			{ "“收到，马上到。”", "\"Copy that, on my way.\"" },
			// scanner
			{ "范围 %.0f m", "Range %.0f m" },
			{ "敌对 %d", "Hostile %d" },
			{ "扫描中…", "Scanning…" },
			{ "附近没有发现生命体", "No life signs nearby" },
			{ "前方", "Ahead" },
			{ "右前", "Front right" },
			{ "右侧", "Right" },
			{ "右后", "Rear right" },
			{ "后方", "Behind" },
			{ "左后", "Rear left" },
			{ "左侧", "Left" },
			{ "左前", "Front left" },
			// music
			{ "无法播放 ", "Cannot play " },
			{ "没有音乐", "No music" },
			{ "把 mp3 / wav / wma 文件放进这个文件夹，再打开音乐：", "Put mp3 / wav / wma files in this folder, then reopen Music:" },
			{ "文档\\My Games\\Starfield\\PhoneMusic", "Documents\\My Games\\Starfield\\PhoneMusic" },
			{ "未播放", "Stopped" },
			{ "正在播放", "Playing" },
			{ "已暂停", "Paused" },
			{ "音量 %d%%", "Volume %d%%" },
			{ "音量 100%", "Volume 100%" },
			{ "接下来", "Up next" },
			// pose tuner (dev keys)
			{ "锁骨", "Clavicle" },
			{ "上臂", "Upper arm" },
			{ "前臂", "Forearm" },
			{ "手腕", "Wrist" },
			{ "小键盘调整：", "Numpad tuning: " },
			{ "已重置", "Reset" },
			{ "姿势已保存", "Pose saved" },
			// SolNet browser
			{ "星网", "SolNet" },
			{ "无服务", "No service" },
			{ "飞船中继", "Ship relay" },
			{ "城市网络", "City network" },
			{ "定居点网络", "Settlement network" },
			{ "附近设备", "Nearby devices" },
			{ "没有网站", "No sites" },
			{ "无法连接到星网", "Can't reach SolNet" },
			{ "当前没有信号。回到飞船附近，或去人多的定居点再试。", "No signal here. Get close to your ship, or go where people are, and try again." },
			{ "正在连接…", "Connecting…" },
			{ "离线，暂无内容", "Offline, nothing cached" },
			{ "离线 · 显示的是缓存内容", "Offline · showing cached content" },
			{ "页面不存在。", "Page not found." },
			{ "图片无法加载", "Image could not be loaded" },
			{ "旅行者", "Traveler" },
			// SolNet news (quest log)
			{ "头条", "Headlines" },
			{ "今天星系很平静。去冒险吧，你的故事会出现在这里。", "A quiet day in the Settled Systems. Go make some news; your story will show up here." },
			{ "正在发生", "Developing" },
			{ "近期报道", "Recent stories" },
			{ "独家追踪：", "Exclusive: " },
			{ "：事件告一段落", ": the story wraps up" },
			{ "派系动态：", "Faction watch: " },
			{ "：尘埃落定", ": the dust settles" },
			{ "社区：", "Community: " },
			{ "进行中", "Ongoing" },
			{ "已结束", "Concluded" },
			{ " 条进展", " updates" },
			{ "这篇报道已被删除。", "This story has been taken down." },
			{ "报道", "Story" },
			{ "星联快讯 · ", "Settled News · " },
			{ "本台记者持续关注此事。据知情人士透露，当事人 {name} 仍在行动中。", "Our reporters are following the story. Sources say {name} is still on the case." },
			{ "事件以出人意料的方式收场。", "The story ended in an unexpected way." },
			{ "事件已经结束。以下是本台整理的经过。", "The story is over. Here is what happened." },
			{ "事件经过", "What happened" },
			{ "（未能达成）", " (failed)" },
			{ "最新进展", "Latest" },
			{ "返回头条", "Back to headlines" },
			{ "数据不足", "Not enough data" },
			{ "空间站网络", "Station network" },
			{ "前哨站中继", "Outpost relay" },
			{ "行星网络", "Planet network" },
			// SolNet bank
			{ "开户", "Account opened" },
			{ "请先读取存档。", "Load a save first." },
			{ "账户", "Account" },
			{ "户名", "Holder" },
			{ "余额", "Balance" },
			{ " 信用点", " credits" },
			{ "余额走势（最近 ", "Balance (last " },
			{ " 笔）", " records)" },
			{ "总收入", "Total in" },
			{ "总支出", "Total out" },
			{ "收支明细", "Transactions" },
			{ "读取存档", "Save loaded" },
			{ "还没有记录。", "No records yet." },
			// SolNet shop
			{ "商品已下架。", "This item is no longer sold." },
			{ "返回商城", "Back to the shop" },
			{ "数量", "Quantity" },
			{ "价格", "Price" },
			{ "你的余额", "Your balance" },
			{ "送货地址", "Deliver to" },
			{ " 货舱", " cargo hold" },
			{ "背包", "Your pack" },
			{ "余额不足。", "Not enough credits." },
			{ "确认付款", "Pay now" },
			{ "订单无效。", "Invalid order." },
			{ "网购：", "SolMart: " },
			{ "，已送到", ", delivered to " },
			{ "付款成功", "Payment complete" },
			{ "商品", "Item" },
			{ "已扣除", "Charged" },
			{ "送达", "Delivered to" },
			{ "继续购物", "Keep shopping" },
			{ "查看账户", "View account" },
			// SolNet Crewline
			{ "中立", "Neutral" },
			{ "友谊", "Friendship" },
			{ "好感", "Affection" },
			{ "承诺", "Commitment" },
			{ "在{place}待了一天。还算安静。", "Spent the day at {place}. Quiet enough." },
			{ "又一次跃迁。希望这次的目的地值得。", "Another jump. Hope this one's worth it." },
			{ "检查了一遍装备，一切正常。", "Checked the gear twice. All good." },
			{ "和{name}一起在{planet}跑了一圈，靴子里全是土。", "Ran around {planet} with {name}. My boots are full of dirt." },
			{ "{name}今天的判断不错。记下了。", "{name} made a good call today. Noted." },
			{ "有人问我为什么跟着{name}。我说：总比坐办公室强。", "Someone asked why I follow {name}. Beats a desk job, I said." },
			{ "看着{planet}的地平线，突然觉得这一路很值。", "Looking at the horizon on {planet}, this whole trip feels worth it." },
			{ "{name}，下次着陆前记得吃点东西。", "{name}, eat something before the next landing." },
			{ "今天有点想多说几句。算了，回船上再说。", "Felt like talking more today. Later, on the ship." },
			{ "不管去哪个星系，只要和{name}一起就好。", "Any system is fine, as long as it's with {name}." },
			{ "把今天的星空拍了下来。留给{name}。", "Took a picture of tonight's sky. It's for {name}." },
			{ "{name}，谢谢你。", "{name}, thank you." },
			{ "听说了「{quest}」的事。我们会处理好的。", "Heard about \"{quest}\". We'll handle it." },
			{ "还没有同伴。招募船员或带上同伴后，他们的动态会出现在这里。", "No companions yet. Recruit crew or bring a companion and their posts show up here." },
			{ "动态", "Posts" },
			{ "：", ": " },
			{ "今天 · ", "Today · " },
			{ "好感度", "Affinity" },
			{ "关系", "Relationship" },
			{ "最近动态", "Recent posts" },
			{ "今天", "Today" },
			{ "昨天", "Yesterday" },
			{ "前天", "2 days ago" },
			{ "返回星友圈", "Back to Crewline" },
			{ "找不到这个人。", "Can't find this person." },
			// SolNet job board
			{ "到任务终端接取", "Accept at a mission terminal" },
			{ "已接任务", "Accepted" },
			{ "可接任务", "Open" },
			{ "没有已接的任务。", "No accepted missions." },
			{ "附近没有可接的任务。", "No open missions." },
			{ "这个任务已经下架。", "This mission is gone." },
			{ "进行中 · 追踪中", "Ongoing · tracked" },
			{ "已完成", "Completed" },
			{ "可接", "Open" },
			{ "目标", "Objectives" },
			{ "到任务终端接取这个任务后，目标会显示在这里。", "Accept this mission at a mission terminal and its objectives show up here." },
			{ "返回任务板", "Back to the job board" },
			{ "已经发送过接取请求。", "The accept request was already sent." },
			{ "正在接取…收起手机后会弹出确认框。", "Accepting… the confirmation box appears once the phone is away." },
			{ "接取后，目标会显示在这里。", "Its objectives show up here once accepted." },
			{ "远程接取", "Accept remotely" },
			{ "订单已过期。", "This order has expired." },
			{ "搜索中…", "Searching…" },
			{ "正在搜索信号…", "Looking for a signal…" },
			{ "图片加载中…", "Loading image…" },
			{ "账号", "Account no." },
			{ "时间线", "Timelines" },
			{ "当前：分支 ", "Current: branch " },
			{ "，共 ", " of " },
			{ " 条", "" },
			{ "全部记录", "All records" },
			{ " 笔", " records" },
			{ "第 %zu 页 / 共 %zu 页", "Page %zu of %zu" },
			{ "更早的记录", "Older" },
			{ "较新的记录", "Newer" },
			{ "返回账户", "Back to the account" },
			{ "读取较早的存档时，余额会回到过去，之后的收支记在新的分支上。当前时间线 = 当前分支 + 它的祖先分支（到分叉点为止）。",
				"Loading an older save takes your balance back in time; what happens next is recorded on a new branch. The current timeline is the current branch plus its ancestors up to where it forked." },
			{ "分支 ", "Branch " },
			{ "（当前）", " (current)" },
			{ "（当前时间线的祖先）", " (on the current timeline)" },
			{ "开始于", "Started" },
			{ "来源", "From" },
			{ "新游戏", "New game" },
			{ "来源未知", "Unknown origin" },
			{ "余额对不上", "Balance did not match: corrected" },
			{ "导入的旧记录", "Imported old records" },
			{ "最后余额", "Last balance" },
			// job boards
			{ "已接 %d · 可接 %d", "%d accepted · %d open" },
			{ " 任务板", " board" },
			{ "联合殖民地", "United Colonies" },
			{ "自由星系联合体", "Freestar Collective" },
			{ "龙神工业", "Ryujin Industries" },
			{ "猩红舰队", "Crimson Fleet" },
			{ "星座", "Constellation" },
			{ "通用", "General" },
			{ "赏金", "Bounty" },
			{ "货运", "Cargo" },
			{ "载客", "Passengers" },
			{ "勘测", "Survey" },
			{ "补给", "Supply" },
			{ "走私", "Smuggling" },
			{ "劫掠", "Piracy" },
			{ "盗窃", "Theft" },
			{ "救援", "Rescue" },
			{ "狩猎", "Hunt" },
			{ "本地", "Local" },
			{ "这个任务板现在没有可接的任务。", "No open missions on this board right now." },
			{ "类型", "Type" },
			{ "接取后，目标会显示在这里，并自动追踪。", "Once accepted, its objectives show up here and it is tracked." },
			// SSNN
			{ "没有找到 SSNN 数据（ssnn.tsv）。", "SSNN data (ssnn.tsv) not found." },
			{ "正在连接 SSNN…", "Connecting to SSNN…" },
			{ "无法读取游戏的本地化文件：", "Cannot read the game's localization file: " },
			{ "早前", "Earlier" },
			{ "暂时没有头条。", "No headlines yet." },
			{ "滚动新闻", "News" },
			{ "赞助", "Sponsored" },
			{ "这条新闻还没有播出。", "This story has not aired yet." },
			{ "返回 SSNN", "Back to SSNN" },
			// Crewline
			{ "飞船", "Ship" },
			{ "你还不认识任何人。招募船员、带上同伴，或者和人聊聊天，他们的动态就会出现在这里。",
				"You don't know anyone yet. Recruit crew, bring a companion or talk to people, and their posts show up here." },
			{ "认识的人", "People you know" },
			{ "认识于 ", "Met at " },
			{ "认识于", "Met at" },
			{ "熟人", "Acquaintance" },
			{ "时间", "When" },
			{ "最近没有发帖。", "No posts lately." },
			{ "还没有人发帖。", "Nobody has posted yet." },
			{ "查看全部头条", "All headlines" },
			{ "连接终端，刷新任务", "Connect to the terminal: new missions" },
			{ "和在终端前打开任务板一样，会重新生成可接任务", "Like opening the board at its terminal: open missions are made again" },
			{ "刚刚刷新过，请稍后再试。", "Refreshed a moment ago. Try again shortly." },
			{ "已连接终端，正在生成任务。几秒后回到任务板查看。", "Connected to the terminal; missions are being made. Check the board again in a few seconds." },
			{ "查看全部滚动新闻", "All news" },
			{ "听说{name}接手了「{quest}」。需要人手的话，算我一个。", "Heard {name} took on \"{quest}\". Need a hand? Count me in." },
			{ "「{quest}」？这活可不轻松。{name}，小心点。", "\"{quest}\"? That's no easy job. Careful, {name}." },
			{ "刚看到{name}的新目标：{goal}。祝顺利。", "Just saw {name}'s new goal: {goal}. Good luck." },
			{ "又有新麻烦找上{name}了——「{quest}」。我们什么时候出发？", "New trouble found {name} again: \"{quest}\". When do we leave?" },
			{ "{name}最近在忙「{quest}」。我帮忙查了点资料。", "{name}'s busy with \"{quest}\". I dug up some info." },
			{ "「{quest}」……我有种预感，这事没那么简单。", "\"{quest}\"... I have a feeling it's not that simple." },
			{ "「{quest}」这一步搞定了：{goal}。干得漂亮，{name}。", "\"{quest}\": {goal}. Done. Nice work, {name}." },
			{ "{name}又办成了一件事。{goal}——这事我能吹好几天。", "{name} did it again. {goal}. I'll be bragging for days." },
			{ "听说「{quest}」有进展了。今晚请大家喝一杯？", "Heard \"{quest}\" moved forward. Drinks tonight?" },
			{ "看到{name}完成了「{quest}」的目标，我就知道没跟错人。", "Seeing {name} get \"{quest}\" done, I know I picked the right crew." },
			{ "{goal}。就这么简单？{name}从不让人失望。", "{goal}. That easy? {name} never disappoints." },
			{ "「{quest}」又往前推了一步。继续！", "\"{quest}\" moves another step. Keep going!" },
			{ "「{quest}」没成……没关系，{name}，下次一定。", "\"{quest}\" didn't work out... It's fine, {name}. Next time." },
			{ "失败也是经验。{goal}这一步，我们换个办法。", "Failing teaches too. {goal}: we'll try another way." },
			{ "有时候事情就是不顺。{name}，别太往心里去。", "Sometimes things just go wrong. Don't take it hard, {name}." },
			{ "{name}升到 {level} 级了！我就说这人有前途。", "{name} hit level {level}! Told you they'd go far." },
			{ "{level} 级的{name}。下次出任务我可以少操点心了。", "{name} at level {level}. Less for me to worry about next mission." },
			{ "又变强了，{name}。{level} 级，恭喜。", "Stronger again, {name}. Level {level}, congrats." },
			{ "庆祝{name}达到 {level} 级——这次我请客。", "To {name} reaching level {level}. My treat." },
			{ "到{at}了。空气闻起来不一样。", "Made it to {at}. The air smells different." },
			{ "{name}带我们来了{at}。先找个地方补给。", "{name} brought us to {at}. Let's resupply first." },
			{ "第一次来{at}？我有个老朋友在这儿。", "First time at {at}? I have an old friend here." },
			{ "{at}的风景不错，拍了张照。", "Nice view at {at}. Took a picture." },
			{ "降落在{at}。有人想先去酒吧吗？", "Landed at {at}. Bar first, anyone?" },
			{ "{at}……希望这次一切顺利。", "{at}... hope it all goes well this time." },
			{ "{name}又在星网商城下单了：{item}。钱包还好吗？", "{name} ordered from SolMart again: {item}. How's the wallet?" },
			{ "收到一批货：{item}。货舱快满了，{name}。", "Delivery in: {item}. The hold's getting full, {name}." },
			{ "{item}到了。有备无患。", "{item} arrived. Better safe than sorry." },
			{ "{name}在{at}拍了张照片。构图不错嘛。", "{name} took a photo at {at}. Nice framing." },
			{ "又被{name}拍进照片里了。下次提前说一声！", "Caught in {name}'s photo again. Warn me next time!" },
			{ "{at}的照片我收藏了。", "Saved the photo from {at}." },
			{ "接了个新活：「{quest}」。报酬应该不错。", "New job: \"{quest}\". Should pay well." },
			{ "{name}从任务板上挑了「{quest}」。我去准备装备。", "{name} picked \"{quest}\" off the board. I'll get the gear." },
			{ "「{quest}」……听起来有点意思。", "\"{quest}\"... sounds interesting." },
			{ "又一单生意：「{quest}」。出发！", "Another contract: \"{quest}\". Let's go!" },
			{ "{name}认识了{who}。人脉越来越广了。", "{name} met {who}. The network keeps growing." },
			{ "看到{name}在和{who}聊天。新朋友？", "Saw {name} chatting with {who}. New friend?" },
			{ "{who}？我听说过这个人。", "{who}? I've heard of them." },
			{ "刚在 SSNN 上看到：{headline}", "Just saw on SSNN: {headline}" },
			{ "SSNN 报道了：{headline} 这事你们怎么看？", "SSNN reports: {headline} What do you think?" },
			{ "{headline}——星系里总有新鲜事。", "{headline} Never a dull day in the Settled Systems." },
			{ "有人看到这条新闻了吗？{headline}", "Anyone see this? {headline}" },
			{ "又是普通的一天。检查装备，吃饭，睡觉。", "Another ordinary day. Check gear, eat, sleep." },
			{ "在{place}附近转了转。", "Took a walk around {place}." },
			{ "和{name}一起出任务总有意外收获。", "Missions with {name} always turn up something." },
			{ "有{name}在，我睡得踏实多了。", "With {name} around, I sleep better." },
			{ "{name}，今天也辛苦了。", "{name}, thanks for today." },
			{ "{where}今天很热闹。", "Busy day at {where}." },
			{ "还记得在{where}遇到的那个旅行者吗？就是{name}。", "Remember the traveler I met at {where}? That's {name}." },
			{ "{where}的物价又涨了。", "Prices at {where} went up again." },
			{ "今天在{where}值班，平安无事。", "On shift at {where} today. All quiet." },
			{ "好久没见到{name}了，下次来{where}找我。", "Haven't seen {name} in a while. Stop by {where} next time." },
			{ "听说外面不太平。还是{where}待着舒服。", "Heard it's rough out there. {where} suits me fine." },
			{ "收起手机后，游戏会弹出确认框", "The game asks to confirm once the phone is away" },
			{ "可远程接取", "Can be accepted remotely" },
		};
		return t;
	}

	constexpr const char* kMonthsEn[] = { "January", "February", "March", "April", "May", "June", "July", "August",
		"September", "October", "November", "December" };
	constexpr const char* kWeekZh[] = { "日", "一", "二", "三", "四", "五", "六" };
	constexpr const char* kWeekZhLong[] = { "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六" };
	constexpr const char* kWeekEn[] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
	constexpr const char* kWeekEnLong[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
}

namespace Lang
{
	void SetMode(int a_mode) { g_mode = (a_mode < 0 || a_mode > 2) ? 2 : a_mode; }
	int  Mode() { return g_mode.load(); }

	const char* ModeName(int a_mode)
	{
		switch (a_mode) {
		case 1: return "中文";
		case 2: return "English";
		default: return Tr("自动");
		}
	}

	void SetGameEnglish(bool a_english) { g_gameEnglish = a_english; }

	bool English()
	{
		const int m = g_mode.load();
		return m == 2 || (m == 0 && g_gameEnglish.load());
	}

	std::string Date(unsigned a_year, unsigned a_m0, unsigned a_day)
	{
		char buf[64];
		if (English()) std::snprintf(buf, sizeof(buf), "%.3s %u, %u", kMonthsEn[a_m0 % 12], a_day, a_year);
		else std::snprintf(buf, sizeof(buf), "%u年%u月%u日", a_year, a_m0 + 1, a_day);
		return buf;
	}

	std::string MonthDay(unsigned a_m0, unsigned a_day)
	{
		char buf[32];
		if (English()) std::snprintf(buf, sizeof(buf), "%.3s %u", kMonthsEn[a_m0 % 12], a_day);
		else std::snprintf(buf, sizeof(buf), "%u月%u日", a_m0 + 1, a_day);
		return buf;
	}

	std::string Month(unsigned a_m0)
	{
		char buf[32];
		if (English()) std::snprintf(buf, sizeof(buf), "%s", kMonthsEn[a_m0 % 12]);
		else std::snprintf(buf, sizeof(buf), "%u月", a_m0 + 1);
		return buf;
	}

	std::string Year(unsigned a_year)
	{
		char buf[16];
		std::snprintf(buf, sizeof(buf), English() ? "%u" : "%u年", a_year);
		return buf;
	}

	const char* WeekdayShort(int a_wd) { return (English() ? kWeekEn : kWeekZh)[((a_wd % 7) + 7) % 7]; }
	const char* WeekdayLong(int a_wd) { return (English() ? kWeekEnLong : kWeekZhLong)[((a_wd % 7) + 7) % 7]; }
}

const char* Tr(const char* a_zh)
{
	if (!a_zh || !Lang::English()) {
		return a_zh;
	}
	const auto& t = Table();
	const auto  it = t.find(a_zh);
	return it == t.end() ? a_zh : it->second;
}
