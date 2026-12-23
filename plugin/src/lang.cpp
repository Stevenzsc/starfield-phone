// Phone UI translations: Chinese source text -> English (compiled in) or another language (a file read by Lang::Init).

#include "lang.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace
{
	std::atomic_int g_mode{ 2 };  // English unless the ini says otherwise

	// runtime translations (Lang::AddRuntime): never removed, so Tr's pointers stay valid
	std::mutex                                       g_runtimeLock;
	std::deque<std::string>                          g_runtimeText;
	std::map<std::string, const char*, std::less<>> g_runtime;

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
			{ "哨站", "Outposts" },
			{ "档案", "Profile" },
			{ "切换", "Switch" },
			// Music app glyphs when the icon font is missing
			{ "乐", "♪" },
			{ "停", "II" },
			{ "播", ">" },
			// SolNet browser
			{ "搜索星网…", "Search SolNet..." },
			{ "支持拼音首字母", "Words or pinyin initials" },
			{ "收藏夹", "Favorites" },
			{ "最近访问", "Recent" },
			{ "网站", "Sites" },
			{ "资讯", "News & info" },
			{ "生活", "Living" },
			{ "社交与工作", "Social & work" },
			{ "更多网站", "More sites" },
			{ "移除", "Remove" },
			{ "输入关键词或拼音首字母", "Type a word or pinyin initials" },
			{ "输入", "Type" },
			{ "广告", "Ad" },
			{ "关闭", "Close" },
			{ "后退 / 收藏", "Prev / Fav" },
			{ "后退 / 取消收藏", "Prev / Unfav" },
			{ "取消收藏", "Unfavorite" },
			{ "收藏", "Favorite" },
			{ "星搜：", "Search: " },
			// forum and mail
			{ "{n} 赞", "{n} likes" },
			{ "版块", "Boards" },
			{ "{n} 个帖子", "{n} threads" },
			{ "最新帖子", "Latest threads" },
			{ "版块不存在。", "No such board." },
			{ "返回论坛", "Back to the forum" },
			{ "{n} 回复", "{n} replies" },
			{ "回复（{n}）", "Replies ({n})" },
			{ "返回版块", "Back to the board" },
			{ "帖子不存在或已被删除。", "This thread does not exist or was deleted." },
			{ "{n} 封未读", "{n} unread" },
			{ "没有未读邮件", "No unread mail" },
			{ "可能是垃圾邮件", "possibly spam" },
			{ "邮件不存在。", "No such mail." },
			{ "返回收件箱", "Back to the inbox" },
			{ "收件箱是空的。", "The inbox is empty." },
			{ "删除这封邮件", "Delete this mail" },
			{ "删除这封邮件？", "Delete this mail?" },
			{ "删除后无法恢复。", "A deleted mail cannot be restored." },
			{ "返回邮件", "Back to the mail" },
			{ "邮件已删除。", "Mail deleted." },
			{ "发件人", "From" },
			{ "日期", "Date" },
			{ "星邮提示：这封邮件可能是垃圾邮件，请勿付款或回复。", "SolMail: this may be spam. Don't pay or reply." },
			// search
			{ "请输入关键词。", "Type something to search for." },
			{ "重新搜索", "New search" },
			{ "星际论坛", "Starboard Forum" },
			{ "星邮", "SolMail" },
			{ "没有找到与“{q}”相关的结果。", "Nothing found for \"{q}\"." },
			{ "找到 {n} 条与“{q}”相关的结果", "{n} results for \"{q}\"" },
			{ "去论坛提问", "Ask on the forum" },
			{ "你附近", "Near you" },
			{ "热门搜索", "Popular search" },
			// market
			{ "你身上没有可以出售的物品。", "You carry nothing to sell." },
			{ "全部估价", "Total value" },
			{ "你的物品", "Your items" },
			{ "每件 {p} 信用币 · 共 {t}", "{p} credits each · {t} in all" },
			{ "你已经没有这件物品了。", "You no longer have this item." },
			{ "返回二手市场", "Back to the market" },
			{ "持有", "You have" },
			{ "物品价值", "Item value" },
			{ "买家出价", "Buyer offers" },
			{ " 信用币 / 件", " credits each" },
			{ "你身上的数量不够了。", "You don't have that many any more." },
			{ "二手市场：", "Market: " },
			{ "成交", "Sold" },
			{ "物品", "Item" },
			{ "到账", "Paid in" },
			{ "继续出售", "Sell more" },
			{ "出售", "Sell" },
			{ "出售一半", "Sell half" },
			{ "全部出售", "Sell all" },
			{ "约 {n} 分钟", "about {n} min" },
			{ "约 {n} 小时", "about {n} h" },
			{ "二手市场成交：", "Market sale: " },
			{ "挂单中", "Listed" },
			{ "最多同时挂 {n} 件物品。撤回一件或等它成交后再挂。", "Up to {n} items can be on sale at once. Take one back or wait for a sale." },
			{ "等待买家，", "waiting for a buyer, " },
			{ "选中可撤回", "select to withdraw" },
			{ "最近成交", "Recently sold" },
			{ "商店收购价 {p} 信用币 / 件", "Trader price {p} credits each" },
			{ "挂单价", "Listing price" },
			{ "挂单价和商店收购价相同（含你的商贸技能）。物品挂出后离开背包，买家几小时内（游戏时间）付款；成交前可以撤回。", "Priced like a trader would pay you (Commerce included). Listed items leave your pack; a buyer pays within a few in-game hours. You can withdraw before it sells." },
			{ "挂出", "List" },
			{ "挂出一半", "List half" },
			{ "全部挂出", "List all" },
			{ "已挂出", "Listed" },
			{ "预计成交", "Expected sale" },
			{ "成交后信用币自动到账，并会收到星邮通知。", "The credits arrive by themselves when it sells, with a SolMail receipt." },
			{ "继续挂单", "List more" },
			{ "已经成交，无法撤回。", "Already sold; it can't be withdrawn." },
			{ "这笔挂单已经撤回了。", "This listing was already withdrawn." },
			{ "已撤回", "Withdrawn" },
			{ "物品已放回你的背包。", "The items are back in your pack." },
			{ "查看广告", "View ad" },
			{ "确定", "OK" },
			{ "调整数量", "Amount" },
			{ "应用设置", "App settings" },
			{ "没有应用设置", "No installed app has settings." },
			{ "头像", "Photo" },
			{ "设为头像", "Set as photo" },
			{ "选择头像", "Choose a photo" },
			{ "无头像", "No photo" },
			{ "音源", "Source" },
			{ "随机播放", "Shuffle" },
			{ "系统媒体", "System media" },
			{ "本地音乐", "My music" },
			{ "无法读取系统媒体", "Can't read the system's media" },
			{ "没有正在播放的媒体", "Nothing is playing" },
			{ "在 Spotify、网易云音乐、浏览器等应用里播放后，会显示在这里。", "Play something in Spotify, NetEase Cloud Music, a browser or another app and it shows up here." },
			{ "音量在 %s 里调节", "Change the volume in %s" },
			{ "网易云音乐", "NetEase Cloud Music" },
			{ "QQ音乐", "QQ Music" },
			{ "酷狗音乐", "Kugou Music" },
			{ "确认", "Confirm" },
			{ "搜索物品：", "Items: " },
			{ "搜索：", "Search: " },
			{ "重新搜索…", "Search again..." },
			{ "英文按整词，拼音输全部首字母或完整拼音", "Whole English words, or pinyin initials / syllables" },
			{ "搜索结果", "Results" },
			{ "你身上没有符合的物品。", "Nothing you carry matches." },
			{ "搜索物品…", "Search your items..." },
			{ "武器", "Weapons" },
			{ "装备", "Apparel" },
			{ "资源", "Resources" },
			{ "垃圾", "Junk" },
			{ "杂物", "Misc" },
			{ "弹药", "Ammo" },
			{ "还有 {n} 件，用搜索查找。", "{n} more; use the search to find them." },
			{ "挂出数量", "Amount to list" },
			{ "挂出 {n} 件 · 共 {total} 信用币 · 确认挂出", "List {n} for {total} credits · Confirm to list" },
			{ "按基础型号计价，改装和传奇词条不计入价格。身上穿戴的那一件不会挂出。", "Priced as the base model; mods and legendary effects do not count. The one you have equipped stays with you." },
			{ "任务简介", "Briefing" },
			{ "没有这个任务板。", "No such board." },
			{ "那里", "that place" },
			{ "的任务只在你身处", " missions only come up while you are in " },
			{ "时生成（游戏规则），远程刷新不了。到了那里再刷新，或直接用当地的终端。", " (a game rule), so they can't be refreshed from afar. Refresh once you are there, or use the local terminal." },
			{ "这里附近没有发布任务的地方。去一座城市或定居点再刷新。", "No place nearby posts missions. Refresh in a city or settlement." },
			{ "终端暂时无法连接，稍后再试。", "The terminal can't be reached right now. Try again later." },
			{ "按顺序输入名字、拼音或首字母中的几个字母", "A few letters of the name, its pinyin or initials, in order" },
			{ "蹲下时无法使用手机", "Can't use the phone while crouching" },
			{ "请先收起武器", "Put your weapon away first" },
			{ "无法连接终端：不知道你现在的位置。", "Can't reach the terminal: your location is unknown." },
			{ "二手市场交易失败：", "Market sale failed: " },
			{ "交易失败", "Sale failed" },
			{ "稀有度", "Rarity" },
			{ "传奇词条", "Legendary effects" },
			{ "已挂单", "Listed" },
			{ "挂单价和商店收购价相同（含你的商贸技能）。物品留在背包里，买家几小时内（游戏时间）付款时才扣除；到时背包里不够，交易失败。成交前可以撤回。", "Priced like a trader would pay you (Commerce included). The items stay in your pack and are taken when a buyer pays within a few in-game hours; if they are gone by then, the sale fails. You can withdraw before it sells." },
			{ "你身上有这件物品的多个不同版本，无法确定成交时扣除哪一件，所以暂时不能挂出。先把其他版本放进飞船货舱再来。", "You carry several versions of this item and the sale can't tell which one to take, so it can't be listed now. Put the other versions in your ship's hold first." },
			{ "这件物品已经全部挂出了。", "All of these are listed already." },
			{ "物品留在你的背包里，成交时才扣除，信用币自动到账并会收到星邮通知。到时背包里不够，交易失败。", "The items stay in your pack and are taken when it sells; the credits arrive by themselves with a SolMail receipt. If they are gone by then, the sale fails." },
			{ "这笔挂单已经结束了。", "This listing has already ended." },
			{ "挂单已撤回，物品在你的背包里。", "Listing withdrawn. The items are in your pack." },
			// bounties
			{ "通缉记录", "Your bounties" },
			{ "悬赏 {n} 信用币 · 在线缴清", "Bounty {n} credits · pay online" },
			{ "悬赏 {n} 信用币（余额不足）", "Bounty {n} credits (not enough credits)" },
			{ "你目前没有被任何势力通缉。保持下去。", "Nobody wants you right now. Keep it that way." },
			{ "各地执法", "Jurisdictions" },
			{ "无记录", "Clean" },
			{ "请求无效。", "Invalid request." },
			{ "返回通缉查询", "Back to bounty lookup" },
			{ "罚款：", "Fine: " },
			{ "罚款已缴清", "Fine paid" },
			{ "缴款未完成", "Payment not completed" },
			{ "势力", "Faction" },
			{ "金额", "Amount" },
			{ "执法系统没有接受这笔付款，请稍后再试，或者当面缴纳。", "The law office did not accept the payment. Try again later, or pay in person." },
			{ "没有需要缴纳的罚款。", "There is no fine to pay." },
			{ "余额不足。", "Not enough credits." },
			// weather
			{ "你在太空中，这里没有天气。", "You're in space. No weather here." },
			{ "气温", "Temperature" },
			{ "重力", "Gravity" },
			{ "气压", "Pressure" },
			{ "无大气", "No atmosphere" },
			{ "一天长度", "Day length" },
			{ "%.1f 小时", "%.1f hours" },
			{ "当地时间（估算）", "Local time (estimate)" },
			{ "勘探进度", "Surveyed" },
			{ "未来三天", "Next three days" },
			{ "没有大气，也就没有天气。注意辐射和温差。", "No air, no weather. Mind the radiation and the temperature swings." },
			{ "预报由星网气象站根据星球环境推算，仅供参考。", "Forecast estimated by SolNet weather from the planet's environment. For reference only." },
			{ "明天", "Tomorrow" },
			{ "后天", "Day after" },
			{ "暴风雪", "Blizzard" },
			{ "冰晶雾", "Ice fog" },
			{ "晴，极寒", "Clear, bitter cold" },
			{ "大风，极寒", "Windy, bitter cold" },
			{ "酷热", "Scorching" },
			{ "沙尘暴", "Dust storm" },
			{ "晴，高温", "Clear, hot" },
			{ "热浪", "Heat wave" },
			{ "晴", "Clear" },
			{ "多云", "Cloudy" },
			{ "小雨", "Light rain" },
			{ "大风", "Windy" },
			{ "雾", "Fog" },
			{ "雷阵雨", "Thunderstorms" },
			// keyboard
			{ "空格", "Space" },
			{ "搜索", "Go" },
			// real estate
			{ "我的房产", "Your homes" },
			{ "你还没有自己的房子。", "You don't own a home yet." },
			{ "已拥有", "Owned" },
			{ "在售房源", "For sale" },
			{ "非卖品，完成当地任务获得", "Not for sale: earned through local quests" },
			{ "差 ", "short " },
			{ "二手市场 · 持有 {n}", "Market · you have {n}" },
			{ "星际地产", "Settled Realty" },
			{ "星联执法 · 通缉查询", "Settled Systems Law · bounties" },
			{ "星球天气", "Planet Weather" },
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
			{ "切歌", "Next" },
			{ "暂停", "Pause" },
			{ "播放", "Play" },
			{ "音量", "Volume" },
			// status bar / common
			{ "星联", "SolNet" },
			{ "读取中…", "Loading…" },
			// StarSpot (apps/reviews.cpp)
			{ "星点评", "StarSpot" },
			{ "暂无点评", "No reviews yet" },
			{ "%.1f★ · %d 条点评", "%.1f★ · %d reviews" },
			{ "%.1f · %d 条点评", "%.1f · %d reviews" },
			{ "你已到达", "You're here" },
			{ "已歇业", "Closed" },
			{ "最近新点评", "Recent reviews" },
			{ "新", "New" },
			{ "店主回复", "Owner's reply" },
			{ "此刻", "Right now" },
			{ "我", "Me" },
			{ "我的点评", "My review" },
			{ "回复", "replied" },
			{ "写点评", "Write a review" },
			{ "修改我的点评", "Edit my review" },
			{ "←→ 调整星级", "←→ change the rating" },
			{ "←→ 换一句（%d/%d）", "←→ another line (%d/%d)" },
			{ "发布", "Post" },
			{ "店家和其他顾客可能会回复", "The owner and other customers may reply" },
			{ "有人在点评里提到了你", "Someone mentioned you in a review" },
			{ "发现新店", "New find" },
			{ "店主回复了你的点评", "The owner answered your review" },
			{ "有人回复了你的点评", "Someone answered your review" },
			{ "有新点评", "New review" },
			{ "冷清", "Quiet" },
			{ "人不多", "A few people" },
			{ "客人不少", "Fairly busy" },
			{ "高峰时段 · 可能要排队", "Peak hours · expect a queue" },
			{ "排序", "Sort" },
			{ "没有找到点评数据。请检查 Data\\SFSE\\Plugins\\PhoneTest\\reviews 文件夹。", "No review data found. Check the Data\\SFSE\\Plugins\\PhoneTest\\reviews folder." },
			{ "你在这里", "You are here" },
			{ "附近", "Nearby" },
			{ "附近没有收录的店铺。到城市或空间站里看看吧。", "No listed shops nearby. Try a city or a station." },
			{ "附近全部店铺", "All shops nearby" },
			{ "榜单", "Charts" },
			{ "好评榜", "Top rated" },
			{ "殖民星系评分最高的店", "The best-rated places in the Settled Systems" },
			{ "常驻点评人", "Regular reviewers" },
			{ "跟着老饕和老兵逛遍星系", "Follow the foodies and old hands around the stars" },
			{ "全部店铺", "All shops" },
			{ "分类", "Categories" },
			{ "%d 家店", "%d shops" },
			{ "评分", "Rating" },
			{ "查询中…", "Checking…" },
			{ "信用点", "credits" },
			{ "到店后可查看", "Visible once you're there" },
			{ "商人余额", "Merchant's credits" },
			{ "你正在这家店里。", "You are in this shop." },
			{ "排序：最新", "Sort: newest" },
			{ "排序：好评优先", "Sort: best first" },
			{ "排序：差评优先", "Sort: worst first" },
			{ "点评（%d）", "Reviews (%d)" },
			{ "点评数", "Reviews" },
			{ "平均打分", "Average rating" },
			{ "身份", "Status" },
			{ "TA 的点评", "Their reviews" },
			{ "%d 条点评 · %d 家店", "%d reviews · %d shops" },
			{ "这里还没有店铺。", "No shops here yet." },
			{ "到店提醒", "Shop arrival note" },
			{ "星点评需要星网信号。回到飞船附近，或去人多的定居点再试。", "StarSpot needs a SolNet signal. Go back near your ship, or try a busy settlement." },
			// App settings: StarSpot, Messages, Scanner
			{ "仅手机拿出时", "Phone out only" },
			{ "仅手机收起时", "Phone away only" },
			{ "5 分钟", "5 min" },
			{ "15 分钟", "15 min" },
			{ "30 分钟", "30 min" },
			{ "1 小时", "1 hour" },
			{ "跟随手机", "Phone" },
			{ "最新", "Newest" },
			{ "好评优先", "Best first" },
			{ "差评优先", "Worst first" },
			{ "同一家店再次提醒", "Repeat after" },
			{ "随任务变化的点评", "Quest reviews" },
			{ "显示", "Show" },
			{ "隐藏", "Hide" },
			{ "点评语言", "Review language" },
			{ "默认排序", "Default order" },
			{ "新任务目标", "New objectives" },
			{ "目标完成或失败", "Objective results" },
			{ "角色升级", "Level ups" },
			{ "电量提醒", "Battery warnings" },
			{ "应用通知", "App notifications" },
			{ "消息横幅", "Message banner" },
			{ "最多保留", "Keep at most" },
			{ "扫描范围", "Scan range" },
			{ "显示尸体", "Show the dead" },
			{ "显示其他人", "Show everyone else" },
			{ "加载中…", "Loading…" },
			{ "应用出错，已停止响应。", "The app ran into an error and stopped responding." },
			{ "即将推出", "Coming soon" },
			{ "暂无数据", "No data" },
			{ "开", "On" },
			{ "关", "Off" },
			// home widgets (cards; Settings > Home widgets)
			{ "%d 条未读", "%d unread" },
			{ "未在播放", "Nothing playing" },
			{ "播放中", "Playing" },
			{ "%d 个进行中", "%d active" },
			{ "桌面小插件", "Home widgets" },
			{ "显示 / 隐藏", "Show / hide" },
			{ "最多显示 4 个，先隐藏一个", "Four at most: hide one first" },
			{ "显示在第一页的应用上方，按选择的顺序排列", "Shown above the apps on the first page, in the order picked" },
			{ "显示 · 第 %d 个", "Shown · #%d" },
			// Settings: About phone
			{ "关于手机", "About phone" },
			{ "设备", "Device" },
			{ "系统", "System" },
			{ "版本", "Version" },
			{ "构建", "Build" },
			{ "内置应用", "Built-in apps" },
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
			{ "鼠标控制", "Mouse" },
			{ "光标", "Cursor" },
			{ "光标速度", "Cursor speed" },
			{ "左键", "LMB" },
			{ "右键", "RMB" },
			{ "滚轮", "Wheel" },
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
			{ "信用币", "Credits" },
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
			{ "哨站 ", "Outpost " },
			{ "距离", "Distance" },
			{ "没有找到哨站", "No outposts found" },
			// contacts
			{ "%d 人", "%d" },
			{ "没有船员", "No crew" },
			{ "家园飞船的船员和跟随你的同伴会出现在这里", "Ship crew and companions appear here" },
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
			{ "把 mp3 / m4a / flac / wav / wma 文件放进这个文件夹，再打开音乐：", "Put mp3 / m4a / flac / wav / wma files in this folder, then reopen Music:" },
			{ "%d 首", "%d tracks" },
			{ "自上次充满", "Since full charge" },
			{ "主屏幕", "Home screen" },
			{ "后台音乐", "Music playback" },
			{ "待机", "Standby" },
			{ "亮屏", "Screen on" },
			{ "还没有用过电", "No battery used yet" },
			{ "电池消耗已关闭（设置）", "Battery drain is off (Settings)" },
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
			{ "定居快讯 · ", "Settled News · " },
			{ "本台记者持续关注此事。据知情人士透露，当事人 {name} 仍在行动中。", "Our reporters are following the story. Sources say {name} is still on the case." },
			{ "事件以出人意料的方式收场。", "The story ended in an unexpected way." },
			{ "事件已经结束。以下是本台整理的经过。", "The story is over. Here is what happened." },
			{ "事件经过", "What happened" },
			{ "（未能达成）", " (failed)" },
			{ "最新进展", "Latest" },
			{ "返回头条", "Back to headlines" },
			{ "数据不足", "Not enough data" },
			{ "空间站网络", "Station network" },
			{ "哨站中继", "Outpost relay" },
			{ "行星网络", "Planet network" },
			// SolNet bank
			{ "开户", "Account opened" },
			{ "请先读取存档。", "Load a save first." },
			{ "账户", "Account" },
			{ "户名", "Holder" },
			{ "余额", "Balance" },
			{ " 信用币", " credits" },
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
			// battery / Charge app
			{ "充电", "Charge" },
			{ "电池消耗", "Battery drain" },
			{ "轻度", "Light" },
			{ "真实", "Realistic" },
			{ "收起", "Put away" },
			{ "电量耗尽", "Battery empty" },
			{ "连接充电器", "Connect charger" },
			{ "已找到充电器", "Charger found" },
			{ "附近没有充电器", "No charger here" },
			{ "仅限哨站、家园飞船和房产", "Outposts, home ship and houses only" },
			{ "充电中…按任意键", "Charging... press any key" },
			{ "手机已充满", "Phone fully charged" },
			{ "手机黑屏：屏幕贴图被缩小成了 %ux%u（应为 %ux%u）", "Phone screen is black: its texture was shrunk to %ux%u (should be %ux%u)" },
			{ "贴图优化 mod 改了 PhoneScreenTest.dds：让它跳过这个文件，再重装 StarPhone", "A texture optimizer changed PhoneScreenTest.dds: exclude that file, then reinstall StarPhone" },
			{ "手机黑屏：屏幕贴图被转换成了压缩格式", "Phone screen is black: its texture was converted to a compressed format" },
			{ "贴图压缩工具改了 PhoneScreenTest.dds：让它跳过这个文件，再重装 StarPhone", "A texture compressor changed PhoneScreenTest.dds: exclude that file, then reinstall StarPhone" },
			{ "手机黑屏：屏幕组件无法启动（D3D12）", "Phone screen is black: the screen writer could not start (D3D12)" },
			{ "详情见 PhoneTest.log", "Details in PhoneTest.log" },
			{ "手机黑屏：游戏没有加载手机屏幕贴图", "Phone screen is black: the game never loaded the phone's screen texture" },
			{ "可能与 OptiScaler、帧生成、ReShade 等图形 mod 冲突，或贴图文件没有安装", "Possibly a conflict with a graphics mod (OptiScaler, frame generation, ReShade), or the texture file is not installed" },
			{ "把 StarPhone 的 Textures、Meshes、Materials 文件夹放进 文档\\My Games\\Starfield\\Data", "Move StarPhone's Textures, Meshes and Materials folders into Documents\\My Games\\Starfield\\Data" },
			{ "电量低", "Low battery" },
			{ "剩余 20%。到哨站、家园飞船或房产用“充电”充满。", "20% left. Use Charge at an outpost, your home ship or a house." },
			{ "剩余 5%，手机即将关机。", "5% left. The phone will shut down soon." },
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
			{ "亲密度", "Affinity" },
			{ "关系", "Relationship" },
			{ "最近动态", "Recent posts" },
			{ "今天", "Today" },
			{ "昨天", "Yesterday" },
			{ "前天", "2 days ago" },
			{ "返回星友圈", "Back to Crewline" },
			{ "可以回复", "You can reply" },
			{ "已回复", "Replied" },
			{ "刷新", "Refresh" },
			{ "等对方回复", "Waiting for an answer" },
			{ "对方还没有回复，过一会儿再来看看。", "No answer yet. Check back in a while." },
			{ "评论", "Comments" },
			{ "写评论", "Write a comment" },
			{ "查看此人的主页", "See their profile" },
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
			{ "自由星系联盟", "Freestar Collective" },
			{ "龙神集团", "Ryujin Industries" },
			{ "深红舰队", "Crimson Fleet" },
			{ "群星组织", "Constellation" },
			{ "通用", "General" },
			{ "赏金", "Bounty" },
			{ "货运", "Cargo" },
			{ "载客", "Passengers" },
			{ "勘探", "Survey" },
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
			{ "现在没有任务。连接一个阵营的终端来生成任务。", "No missions right now. Connect to a faction's terminal to get some." },
			{ "连接阵营终端", "Faction terminals" },
			{ "在手机上打开各阵营的任务终端，生成新任务", "Open each faction's mission terminal from the phone for new missions" },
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
			{ "来过{at}吗？我有个老朋友在这儿。", "Been to {at} before? I have an old friend here." },
			{ "{at}的风景不错，拍了张照。", "Nice view at {at}. Took a picture." },
			{ "降落在{at}。有人想先去酒吧吗？", "Landed at {at}. Bar first, anyone?" },
			{ "{at}……希望这次一切顺利。", "{at}... hope it all goes well this time." },
			{ "{name}又在星网商城下单了：{item}。钱包还好吗？", "{name} ordered from SolMart again: {item}. How's the wallet?" },
			{ "收到一批货：{item}。货舱快满了，{name}。", "Delivery in: {item}. The hold's getting full, {name}." },
			{ "{item}到了。有备无患。", "{item} arrived. Better safe than sorry." },
			{ "{name}在{at}拍了张照片。构图不错嘛。", "{name} took a photo at {at}. Nice framing." },
			{ "又被{name}拍进照片里了。下次提前说一声！", "Caught in {name}'s photo again. Warn me next time!" },
			{ "{name}又停下来拍照了。我等着就是。", "{name} stopped for a photo again. I'll wait." },
			{ "{at}确实值得拍一张。", "{at} is worth a photo, all right." },
			{ "{name}刚才是在拍我吗？给我看看。", "Was {name} just taking my picture? Let me see." },
			{ "拍我之前能不能先让我准备一下？", "Give me a second to get ready before you take my picture?" },
			{ "修好了船上一块松动的面板。小事一桩。", "Fixed a loose panel on the ship. Nothing to it." },
			{ "接了个新活：「{quest}」。报酬应该不错。", "New job: \"{quest}\". Should pay well." },
			{ "{name}从任务板上挑了「{quest}」。我去准备装备。", "{name} picked \"{quest}\" off the board. I'll get the gear." },
			{ "「{quest}」……听起来有点意思。", "\"{quest}\"... sounds interesting." },
			{ "又一单生意：「{quest}」。出发！", "Another contract: \"{quest}\". Let's go!" },
			{ "{name}认识了{who}。人脉越来越广了。", "{name} met {who}. The network keeps growing." },
			{ "听说{name}和{who}聊上了。新朋友？", "Heard {name} got talking with {who}. New friend?" },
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
			// dice app (apps/dice.cpp)
			{ "押大小 · 赢信用币", "BIG OR SMALL · WIN CREDITS" },
			{ "本局", "On the table" },
			{ "筹码", "Chip" },
			{ "撤回", "Undo" },
			{ "清空", "Clear" },
			{ "摇盅", "Shake" },
			{ "下注", "Bet" },
			{ "继续", "Continue" },
			{ "大赢！", "BIG WIN!" },
			{ "超级大赢家！", "MEGA WIN!" },
			{ "不输不赢，再来一把？", "Even this time. One more?" },
			{ "你盯着骰盅看，还是盯着我看？", "Are you watching the dome, or watching me?" },
			{ "赢这么多……老板要扣我工资了。", "You won that much… my boss will dock my pay." },
			{ "桌上最多押五千，贪心可不好。", "Five thousand a round, tops. Don't get greedy." },
			{ "先下注吧，我等着呢。", "Place your bets first. I'm waiting." },
			{ "全押？好大胆，我喜欢。", "All in? How bold. I like that." },
			{ "押小也没关系，小的……有时候更精致。", "Small is fine. Small can be… more refined." },
			{ "星河骰宝", "Starlight Sic Bo" },
			{ "大", "Big" },
			{ "小", "Small" },
			{ "豹子", "Triple" },
			{ "未结算", "Not settled" },
			{ "路单", "Results" },
			{ "热帖", "Hot threads" },
			{ "哟，又来找我了？是想我，还是想赢钱？", "Oh, back for me again? Missed me, or just my money?" },
			{ "坐近点，我又不咬人……除非你押错。", "Come closer, I don't bite… unless you bet wrong." },
			{ "今晚手气好不好，先让姐姐看看你的眼睛。", "Let me look into your eyes first. I can tell if tonight's your lucky night." },
			{ "筹码放稳点，手别抖，我看着呢。", "Steady hands with those credits. I'm watching." },
			{ "这三颗骰子跟了我十年，比男人靠谱。", "These three dice have been with me ten years. More reliable than any man." },
			{ "押大还是押小？别让我等太久。", "Big or small? Don't keep me waiting." },
			{ "从新亚特兰蒂斯到阿基拉城，没人比我摇得更稳。", "From New Atlantis to Akila City, nobody throws steadier than me." },
			{ "在星海里漂久了，总要赌一把运气。", "Drift among the stars long enough and you'll want to try your luck." },
			{ "屏住呼吸……我摇得可温柔了。", "Hold your breath… I throw them gently." },
			{ "开了哦，别眨眼。", "Here they come. Don't blink." },
			{ "想看点数？求我呀。", "Want to see the numbers? Ask me nicely." },
			{ "赢了？今天的你，有点迷人。", "You won? You're rather charming tonight." },
			{ "运气这么好，是不是偷偷许愿了？", "So lucky… did you make a secret wish?" },
			{ "拿去吧，别说我没疼你。", "Take it. Don't say I never spoil you." },
			{ "输了也别哭，姐姐替你保管着。", "Don't cry over it. I'll keep your credits safe for you." },
			{ "信用币我收下了，心意也收下了。", "I'll take the credits… and the feelings too." },
			{ "再来一把？我知道你舍不得走。", "One more? I know you can't bear to leave." },
			{ "豹子！连骰子都为我神魂颠倒。", "Three of a kind! Even the dice are head over heels for me." },
			{ "押中豹子……算你狠，我心跳都乱了。", "You called the triple… you got me. My heart's all out of rhythm." },
			{ "信用币不够哦，先去接几单活吧。", "Not enough credits, darling. Take a few jobs first." },
			{ "稍等，我先看看你的账户。", "One moment, let me check your account." },
			{ "账上的信用币对不上，这把不算。", "Your balance doesn't add up. This round doesn't count." },
			// app permissions (StarPhoneAPI Action)
			{ "应用权限", "App permissions" },
			{ "想要：", "Wants to: " },
			{ "允许", "Allow" },
			{ "拒绝", "Deny" },
			{ "全部重置", "Reset all" },
			{ "还没有应用请求过权限", "No app has asked for a permission yet" },
			{ "按 Enter 全部重置，应用下次会重新询问", "Enter resets them all; apps ask again next time" },
			{ "追踪或取消追踪任务", "track or untrack quests" },
			{ "打开另一个应用", "open another app" },
			{ "在信息中发消息", "post in Messages" },
			{ "把同伴叫到你身边", "call companions to you" },
			{ "从你的账户扣除或存入信用币", "take or add credits" },
			{ "跳过", "Skip" },
			{ "接听", "Answer" },
			{ "拒接", "Decline" },
			{ "回拨", "Call back" },
			{ "再次呼叫", "Call again" },
			{ "来电…", "Incoming call…" },
			{ "正在呼叫…", "Calling…" },
			{ "通话已结束", "Call ended" },
			{ "未接来电", "Missed call" },
			{ "想和你当面谈谈", "Wants to talk in person" },
			{ "你：", "You: " },
			{ "通话音量", "Call volume" },
			{ "同伴来电", "Calls from companions" },
			{ "%s 来电：按 %s 接听", "%s is calling: press %s to answer" },
			{ "对方拒接，TA 就在你身边", "Declined: they are right next to you" },
			{ "距离太远，无法实时通话", "Too far away for a live call" },
			{ "超出通话范围：", "Out of call range: " },
			{ "拨号盘", "Dial pad" },
			{ "最近通话", "Recent calls" },
			{ "最近", "Recent" },
			{ "没有这个号码", "No such number" },
			{ "输入四位数字，字母会自动出现", "Type four digits, letters follow" },
			{ "还没有打过电话", "No calls yet" },
			{ "有新进展", "There is more to hear" },
			{ "有新进展：", "More to hear: " },
			{ "拨打你见过的号码", "Call a number you have seen" },
			{ "不在同一星系，无法实时通话", "In another star system: no live call" },
			{ "不在本星系，信使在途中", "Another star system, courier on its way" },
			{ "不在本星系，位置未知", "Another star system, position unknown" },
			{ "不在本星系：", "Another star system: " },
			{ "对方在", "They are at " },
			{ "。飞到那里再打。", ". Fly there, then call." },
			{ "信使飞船还在途中。对方的位置一到，手机会通知你。", "The courier ship is still on its way. The phone tells you when their position arrives." },
			{ "信使飞船已带着你的位置出发，约 2 小时后带回对方的位置。", "A courier ship has left with your position. It brings theirs back in about 2 hours." },
			{ "信使带回了位置：", "The courier brought my position: " },
			{ "。到了再打给我。", ". Call me when you get here." },
			{ "按 %s 接听", "Press %s to answer" },
			{ "把物品放进你的背包", "put items in your pack" },
			{ "从你的背包拿走物品", "take items from your pack" },
		};
		return t;
	}

	constexpr const char* kMonthsEn[] = { "January", "February", "March", "April", "May", "June", "July", "August",
		"September", "October", "November", "December" };
	constexpr const char* kWeekZh[] = { "日", "一", "二", "三", "四", "五", "六" };
	constexpr const char* kWeekZhLong[] = { "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六" };
	constexpr const char* kWeekEn[] = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" };
	constexpr const char* kWeekEnLong[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };

	// a language file (tools/lang_strings.py): translations by Chinese source text, plus the calendar keys ("@month1")
	struct File
	{
		std::map<std::string, std::string, std::less<>> text;
	};

	// Languages and files are set up by Init before the phone runs and never change afterwards, so readers need no lock.
	// Files are never freed: Tr hands out pointers into them.
	std::vector<Lang::Language>                  g_langs = { { "zhhans", "中文" }, { "en", "English" } };
	std::map<std::string, std::unique_ptr<File>> g_files;
	std::mutex                                   g_gameLock;
	std::string                                  g_gameCode = "en";  // auto mode (g_gameLock)
	std::string                                  g_stringsCode;      // sLanguage:General, "" if unknown (g_gameLock)
	std::atomic_int                              g_shown{ 1 };       // index into g_langs of the language shown now
	std::atomic<const File*>                     g_file{ nullptr };  // its file; nullptr for Chinese and English

	std::string Lower(std::string_view a_s)
	{
		std::string out(a_s);
		for (auto& ch : out) ch = char(std::tolower(static_cast<unsigned char>(ch)));
		return out;
	}

	// a path part as UTF-8 (path::string() throws for characters the system code page lacks)
	std::string U8(const std::filesystem::path& a_p)
	{
		const auto u8 = a_p.u8string();
		return std::string(u8.begin(), u8.end());
	}

	// the printf conversions of a_s, in order: for each, its '*' arguments, length modifier and conversion
	// ("%%" is no argument; a broken conversion gives "?"). Translations are used as printf formats
	// (Tr("%d 张")), so a translation must ask for exactly the arguments its source text does.
	std::string FormatSig(std::string_view a_s)
	{
		std::string sig;
		for (std::size_t i = 0; i < a_s.size(); ++i) {
			if (a_s[i] != '%') continue;
			if (i + 1 < a_s.size() && a_s[i + 1] == '%') {
				++i;
				continue;
			}
			std::size_t j = i + 1;
			while (j < a_s.size() && std::string_view("-+ #0").find(a_s[j]) != std::string_view::npos) ++j;  // flags
			auto widthOrPrecision = [&]() {
				if (j < a_s.size() && a_s[j] == '*') {
					sig += '*';
					++j;
				} else {
					while (j < a_s.size() && std::isdigit(static_cast<unsigned char>(a_s[j]))) ++j;
				}
			};
			widthOrPrecision();
			if (j < a_s.size() && a_s[j] == '.') {
				++j;
				widthOrPrecision();
			}
			while (j < a_s.size() && std::string_view("hlLjztqwI0123456789").find(a_s[j]) != std::string_view::npos) sig += a_s[j++];  // length (MSVC I64 too)
			if (j < a_s.size() && std::string_view("diouxXeEfFgGaAcCsSp").find(a_s[j]) != std::string_view::npos) {
				sig += a_s[j];
				sig += ';';
			} else {
				return "?";  // %n, %$ positions, a cut-off '%': never safe as a format
			}
			i = j;
		}
		return sig;
	}

	std::string Unescape(std::string_view a_s)
	{
		std::string out;
		out.reserve(a_s.size());
		for (std::size_t i = 0; i < a_s.size(); ++i) {
			if (a_s[i] == '\\' && i + 1 < a_s.size()) {
				const char n = a_s[++i];
				out += n == 'n' ? '\n' : n == 't' ? '\t' : n;
			} else {
				out += a_s[i];
			}
		}
		return out;
	}

	// add a file's translations to a_file; a text it already has keeps its translation (false: unreadable)
	bool ReadInto(const std::filesystem::path& a_path, File& a_file)
	{
		std::ifstream in(a_path, std::ios::binary);
		if (!in) return false;
		auto*       file = &a_file;
		std::string line;
		bool        first = true;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (first && line.rfind("\xEF\xBB\xBF", 0) == 0) line.erase(0, 3);  // UTF-8 BOM
			first = false;
			if (line.empty() || line[0] == '#') continue;
			const auto tab = line.find('\t');
			if (tab == std::string::npos) continue;
			const auto end = line.find('\t', tab + 1);
			auto       value = Unescape(std::string_view(line).substr(tab + 1, end == std::string::npos ? std::string::npos : end - tab - 1));
			if (value.empty()) continue;  // not translated yet: English
			auto key = Unescape(std::string_view(line).substr(0, tab));
			// a source text with printf arguments is a format: its translation must ask for the same ones, else English.
			// Text without them ("音量 100%", "50% off": empty or "?") is never a format and may hold a plain '%'.
			if (const auto sig = FormatSig(key); !sig.empty() && sig != "?" && sig != FormatSig(value)) continue;
			file->text.emplace(std::move(key), std::move(value));
		}
		return true;
	}

	// the language shown, from the mode and the game's language
	void Apply()
	{
		const int mode = g_mode.load();
		int       shown = 1;
		if (mode == 0) {
			std::lock_guard lk(g_gameLock);
			for (std::size_t i = 0; i < g_langs.size(); ++i) {
				if (g_langs[i].code == g_gameCode) shown = int(i);
			}
		} else if (mode - 1 < int(g_langs.size())) {
			shown = mode - 1;
		}
		const File* file = nullptr;
		if (shown >= 2) {
			const auto it = g_files.find(g_langs[std::size_t(shown)].code);
			file = it == g_files.end() ? nullptr : it->second.get();
		}
		g_file = file;
		g_shown = shown;
	}

	// a calendar word of the current language file, else a_fallback
	std::string Cal(const std::string& a_key, std::string a_fallback)
	{
		const auto* s = Lang::Find(a_key);
		return s ? *s : a_fallback;
	}

	// "{d} {mon} {y}": day, month number, short month name, month name, year
	std::string Fill(std::string a_format, unsigned a_year, unsigned a_m0, unsigned a_day)
	{
		const unsigned    m = a_m0 % 12;
		const std::string monthEn = kMonthsEn[m];
		const std::pair<const char*, std::string> vars[] = {
			{ "{d}", std::to_string(a_day) },
			{ "{m}", std::to_string(m + 1) },
			{ "{mon}", Cal("@mon" + std::to_string(m + 1), monthEn.substr(0, 3)) },
			{ "{month}", Cal("@month" + std::to_string(m + 1), monthEn) },
			{ "{y}", std::to_string(a_year) },
		};
		for (const auto& [key, value] : vars) {
			const std::string_view k(key);
			for (auto at = a_format.find(k); at != std::string::npos; at = a_format.find(k, at + value.size())) {
				a_format.replace(at, k.size(), value);
			}
		}
		return a_format;
	}
}

namespace Lang
{
	void Init(const char* a_folder)
	{
		std::error_code       ec;
		std::vector<Language> found;
		// a language is <code>.tsv (the phone's strings) and/or a folder <code> with more files (StarSpot reviews, other
		// mods' data; tools/review_strings.py), read after it in name order; the first file that translates a text wins
		std::map<std::string, std::vector<std::filesystem::path>> sources;
		for (const auto& entry : std::filesystem::directory_iterator(a_folder, ec)) {
			const auto& path = entry.path();
			if (entry.is_regular_file(ec) && Lower(U8(path.extension())) == ".tsv") {
				auto& list = sources[Lower(U8(path.stem()))];
				list.insert(list.begin(), path);
			} else if (entry.is_directory(ec)) {
				std::vector<std::filesystem::path> more;
				for (const auto& sub : std::filesystem::directory_iterator(path, ec)) {
					if (sub.is_regular_file(ec) && Lower(U8(sub.path().extension())) == ".tsv") more.push_back(sub.path());
				}
				std::sort(more.begin(), more.end(), [](const auto& a, const auto& b) { return Lower(U8(a.filename())) < Lower(U8(b.filename())); });
				auto& list = sources[Lower(U8(path.filename()))];
				list.insert(list.end(), more.begin(), more.end());
			}
		}
		for (const auto& [code, paths] : sources) {
			if (code == "zhhans" || code == "en" || g_files.count(code)) continue;
			auto file = std::make_unique<File>();
			bool any = false;
			for (const auto& path : paths) any = ReadInto(path, *file) || any;
			if (!any) continue;
			const auto name = file->text.find("@name");
			found.push_back({ code, name == file->text.end() ? code : name->second });
			g_files.emplace(code, std::move(file));
		}
		std::sort(found.begin(), found.end(), [](const Language& a, const Language& b) { return a.code < b.code; });
		g_langs.insert(g_langs.end(), found.begin(), found.end());
		Apply();
	}

	const std::vector<Language>& Languages() { return g_langs; }

	void SetMode(int a_mode)
	{
		g_mode = (a_mode < 0 || a_mode >= ModeCount()) ? 2 : a_mode;
		Apply();
	}

	int Mode() { return g_mode.load(); }
	int ModeCount() { return 1 + int(g_langs.size()); }

	const char* ModeName(int a_mode)
	{
		if (a_mode <= 0 || a_mode > int(g_langs.size())) return Tr("自动");
		return g_langs[std::size_t(a_mode - 1)].name.c_str();
	}

	int ModeOf(std::string_view a_ini)
	{
		while (!a_ini.empty() && (a_ini.back() == ' ' || a_ini.back() == '\t')) a_ini.remove_suffix(1);
		while (!a_ini.empty() && (a_ini.front() == ' ' || a_ini.front() == '\t')) a_ini.remove_prefix(1);
		const auto s = Lower(a_ini);
		if (s == "auto" || s == "0") return 0;
		if (s == "1" || s == "zh") return 1;
		if (s == "2") return 2;
		for (std::size_t i = 0; i < g_langs.size(); ++i) {
			if (g_langs[i].code == s) return int(i) + 1;
		}
		return -1;
	}

	std::string ModeIni(int a_mode)
	{
		if (a_mode <= 0 || a_mode > int(g_langs.size())) return "auto";
		return g_langs[std::size_t(a_mode - 1)].code;
	}

	void SetGameLanguage(const std::string& a_code)
	{
		{
			std::lock_guard lk(g_gameLock);
			g_gameCode = Lower(a_code);
		}
		Apply();
	}

	std::string GameCode()
	{
		std::lock_guard lk(g_gameLock);
		return g_gameCode;
	}

	bool IsGameStringsCode(std::string_view a_code)
	{
		static constexpr std::string_view kCodes[] = { "en", "de", "es", "fr", "it", "ja", "pl", "ptbr", "zhhans" };
		return std::find(std::begin(kCodes), std::end(kCodes), a_code) != std::end(kCodes);
	}

	void SetStringsLanguage(const std::string& a_code)
	{
		std::lock_guard lk(g_gameLock);
		g_stringsCode = Lower(a_code);
	}

	std::string StringsCode()
	{
		std::lock_guard lk(g_gameLock);
		if (IsGameStringsCode(g_stringsCode)) return g_stringsCode;
		return IsGameStringsCode(g_gameCode) ? g_gameCode : std::string("en");
	}

	const std::string& Code() { return g_langs[std::size_t(g_shown.load())].code; }
	bool               Chinese() { return g_shown.load() == 0; }

	const std::string* Find(std::string_view a_zh)
	{
		const File* file = g_file.load();
		if (!file) return nullptr;
		const auto it = file->text.find(a_zh);
		return it == file->text.end() ? nullptr : &it->second;
	}

	const char* Pick(const char* a_zh, const char* a_en)
	{
		if (!a_zh || Chinese()) return a_zh;
		if (const auto* s = Find(a_zh)) return s->c_str();
		return a_en && *a_en ? a_en : a_zh;
	}

	const std::string& Pick(const std::string& a_zh, const std::string& a_en)
	{
		if (Chinese()) return a_zh.empty() ? a_en : a_zh;
		if (const auto* s = Find(a_zh)) return *s;
		return a_en.empty() ? a_zh : a_en;
	}

	std::string Date(unsigned a_year, unsigned a_m0, unsigned a_day)
	{
		if (Chinese()) {
			char buf[64];
			std::snprintf(buf, sizeof(buf), "%u年%u月%u日", a_year, a_m0 % 12 + 1, a_day);
			return buf;
		}
		return Fill(Cal("@date", "{mon} {d}, {y}"), a_year, a_m0, a_day);
	}

	std::string MonthDay(unsigned a_m0, unsigned a_day)
	{
		if (Chinese()) {
			char buf[32];
			std::snprintf(buf, sizeof(buf), "%u月%u日", a_m0 % 12 + 1, a_day);
			return buf;
		}
		return Fill(Cal("@monthday", "{mon} {d}"), 0, a_m0, a_day);
	}

	std::string Month(unsigned a_m0)
	{
		if (Chinese()) return std::to_string(a_m0 % 12 + 1) + "月";
		return Fill("{month}", 0, a_m0, 1);
	}

	std::string Year(unsigned a_year)
	{
		if (Chinese()) return std::to_string(a_year) + "年";
		return Fill(Cal("@year", "{y}"), a_year, 0, 1);
	}

	const char* WeekdayShort(int a_wd)
	{
		const int wd = ((a_wd % 7) + 7) % 7;
		if (Chinese()) return kWeekZh[wd];
		const auto* s = Find("@wd" + std::to_string(wd));
		return s ? s->c_str() : kWeekEn[wd];
	}

	const char* WeekdayLong(int a_wd)
	{
		const int wd = ((a_wd % 7) + 7) % 7;
		if (Chinese()) return kWeekZhLong[wd];
		const auto* s = Find("@wdlong" + std::to_string(wd));
		return s ? s->c_str() : kWeekEnLong[wd];
	}
}

const char* Tr(const char* a_zh)
{
	if (!a_zh || Lang::Chinese()) {
		return a_zh;
	}
	if (const auto* s = Lang::Find(a_zh)) return s->c_str();
	const auto& t = Table();
	const auto  it = t.find(a_zh);
	if (it != t.end()) return it->second;
	std::lock_guard lk(g_runtimeLock);
	const auto      rt = g_runtime.find(std::string_view(a_zh));
	return rt == g_runtime.end() ? a_zh : rt->second;
}

void Lang::AddRuntime(const std::string& a_zh, const std::string& a_en)
{
	if (a_zh.empty() || a_en.empty() || a_zh == a_en) return;
	if (const auto sig = FormatSig(a_zh); !sig.empty() && sig != "?" && sig != FormatSig(a_en)) return;  // see ReadInto
	std::lock_guard lk(g_runtimeLock);
	if (g_runtime.count(a_zh)) return;
	g_runtime.emplace(a_zh, g_runtimeText.emplace_back(a_en).c_str());
}
