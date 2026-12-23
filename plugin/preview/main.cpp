// UiPreview: renders the phone UI (src/ui.cpp) outside the game and saves contact sheets of the page transitions
// as PNG files, so UI changes can be checked without starting Starfield. Built and run by CI.
//
//   UiPreview.exe <out dir>
//
// Each sheet is one transition: frames every 40 ms, left to right, top to bottom.

#include "reviews.h"
#include "ui.h"
#include "apps/apps.h"
#include "os/blocks.h"
#include "os/os.h"
#include "os/kit.h"
#include "web.h"
#include "gallery.h"
#include "lang.h"
#include "os/app.h"
#include "os/svc/settings.h"
#include "media.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#if __has_include(<stb_image_write.h>)
#	include <stb_image_write.h>
#else
#	include <stb/stb_image_write.h>
#endif
#define STB_IMAGE_IMPLEMENTATION
#if __has_include(<stb_image.h>)
#	include <stb_image.h>
#else
#	include <stb/stb_image.h>
#endif

#include <filesystem>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "call.h"
#include "dial.h"
#include "gamefiles.h"

// ---- phone call stubs: the test sets what the call looks like (the engine is src/call.cpp, tested by CallTest) ----
namespace
{
	Call::View g_callView;
	unsigned   g_callSeq = 0;
	void       SetCall(Call::View a_v) { g_callView = std::move(a_v), ++g_callSeq; }
}
namespace Call
{
	View     Get() { return g_callView; }
	unsigned Seq() { return g_callSeq; }
	void     Stop() { SetCall({}); }
	void     Skip() {}
	void     Answer() {}
	void     Choose(int) {}
	void     SetVolume(int) {}
}
namespace GameFiles
{
	bool Portrait(const std::string&, int a_max, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h)
	{
		a_w = a_h = a_max;
		a_rgba.assign(std::size_t(a_max) * a_max * 4, 255);
		for (int y = 0; y < a_max; ++y)
			for (int x = 0; x < a_max; ++x) a_rgba[(std::size_t(y) * a_max + x) * 4] = std::uint8_t(120 + 100 * y / a_max);
		return true;
	}
}

// ---- Gallery stubs: 14 made-up photos over 3 days, mixed aspects; "decoding" paints a gradient ----
namespace
{
	struct FakePhoto
	{
		const wchar_t* name;
		int            w, h;
		const char*    caption;
	};
	constexpr FakePhoto kFake[] = {
		{ L"a", 1920, 1080, "2026-11-28 15:30" }, { L"b", 1080, 1920, "2026-11-28 15:10" }, { L"c", 1600, 1200, "2026-11-28 14:55" },
		{ L"d", 1920, 1080, "2026-11-28 14:20" }, { L"e", 1200, 1600, "2026-11-28 13:05" }, { L"f", 1920, 800, "2026-11-27 22:40" },
		{ L"g", 1080, 1920, "2026-11-27 21:15" }, { L"h", 1920, 1080, "2026-11-27 20:00" }, { L"i", 1500, 1500, "2026-11-27 18:30" },
		{ L"j", 1920, 1080, "2026-11-25 09:10" }, { L"k", 1080, 1920, "2026-11-25 08:45" }, { L"l", 1920, 1080, "2026-11-25 08:30" },
		{ L"m", 1600, 1200, "2026-11-25 08:00" }, { L"n", 1920, 1080, "2026-11-25 07:40" },
	};
	const FakePhoto* FakeOf(const std::wstring& a_path)
	{
		for (const auto& f : kFake)
			if (a_path == f.name) return &f;
		return nullptr;
	}
}

namespace Gallery
{
	bool Size(const std::wstring& a_path, int& a_w, int& a_h)
	{
		const auto* f = FakeOf(a_path);
		if (!f) return false;
		a_w = f->w, a_h = f->h;
		return true;
	}
	std::vector<Photo> ListFake()
	{
		std::vector<Photo> out;
		for (const auto& f : kFake) {
			Photo p;
			p.path = p.display = f.name;
			p.caption = f.caption;
			out.push_back(p);
		}
		return out;
	}
}

namespace Gallery
{
	void               SetCurrentGeo(const Geo&) {}
	Geo                CurrentGeo() { return {}; }
	std::string        PlaceTitle(const Geo&) { return {}; }
	std::string        GpsText(const Geo&) { return {}; }
	std::wstring       Dir() { return {}; }
	std::wstring       PhotoModeDir() { return {}; }
	std::vector<Photo> List() { return ListFake(); }
	void               TagCurrent(const std::wstring&) {}
	void               QueueShotGeo(const Geo&) {}
	std::vector<std::pair<std::wstring, Geo>> PollNewPhotoModePhotos() { return {}; }
	bool Load(const std::wstring& a_path, int a_maxW, int a_maxH, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h)
	{
		const auto* f = FakeOf(a_path);
		if (!f) {  // a real picture (SolNet): decode and scale it (nearest)
			int   w = 0, h = 0, n = 0;
			auto* px = stbi_load(std::filesystem::path(a_path).string().c_str(), &w, &h, &n, 4);
			if (!px) {
				std::printf("preview: %ls: %s\n", a_path.c_str(), stbi_failure_reason());
				return false;
			}
			const float k = std::min({ 1.0f, float(a_maxW) / w, float(a_maxH) / h });
			a_w = std::max(1, int(w * k)), a_h = std::max(1, int(h * k));
			a_rgba.resize(std::size_t(a_w) * a_h * 4);
			for (int y = 0; y < a_h; ++y)
				for (int x = 0; x < a_w; ++x)
					std::memcpy(&a_rgba[(std::size_t(y) * a_w + x) * 4], &px[(std::size_t(int(y / k)) * w + int(x / k)) * 4], 4);
			stbi_image_free(px);
			return true;
		}
		const float s = std::min(float(a_maxW) / f->w, float(a_maxH) / f->h);
		a_w = std::max(1, int(f->w * s)), a_h = std::max(1, int(f->h * s));
		a_rgba.assign(std::size_t(a_w) * a_h * 4, 255);
		const int hue = int(a_path[0]) * 47;
		for (int y = 0; y < a_h; ++y)
			for (int x = 0; x < a_w; ++x) {
				auto* p = &a_rgba[(std::size_t(y) * a_w + x) * 4];
				p[0] = std::uint8_t((hue + x) % 256), p[1] = std::uint8_t((hue / 2 + y) % 256), p[2] = std::uint8_t(160 + (x + y) % 96);
			}
		std::this_thread::sleep_for(std::chrono::milliseconds(15));  // like a real decode
		return true;
	}
	bool Delete(const Photo&) { return false; }
}

namespace
{
	constexpr int kW = 378, kH = 666;  // half the in-game screen texture (756 x 1332)

	std::vector<std::uint8_t> Frame()
	{
		std::vector<std::uint8_t> px(std::size_t(kW) * kH * 4);
		Ui::Render(px.data(), kW * 4, kW, kH);
		return px;
	}

	// a_frames rendered every a_stepMs (real time: the UI animates on steady_clock), saved as one sheet
	void Sheet(const std::string& a_path, int a_frames, int a_stepMs, int a_cols = 6)
	{
		const int                 rows = (a_frames + a_cols - 1) / a_cols;
		const int                 gap = 6;
		const int                 sw = a_cols * kW + (a_cols - 1) * gap, sh = rows * kH + (rows - 1) * gap;
		std::vector<std::uint8_t> sheet(std::size_t(sw) * sh * 4, 40);
		auto                      next = std::chrono::steady_clock::now();
		for (int i = 0; i < a_frames; ++i) {
			std::this_thread::sleep_until(next);
			next += std::chrono::milliseconds(a_stepMs);
			const auto f = Frame();
			const int  ox = (i % a_cols) * (kW + gap), oy = (i / a_cols) * (kH + gap);
			for (int y = 0; y < kH; ++y) {
				std::memcpy(&sheet[(std::size_t(oy + y) * sw + ox) * 4], &f[std::size_t(y) * kW * 4], std::size_t(kW) * 4);
			}
		}
		for (std::size_t i = 3; i < sheet.size(); i += 4) sheet[i] = 255;
		stbi_write_png(a_path.c_str(), sw, sh, 4, sheet.data(), sw * 4);
		std::printf("wrote %s (animating at end: %d)\n", a_path.c_str(), int(Ui::Animating()));
	}

	void Settle()
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(700));
		Frame();
	}

	// ---- a stand-in external app (StarPhoneAPI.h goes through api.cpp in game; here Ui::Ext* directly) ----
	std::string g_extLog;  // the events it got
	int         g_extApp = -1, g_extCount = 0, g_extVolume = 60;
	bool        g_extAbout = false;

	void ExtShow(const std::string& a_anim = {})
	{
		std::string page;
		if (g_extAbout) {
			page = R"({ "id": "about", "back": "home", "anim": ")" + a_anim + R"(", "title": { "zh": "关于", "en": "About" }, "blocks": [
				{ "p": "左右键由应用自己处理。退格回到上一页。" },
				{ "kv": [ "计数", ")" + std::to_string(g_extCount) + R"(" ] },
				{ "kv": [ "电量", ")" + std::to_string(Ui::ExtGetState().battery) + R"(%" ] },
				{ "hr": true }, { "note": "StarPhoneAPI v1" } ] })";
		} else {
			page = R"({ "id": "home", "anim": ")" + a_anim + R"(", "blocks": [
				{ "h": "外部应用示例" },
				{ "p": "这个页面来自另一个 SFSE 插件。" },
				{ "kv": [ "计数", ")" + std::to_string(g_extCount) + R"(" ] },
				{ "link": "加一", "to": "add" },
				{ "slider": "音量", "to": "vol:{n}", "sub": "Enter 确认 {n}%", "min": 0, "max": 100, "start": )" + std::to_string(g_extVolume) + R"( },
				{ "kv": [ "已设音量", ")" + std::to_string(g_extVolume) + R"(%", )" + std::to_string(g_extVolume / 100.0) + R"( ] },
				{ "link": "关于", "to": "about", "sub": "第二个页面" } ] })";
		}
		if (!Ui::ExtSetPage(g_extApp, page)) std::printf("external app: page refused\n");
		Ui::ExtSetBadge(g_extApp, g_extCount);
	}

	int ExtEvent(const Ui::ExtEvent& a_ev)
	{
		g_extLog += std::to_string(a_ev.type) + (a_ev.target.empty() ? "" : ":" + a_ev.target) +
		            (a_ev.key ? "/k" + std::to_string(a_ev.key) : "") + (a_ev.type >= Ui::kExtLanguage ? "=" + std::to_string(a_ev.value) : "") + " ";
		if (a_ev.type == Ui::kExtKey) {  // About page: Left / Right are the app's
			if (!g_extAbout || (a_ev.key != 3 && a_ev.key != 4)) return 0;
			g_extCount += a_ev.key == 4 ? 1 : -1;
			ExtShow();
			return 1;
		}
		if (a_ev.type == Ui::kExtOpen) g_extAbout = false;
		if (a_ev.type != Ui::kExtLink && a_ev.type != Ui::kExtOpen) return 0;
		std::string anim;
		const auto& to = a_ev.target;
		if (to == "add") ++g_extCount;
		else if (to.rfind("vol:", 0) == 0) g_extVolume = std::atoi(to.c_str() + 4);
		else if (to == "about") g_extAbout = true, anim = "push";
		else if (to == "home") g_extAbout = false, anim = "pop";
		ExtShow(anim);
		return 0;
	}

	// a second stand-in app: the v1 controls (choice tabs, toggle, input + keyboard, drawn picture), a dialog, and its
	// settings page opened from Settings
	int         g_ctlApp = -1, g_ctlTab = 0;
	bool        g_ctlOn = false;
	std::string g_ctlName, g_ctlLast;

	void CtlShow(bool a_settings = false)
	{
		const std::string page = a_settings ?
			R"({ "id": "settings", "title": "控件设置", "prompts": [ [ "Esc", "完成" ], [ "Ctrl+B", "粗体" ] ], "blocks": [ { "p": "从 设置 > 应用设置 打开。" }, { "toggle": "夜间模式", "to": "night:{on}" },
				{ "rich": "# 新亚特兰蒂斯\n今天在 **MAST 区** 喝了咖啡，__天气__很好，~~没有~~ ==遇到== {#E8892C}海盗{/}。\n- 买了补给\n> 星空很安静\n[x] 交任务\n[ ] 修飞船{|}" } ] })" :
			R"({ "id": "home", "blocks": [
				{ "choice": [ "日", "周", "月" ], "to": "tab:{i}", "selected": )" + std::to_string(g_ctlTab) + R"(, "tabs": true, "label": "标签页" },
				{ "toggle": "闹钟", "to": "alarm:{on}", "on": )" + std::string(g_ctlOn ? "true" : "false") + R"(, "sub": "Enter 切换" },
				{ "input": "名字", "to": "name", "value": ")" + g_ctlName + R"(", "hint": "输入名字", "max": 16 },
				{ "kv": [ "上一个事件", ")" + (g_ctlLast.empty() ? std::string("-") : g_ctlLast) + R"(" ] },
				{ "link": "对话框", "to": "dlg" },
				{ "img": "mem:rings" } ] })";
		if (!Ui::ExtSetPage(g_ctlApp, page)) std::printf("controls app: page refused\n");
	}

	int CtlEvent(const Ui::ExtEvent& a_ev)
	{
		g_extLog += "c" + std::to_string(a_ev.type) + (a_ev.target.empty() ? "" : ":" + a_ev.target) + (a_ev.text.empty() ? "" : "'" + a_ev.text + "'") + " ";
		switch (a_ev.type) {
		case Ui::kExtOpen: CtlShow(a_ev.target == "settings"); break;
		case Ui::kExtText:
			g_ctlName = a_ev.text;
			g_ctlLast = "text " + a_ev.text;
			CtlShow();
			break;
		case Ui::kExtDialog:
			g_ctlLast = "dialog " + std::to_string(a_ev.value);
			CtlShow();
			break;
		case Ui::kExtLink:
			if (a_ev.target == "dlg") {
				Ui::ExtOpenDialog(g_ctlApp, "dlg", "两个按钮", "选一个。", "左", "右");
				break;
			}
			if (a_ev.target.rfind("tab:", 0) == 0) g_ctlTab = std::atoi(a_ev.target.c_str() + 4);
			if (a_ev.target.rfind("alarm:", 0) == 0) g_ctlOn = a_ev.target.back() == '1';
			g_ctlLast = a_ev.target;
			CtlShow();
			break;
		default: break;
		}
		return 0;
	}

	void CtlPicture()
	{
		constexpr int             kW = 240, kH = 160;
		std::vector<std::uint8_t> px(std::size_t(kW) * kH * 4);
		for (int y = 0; y < kH; ++y) {
			for (int x = 0; x < kW; ++x) {
				const float dx = float(x - kW / 2), dy = float(y - kH / 2), a = std::atan2(dy, dx);
				auto*       p = &px[(std::size_t(y) * kW + x) * 4];
				p[0] = std::uint8_t(128 + 127 * std::sin(a));
				p[1] = std::uint8_t(128 + 127 * std::sin(a + 2.1f));
				p[2] = std::uint8_t(128 + 127 * std::sin(a + 4.2f));
				p[3] = std::fmod(std::sqrt(dx * dx + dy * dy), 18.0f) < 9.0f ? 255 : 60;
			}
		}
		Ui::ExtSetImage(g_ctlApp, "rings", std::move(px), kW, kH);
	}

	// a key as the game thread sends it: the external app on screen first
	void Press(Ui::Key a_key)
	{
		if (!Ui::ExtKeyFirst(a_key)) Ui::Input(a_key);
	}
}

// ---- a stand-in for the system media sessions (media.cpp needs Windows.Media.Control and a playing app) ----
namespace Media
{
	namespace
	{
		Status   g_fake;
		unsigned g_fakeSeq = 1;
		const char* kTitles[] = { "Starfield", "Into the Starfield", "Constellation" };
		int      g_track = 0;
	}

	void Start()
	{
		if (g_fake.started) return;
		g_fake.started = g_fake.available = true;
		g_fake.sessions = { { "Spotify.exe", "Spotify" }, { "cloudmusic.exe", "网易云音乐" } };
		g_fake.id = "Spotify.exe";
		g_fake.app = "Spotify";
		g_fake.title = kTitles[0];
		g_fake.artist = "Inon Zur";
		g_fake.album = "Starfield (Original Soundtrack)";
		g_fake.playing = true;
		g_fake.posMs = 83000;
		g_fake.lenMs = 241000;
		g_fake.canToggle = g_fake.canNext = g_fake.canPrev = g_fake.canShuffle = true;
		auto px = std::make_shared<std::vector<std::uint8_t>>(std::size_t(200) * 200 * 4);
		for (int y = 0; y < 200; ++y)
			for (int x = 0; x < 200; ++x) {
				auto* d = &(*px)[(std::size_t(y) * 200 + x) * 4];
				const float r = std::hypot(x - 100.0f, y - 100.0f);
				d[0] = std::uint8_t(40 + x / 2), d[1] = std::uint8_t(30 + y / 3), d[2] = std::uint8_t(r < 60 ? 220 : 90), d[3] = 255;
			}
		g_fake.cover = px;
		g_fake.coverW = g_fake.coverH = 200;
		++g_fakeSeq;
	}
	Status   Get() { return g_fake; }
	unsigned Seq() { return g_fakeSeq; }
	void     Toggle() { g_fake.playing = !g_fake.playing, ++g_fakeSeq; }
	void     Next() { g_fake.title = kTitles[++g_track % 3], g_fake.posMs = 0, ++g_fakeSeq; }
	void     Prev() { g_fake.title = kTitles[(g_track += 2) % 3], g_fake.posMs = 0, ++g_fakeSeq; }
	void     SetShuffle(bool a_on) { g_fake.shuffle = a_on, ++g_fakeSeq; }
	void     Select(const std::string& a_id)
	{
		for (const auto& s : g_fake.sessions) {
			if (s.id == a_id) g_fake.id = s.id, g_fake.app = s.app;
		}
		++g_fakeSeq;
	}
	void SetLog(void (*)(const char*)) {}
}

int main(int argc, char** argv)
{
	const std::string out = argc > 1 ? argv[1] : ".";
	if (!Ui::Init([](const char* a_msg) { std::printf("%s\n", a_msg); })) {
		std::printf("no font\n");
		return 1;
	}
	{
		// rich text blocks (StarPhoneAPI "rich"), drawn straight onto a canvas
		Web::Page      page;
		Web::PageExtra extra;
		std::string    err;
		const char*    json = R"([ { "rich": "# 新亚特兰蒂斯\n今天在 **MAST 区** 喝了咖啡，__天气__很好，~~没有~~ ==遇到== {#E8892C}海盗{/}。English words wrap by word in a long line.\n## 清单\n- 买了补给\n- 修理飞船\n> 星空很安静，一切都慢了下来，像是整个星系都在等什么。\n[x] 交任务\n[ ] 去 Akila{|}\n{#8A96A3}1.星 2.新 3.心{/}" } ])";
		if (!Web::ParsePage(json, page, extra, err)) std::printf("rich page: %s\n", err.c_str());
		Gfx::Canvas c;
		c.Resize(kW, kH);
		Gfx::FillBackground(c);
		Kit::BlockLayout layout;
		int              sel = -1, scroll = 0;
		const std::string dir;
		Kit::DrawBlocks(c, 20, kH - 20, page.blocks, { &dir, nullptr, nullptr, false }, "rich", sel, scroll, 9999, layout);
		for (std::size_t i = 3; i < c.px.size(); i += 4) c.px[i] = 255;
		stbi_write_png((out + "/rich-blocks.png").c_str(), kW, kH, 4, c.px.data(), kW * 4);
	}
	{
		Ui::ExtAppDesc d;
		d.id = "preview.hello";
		d.nameZh = "示例";
		d.nameEn = "Hello";
		d.icon = 0xE734;
		d.onEvent = ExtEvent;
		g_extApp = Ui::ExtRegister(d);
		Ui::ExtAppDesc c;
		c.id = "preview.controls";
		c.nameZh = "控件";
		c.nameEn = "Controls";
		c.icon = 0xE713;
		c.settings = true;
		c.onEvent = CtlEvent;
		g_ctlApp = Ui::ExtRegister(c);
		CtlPicture();
	}
	Lang::Init("defaults/lang");  // Russian and any other language file
	Ui::LoadWeb("defaults/web");  // built-in sites; CI runs this from the repo root (the news banner is there)
	Reviews::Load("defaults/reviews", [](const char* a_msg) { std::printf("%s\n", a_msg); });  // StarSpot
	Apps::ReviewsLoaded();
	Ui::SetGameTime(330, 10, 28, 14.5f);
	Ui::SetSignal(4, "城市网络");
	Ui::SetOrientation(0, false, 1332.0f / 756.0f);
	Ui::SetInsets(0.02f, 0.06f, 0.02f, 0.02f);

	Ui::OnOpen();
	Sheet(out + "/1-wake.png", 18, 40);

	Ui::SetSignal(4, "城市网络");  // OnOpen resets the signal to "searching"
	Ui::Input(Ui::Key::kRight);  // select Quests: the selection box slides
	Sheet(out + "/0-select.png", 12, 40);
	Ui::Input(Ui::Key::kEnter);
	std::vector<Ui::QuestEntry> quests = {
		{ "古老的家园", "主线", { "前往新亚特兰蒂斯城" }, { { "前往新亚特兰蒂斯城", 1 } }, 1, true },
		{ "小规模入侵", "派系", { "清除地球舰队入侵" }, { { "清除地球舰队入侵", 1 }, { "返回", 2 } }, 2, false } };
	for (int i = 0; i < 6; ++i) {
		quests.push_back({ "支线任务 " + std::to_string(i + 1), "支线", { "和 NPC 对话", "收集样本" }, { { "和 NPC 对话", 1 } }, std::uint32_t(10 + i), false });
	}
	Ui::SetQuests(quests);
	Sheet(out + "/2-launch.png", 18, 40);

	Ui::Input(Ui::Key::kDown);  // the list scrolls one quest
	Sheet(out + "/2b-scroll.png", 12, 40);
	Ui::Input(Ui::Key::kUp);
	Settle();

	Ui::Input(Ui::Key::kEnter);  // quest details
	Sheet(out + "/3-push.png", 12, 40);

	Ui::Input(Ui::Key::kBack);
	Sheet(out + "/4-pop.png", 12, 40);

	Ui::Input(Ui::Key::kBack);  // home
	Sheet(out + "/5-close.png", 18, 40);

	Ui::Input(Ui::Key::kUp);  // the widget cards above the first page's tiles
	Ui::Input(Ui::Key::kUp);
	Sheet(out + "/5b-widgets.png", 12, 40);
	Ui::Input(Ui::Key::kRight);
	Ui::Input(Ui::Key::kRight);  // past the cards' row end: the next page
	Sheet(out + "/5c-page2.png", 12, 40);
	Ui::Input(Ui::Key::kLeft);
	Ui::Input(Ui::Key::kDown);
	Ui::Input(Ui::Key::kDown);
	Settle();

	{
		std::lock_guard lk(OS::Lock());  // Music app (by id: the cards changed where its tile is)
		if (auto* app = OS::Find("music")) OS::Launch(*app);
	}
	OS::Pump(true);
	Sheet(out + "/8-music.png", 12, 40);
	Ui::Input(Ui::Key::kBack);
	Settle();
	for (int i = 0; i < 4; ++i) Ui::Input(Ui::Key::kRight);  // the home focus the later sheets start from
	{
		std::lock_guard lk(OS::Lock());  // Settings app (by id: the tile order changes as apps are added)
		if (auto* app = OS::Find("settings")) OS::Launch(*app);
	}
	OS::Pump(true);
	Settle();
	Ui::Input(Ui::Key::kDown);
	Ui::Input(Ui::Key::kDown);
	Sheet(out + "/9-settings.png", 12, 40);
	for (int i = 0; i < 7; ++i) Ui::Input(Ui::Key::kDown);  // "Home widgets"
	Settle();
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/9w-widgets.png", 12, 40);
	Ui::Input(Ui::Key::kBack);
	Settle();
	for (int i = 0; i < 2; ++i) Ui::Input(Ui::Key::kDown);  // "About phone" (last row)
	Settle();
	Ui::Input(Ui::Key::kEnter);  // pushes the About screen
	Sheet(out + "/9b-settings-about.png", 12, 40);
	Ui::Input(Ui::Key::kBack);  // pops back to the list
	Sheet(out + "/9c-settings-pop.png", 12, 40);
	Ui::Input(Ui::Key::kUp);  // App settings: the built-in apps with options, then external apps, App permissions
	Settle();
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/9d-app-settings.png", 12, 40);
	for (int k = 0; k < 3; ++k) {  // each built-in app's page (tile order: Messages, Scanner, StarSpot)
		Ui::Input(Ui::Key::kEnter);
		Settle();
		Ui::Input(Ui::Key::kDown);
		Ui::Input(Ui::Key::kRight);  // change the second row
		Sheet(out + "/9e-app-page" + std::to_string(k + 1) + ".png", 12, 40);
		Ui::Input(Ui::Key::kLeft);  // and back
		Ui::Input(Ui::Key::kBack);
		Settle();
		Ui::Input(Ui::Key::kDown);
	}
	Ui::Input(Ui::Key::kBack);
	Settle();
	Ui::Input(Ui::Key::kBack);
	Settle();

	// Profile (app 2): Character / Ship / Outposts tabs
	for (int i = 0; i < 9; ++i) Ui::Input(Ui::Key::kLeft);
	Ui::Input(Ui::Key::kEnter);
	Ui::SetInfo(Ui::Info::kCharacter, { { "等级", "23" }, { "经验", "12,400 / 15,000", 0.83f }, { "生命", "380 / 410", 0.92f }, { "信用币", "12,450" } });
	Sheet(out + "/pa-profile.png", 12, 40);
	Ui::Input(Ui::Key::kRight);
	Ui::SetInfo(Ui::Info::kShip, { { "飞船", "边疆号" }, { "船体", "1,020 / 1,020", 1.0f }, { "跃迁距离", "17 光年" } });
	Sheet(out + "/pb-profile-ship.png", 12, 40);
	Ui::Input(Ui::Key::kBack);
	Settle();

	// SolNet (app 10): start page -> keyboard -> search results -> favourite -> forum -> thread -> mail -> weather
	// -> pop-up ad -> start page with favourites and recent pages
	for (int i = 0; i < 8; ++i) Ui::Input(Ui::Key::kRight);
	Ui::SetSignal(3, "飞船中继");
	Ui::SetWebVars({ { "name", "Alex" }, { "credits", "12450" }, { "place", "新亚特兰蒂斯城" }, { "date", "2330年11月28日 14:30" } });
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/l-web-start.png", 12, 40);
	Ui::Input(Ui::Key::kDown);  // the first row of site tiles
	Ui::Input(Ui::Key::kRight);
	Sheet(out + "/l2-web-portal.png", 12, 40);
	Ui::Input(Ui::Key::kUp);  // back to the search box
	Settle();
	Ui::Input(Ui::Key::kEnter);  // the search box: on-screen keyboard (Q selected)
	for (int i = 0; i < 5; ++i) Ui::Input(Ui::Key::kRight);  // Y
	Ui::Input(Ui::Key::kEnter);
	Ui::Input(Ui::Key::kDown);  // H
	for (int i = 0; i < 3; ++i) Ui::Input(Ui::Key::kRight);  // L
	Ui::Input(Ui::Key::kEnter);
	Ui::Input(Ui::Key::kDown);  // the search key
	Settle();
	Sheet(out + "/m-web-keyboard.png", 6, 40);
	Ui::SetWeb("@search:yl", { Web::Note("找到 4 条与“yl”相关的结果"), Web::Link("医疗包 ×5", "shop:@buy:0000ABF9:5:400", "星网商城 · 400 信用币"),
		Web::Link("星际论坛", "forum:", "旅行者们的讨论区"), Web::Link("星邮", "mail:", "订单、收据和来信"), Web::Link("星球天气", "weather:", "当前星球的环境和预报"),
		Web::Link("铁 ×120", "market:@sellitem:0000556E", "二手市场 · 商店收购价 3 信用币 / 件"), Web::Rule(), Web::Link("重新搜索", "#search") });
	Ui::Input(Ui::Key::kEnter);  // search
	Sheet(out + "/n-web-search.png", 12, 40);
	Ui::Input(Ui::Key::kRight);  // favourite
	Settle();
	Ui::Input(Ui::Key::kDown);
	Ui::Input(Ui::Key::kDown);  // the forum link
	Ui::SetWeb("@forum", { Web::Heading("版块"), Web::Link("新闻讨论", "@board:news", "SSNN 报道和各地传闻 · 3 个帖子"),
		Web::Link("探索与旅行", "@board:explore", "星球、城市、景点和生存技巧 · 4 个帖子"), Web::Heading("最新帖子"),
		Web::Link("刚到新亚特兰蒂斯城，有什么推荐的？", "@thread:e1", "探索与旅行 · 星尘旅人42 · 2330年11月28日") });
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/o-web-forum.png", 12, 40);
	for (int i = 0; i < 3; ++i) Ui::Input(Ui::Key::kDown);  // the thread
	Ui::SetWeb("@thread:e1", { Web::Heading("刚到新亚特兰蒂斯城，有什么推荐的？"), Web::Note("星尘旅人42 · 2330年11月28日 · 新亚特兰蒂斯城 · 87 赞"),
		Web::Paragraph("第一次来，想知道哪里值得去、哪里别去。"), Web::Heading("回复（3）"), Web::Pair("霓虹夜猫17", "当地的面条一定要尝。"),
		Web::Pair("UC老兵63", "注意当地的执法。"), Web::Pair("慢慢飞29", "带够氧气。"), Web::Rule(), Web::Link("返回版块", "@board:explore") });
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/p-web-thread.png", 12, 40);
	// a Crewline post in the same place: with the answers to pick, then answered
	Ui::SetWeb("@thread:e1", { Web::Heading("莎拉·摩根"), Web::Paragraph("谁把三明治塞进弹药箱了？不是抱怨，就是想知道还有没有。"),
		Web::Note("2330年11月28日"), Web::Heading("写评论"), Web::Link("是我放的，应急口粮。", "@reply:1:0"),
		Web::Link("我没放过三明治。", "@reply:1:1"), Web::Rule(), Web::Link("查看此人的主页", "@friend:1"),
		Web::Link("返回星友圈", "social:") });
	Sheet(out + "/p1-web-crewline-post.png", 12, 40);
	Ui::SetWeb("@thread:e1", { Web::Heading("莎拉·摩根"), Web::Paragraph("谁把三明治塞进弹药箱了？不是抱怨，就是想知道还有没有。"),
		Web::Note("2330年11月28日"), Web::Heading("评论"), Web::Pair("{name}", "是我放的，应急口粮。"),
		Web::Pair("莎拉·摩根", "应急结束了。味道不错。"), Web::Rule(), Web::Link("查看此人的主页", "@friend:1"),
		Web::Link("返回星友圈", "social:") });
	Sheet(out + "/p2-web-crewline-answered.png", 12, 40);
	Ui::ShowAdPopup(-1);  // forum pages may bring a pop-up ad by chance: none here, the steps below expect none
	Ui::Input(Ui::Key::kBack);  // browser back: forum
	Settle();
	Ui::Input(Ui::Key::kBack);  // search results
	Settle();
	Ui::Input(Ui::Key::kDown);  // mail
	Ui::SetWeb("@mail", { Web::Note("2 封未读"), Web::Link("● 订单确认：医疗包 ×5", "@mail:2", "星网商城 · 2330年11月28日"),
		Web::Link("● 恭喜！你中了 1,000,000 信用币！！！", "@mail:1", "幸运星抽奖中心 · 2330年11月27日 · 可能是垃圾邮件"),
		Web::Link("欢迎使用星邮", "@mail:0", "星网") });
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/q-web-mail.png", 12, 40);
	Ui::Input(Ui::Key::kBack);
	Settle();
	Ui::Input(Ui::Key::kDown);  // weather
	Ui::SetWeb("@planet", { Web::Heading("杰米森"), Web::Note("阿尔法半人马座 · 新亚特兰蒂斯城"), Web::Pair("气温", "18 °C"), Web::Pair("重力", "0.94 g"),
		Web::Pair("气压", "1.00 atm"), Web::Pair("一天长度", "28.5 小时"), Web::Pair("勘探进度", "40%", 0.4f), Web::Heading("未来三天"),
		Web::Pair("今天", "多云  16 ~ 21 °C"), Web::Pair("明天", "小雨  15 ~ 19 °C"), Web::Pair("后天", "晴  17 ~ 23 °C") });
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/r-web-weather.png", 12, 40);
	Ui::ShowAdPopup(6);  // the forum shows these by chance
	Sheet(out + "/s-web-popup.png", 12, 40);
	Ui::Input(Ui::Key::kRight);  // "close" selected
	Sheet(out + "/s1-web-popup-close.png", 6, 40);
	Ui::Input(Ui::Key::kLeft);   // "view ad"
	Ui::Input(Ui::Key::kEnter);  // the ad's own page
	Sheet(out + "/s2-web-ad.png", 12, 40);
	Ui::Input(Ui::Key::kBack);  // weather
	Settle();
	Ui::Input(Ui::Key::kBack);  // search results (weather selected)
	Settle();
	Ui::Input(Ui::Key::kDown);  // the market item
	Ui::SetWeb("@sellitem:0000556E", { Web::Heading("铁"), Web::Pair("持有", "×120"), Web::Pair("物品价值", "6 信用币"), Web::Pair("挂单价", "3 信用币 / 件"),
		Web::Note("挂单价和商店收购价相同（含你的商贸技能）。"), Web::Rule(),
		Web::Slider("挂出数量", "@list:0000556E:{n}:{total}:1", "挂出 {n} 件 · 共 {total} 信用币 · 确认挂出", 1, 120, 120, 3),
		Web::Link("返回二手市场", "market:") });
	Ui::Input(Ui::Key::kEnter);
	Settle();                   // laid out: its links are known
	Ui::Input(Ui::Key::kDown);  // the slider
	Settle();
	Sheet(out + "/s3-web-slider.png", 12, 40);
	for (int i = 0; i < 3; ++i) {
		Ui::Input(Ui::Key::kLeft);
		Settle();
	}
	Sheet(out + "/s4-web-slider-117.png", 6, 40);
	Ui::Input(Ui::Key::kBack);  // search results
	Settle();
	Ui::Input(Ui::Key::kBack);  // the start page (the first page of the history)
	Sheet(out + "/t-web-start-again.png", 12, 40);
	Ui::Input(Ui::Key::kBack);  // home
	Settle();

	// Gallery (SolNet is selected: app 10, Gallery is app 6): album list -> grid -> move down -> viewer -> back
	for (int i = 0; i < 4; ++i) Ui::Input(Ui::Key::kLeft);
	Ui::Input(Ui::Key::kEnter);
	Settle();
	Ui::Input(Ui::Key::kEnter);  // "All photos" -> grid
	Sheet(out + "/a-grid-open.png", 12, 40);
	for (int i = 0; i < 4; ++i) Ui::Input(Ui::Key::kDown);
	Sheet(out + "/b-grid-scroll.png", 12, 40);
	Ui::Input(Ui::Key::kRight);
	Sheet(out + "/c-grid-right.png", 6, 40);
	Ui::Input(Ui::Key::kBack);
	Settle();
	Ui::Input(Ui::Key::kBack);
	Settle();

	Ui::PushMessage("小规模入侵：…", "新目标：前往…并清除地球舰队入侵");
	Sheet(out + "/6-banner-in.png", 18, 40);
	std::this_thread::sleep_for(std::chrono::milliseconds(3200));
	Sheet(out + "/7-banner-out.png", 12, 40);

	// Charge app (Gallery is selected: app 6, Charge is app 12): at a charger with a low battery, then empty and
	// away from a charger
	for (int i = 0; i < 6; ++i) Ui::Input(Ui::Key::kRight);
	Ui::SetBattery(14, true);
	Ui::SetBatteryUsage({ { "相机", 31.2 }, { "主屏幕", 14.5 }, { "待机", 12.0 }, { "星网", 9.1 }, { "后台音乐", 6.4 }, { "扫描仪", 5.8 }, { "任务", 3.2 }, { "星图", 2.1 } }, 2.4 * 3600.0, false);
	Ui::Input(Ui::Key::kEnter);
	Sheet(out + "/u-charge.png", 12, 40);
	Ui::SetBattery(0, false);
	Sheet(out + "/v-charge-empty.png", 6, 40);

	// external app (StarPhoneAPI.h, registered at the start: tile 14): its page, a link event, a slider, a second page
	// pushed in with "anim", raw Left / Right taken by the app, "back", the badge on the tile
	Ui::SetBattery(100, true);
	Ui::Input(Ui::Key::kBack);  // Charge -> home (Charge selected)
	Settle();
	Ui::Input(Ui::Key::kRight);  // the external app's tile
	Settle();
	Ui::Input(Ui::Key::kEnter);
	OS::Pump(true);  // phone event, then open: the app gives its page
	Sheet(out + "/w-ext-open.png", 12, 40);
	Press(Ui::Key::kDown);  // "Add one"
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Settle();
	Press(Ui::Key::kDown);  // the slider
	for (int i = 0; i < 5; ++i) {
		Settle();  // a layout between presses, as in game (the slider reads its number from the last layout)
		Press(Ui::Key::kRight);
	}
	Sheet(out + "/w1-ext-slider.png", 6, 40);
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Settle();
	Press(Ui::Key::kDown);  // "About"
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Sheet(out + "/w2-ext-about.png", 12, 40);
	Press(Ui::Key::kRight);  // the app's own keys: count +2
	Press(Ui::Key::kRight);
	Sheet(out + "/w2b-ext-keys.png", 6, 40);
	Press(Ui::Key::kBack);  // the page's "back": the app pops back to its first page
	OS::Pump(true);
	Sheet(out + "/w3-ext-back.png", 12, 40);
	Press(Ui::Key::kBack);  // leaves the app: the tile shows the count as a badge
	OS::Pump(true);
	Sheet(out + "/w4-ext-home.png", 12, 40);

	// the v1 controls: choice tabs (Left / Right send the link), toggle, input with the keyboard, a drawn picture, a
	// dialog, and the app's settings page opened as Settings > App settings does
	Ui::Input(Ui::Key::kRight);  // the controls app's tile
	Settle();
	Ui::Input(Ui::Key::kEnter);
	OS::Pump(true);
	Sheet(out + "/x-ext-controls.png", 12, 40);
	CtlShow(true);  // the settings page with a rich text block and the app's own prompts
	Sheet(out + "/x7-ext-rich.png", 6, 40);
	CtlShow();
	Press(Ui::Key::kDown);  // the tabs
	Settle();
	Press(Ui::Key::kRight);
	OS::Pump(true);
	Settle();
	Press(Ui::Key::kDown);  // the toggle
	Settle();
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Sheet(out + "/x1-ext-tab-toggle.png", 6, 40);
	Press(Ui::Key::kDown);  // the input: the keyboard with its text
	Settle();
	Press(Ui::Key::kEnter);
	Settle();
	Press(Ui::Key::kEnter);  // "Q"
	Press(Ui::Key::kRight);
	Press(Ui::Key::kEnter);  // "W"
	Sheet(out + "/x2-ext-keyboard.png", 6, 40);
	Press(Ui::Key::kDown);  // row Z..M + OK: the last key
	Press(Ui::Key::kDown);
	Press(Ui::Key::kLeft);  // X -> Z -> wraps to OK
	Press(Ui::Key::kLeft);
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Sheet(out + "/x3-ext-typed.png", 6, 40);
	Press(Ui::Key::kDown);  // the dialog link
	Settle();
	Press(Ui::Key::kEnter);
	OS::Pump(true);  // the link; the app opens the dialog
	Sheet(out + "/x4-ext-dialog.png", 6, 40);
	Press(Ui::Key::kRight);
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	for (int i = 0; i < 4; ++i) Press(Ui::Key::kDown);  // down to the picture
	Sheet(out + "/x5-ext-picture.png", 6, 40);
	Press(Ui::Key::kBack);  // home
	OS::Pump(true);
	Settle();
	{
		std::lock_guard lk(OS::Lock());  // as Settings > App settings > Controls
		const auto apps = Ui::ExtSettingsApps();
		std::printf("apps with settings: %zu\n", apps.size());
		if (!apps.empty()) Ui::ExtOpenSettings(apps.front().first);
	}
	OS::Pump(true);
	Sheet(out + "/x6-ext-settings.png", 12, 40);

	// contact photos (from the Gallery's photos), and the Music app's source / shuffle rows and the system media player
	{
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("contacts")) OS::Launch(*app);
	}
	OS::Pump(true);
	Ui::SetContacts({ { "莎拉·摩根", "附近 5 m", 0x5986, 5.0f, false }, { "萨姆·科尔", "附近 52 m", 0x29D488, 52.0f, false },
		{ "安德列娅", "飞船，加加林星", 0x59A9, -1.0f, false } });
	Settle();
	Press(Ui::Key::kRight);  // choose Sarah's photo
	Settle();
	Settle();  // thumbnails decode on the worker
	Sheet(out + "/y-contacts-pick.png", 6, 40);
	Press(Ui::Key::kRight);
	Press(Ui::Key::kEnter);
	Settle();
	Settle();
	Sheet(out + "/y1-contacts-avatar.png", 6, 40);
	Press(Ui::Key::kEnter);  // the call screen with the photo
	Settle();
	Sheet(out + "/y2-contacts-call.png", 6, 40);
	// calls: ringing, a line, a menu longer than the screen, the end; an incoming call
	{
		const Ui::Contact sarah{ "莎拉·摩根", "飞船，加加林星", 0x5986, -1.0f, false, 0x5983, true, true };
		Press(Ui::Key::kBack);
		Settle();
		Ui::SetContacts({ sarah, { "萨姆·科尔", "附近 52 m", 0x29D488, 52.0f, false, 0x5999, true, false } });
		Settle();
		Settle();
		Sheet(out + "/y3-contacts-wants.png", 6, 40);
		Press(Ui::Key::kEnter);
		Settle();
		Call::View v;
		v.id = 0x5986;
		v.phase = Call::Phase::kRinging;
		SetCall(v);
		Settle();
		Settle();
		Sheet(out + "/y4-call-ringing.png", 6, 40);
		v.phase = Call::Phase::kTalking;
		v.level = 0.8f;
		v.line = "I have never been surrounded by such a remarkable group of people, present company included. It has been a very long time "
				 "since I have been someplace that felt so much like a home, and I would rather not lose it again.";
		SetCall(v);
		Settle();
		Sheet(out + "/y5-call-line.png", 6, 40);
		v.phase = Call::Phase::kMenu;
		v.level = 0;
		v.menu = 1;
		v.options = { "就这些了。", "我想更多地了解瓦鲁恩家族。", "你在定居星系里最喜欢的地方是哪里？", "Do you ever want to captain your own ship, or are you happy flying with me across the Settled Systems?",
			"你空闲的时候喜欢做什么？", "在星座组织待得还习惯吗？" };
		SetCall(v);
		Settle();
		Sheet(out + "/y6-call-menu.png", 6, 40);
		for (int i = 0; i < 5; ++i) Press(Ui::Key::kDown);
		Settle();
		Sheet(out + "/y7-call-menu-end.png", 6, 40);
		v.phase = Call::Phase::kEnded;
		v.options.clear();
		SetCall(v);
		Settle();
		Sheet(out + "/y8-call-ended.png", 6, 40);
		Press(Ui::Key::kBack);
		Settle();
		{
			std::lock_guard lk(OS::Lock());
			OS::GoHome();
		}
		OS::Pump(false);
		Ui::OnOpen();
		v = {};
		v.id = 0x5986;
		v.phase = Call::Phase::kIncoming;
		v.incoming = true;
		SetCall(v);
		Ui::ShowIncoming(sarah);
		OS::Pump(true);
		Settle();
		Settle();
		Sheet(out + "/y9-call-incoming.png", 6, 40);
		Press(Ui::Key::kDown);
		Press(Ui::Key::kEnter);  // declined
		Settle();
		if (Call::Get().phase != Call::Phase::kNone) std::printf("PROBLEM: a declined call goes on\n");

		// the dial pad: empty, 3974 (two numbers), unknown, a call, the recent list; opened from a forum link
		if (!Dial::Load("defaults/dial")) std::printf("PROBLEM: no dial numbers\n");
		{
			std::lock_guard lk(OS::Lock());
			OS::GoHome();
			if (auto* app = OS::Find("contacts")) OS::Launch(*app);
		}
		OS::Pump(true);
		Ui::SetContacts({ sarah });
		Ui::SetDial({ { "pdin", "杰米森星 / 火星", true, true, true }, { "sver", "杰米森星", true, false, true }, { "iron", "火星", true, true, false },
			{ "tungsten", "", false, false, true }, { "flat", Tr("不在本星系，位置未知"), false, false, false, true },
			{ "pizza", Tr("不在本星系，信使在途中"), true, false, false, true } });
		Press(Ui::Key::kUp);
		Settle();
		Sheet(out + "/y10-dial-row.png", 6, 40);
		Press(Ui::Key::kEnter);
		Settle();
		Sheet(out + "/y11-dial-pad.png", 6, 40);
		auto digit = [](int a_id) {  // as a click on that key
			std::lock_guard lk(OS::Lock());
			auto*           app = OS::Shown();
			if (app && app->OnPoint(a_id)) app->OnKey(OS::Key::kEnter);
			OS::Invalidate();
		};
		for (const int id : { 2, 8, 6, 3 }) digit(id);
		Settle();
		Sheet(out + "/y12-dial-found.png", 6, 40);
		for (const int id : { 3, 2, 8, 2 }) digit(id);
		Settle();
		Sheet(out + "/y13-dial-unknown.png", 6, 40);
		{
			std::lock_guard lk(OS::Lock());
			OS::GoHome();
			if (!Apps::OpenDialPad("pdin") || Apps::OpenDialPad("nobody")) std::printf("PROBLEM: a link to the dial pad\n");
		}
		OS::Pump(true);
		Settle();
		Sheet(out + "/y14-dial-link.png", 6, 40);
		Press(Ui::Key::kEnter);
		v = {};
		v.id = Dial::Find("pdin")->Id();
		v.phase = Call::Phase::kMenu;
		v.menu = 9;
		v.line = Dial::Find("pdin")->chapters[0].steps[0].say.text.Get();
		for (const auto& o : Dial::Find("pdin")->chapters[0].steps[1].options) v.options.push_back(o.text.Get());
		SetCall(v);
		Settle();
		Sheet(out + "/y15-dial-call.png", 6, 40);
		v.phase = Call::Phase::kEnded;
		v.options.clear();
		SetCall(v);
		Settle();
		Sheet(out + "/y16-dial-ended.png", 6, 40);
		Press(Ui::Key::kBack);
		Settle();
		digit(9);
		Settle();
		Sheet(out + "/y17-dial-recent.png", 6, 40);

		// somebody in another star system: a courier goes instead
		{
			std::lock_guard lk(OS::Lock());
			OS::GoHome();
			Apps::OpenDialPad("flat");
		}
		OS::Pump(true);
		Settle();
		Sheet(out + "/y18-dial-far.png", 6, 40);
		Press(Ui::Key::kEnter);
		v = {};
		v.id = Dial::Find("flat")->Id();
		v.phase = Call::Phase::kEnded;
		v.tooFar = true;
		v.line = Tr("信使飞船已带着你的位置出发，约 30 分钟后带回对方的位置。");
		SetCall(v);
		Settle();
		Sheet(out + "/y19-dial-courier.png", 6, 40);
		SetCall({});
	}
	{
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("music")) OS::Launch(*app);
	}
	OS::Pump(true);
	Settle();
	auto setMusic = [](bool a_shuffle, int a_source) {  // as the list rows do (Enter on them)
		std::lock_guard lk(OS::Lock());
		auto            v = Svc::Settings::Get();
		v.musicShuffle = a_shuffle;
		v.musicSource = a_source;
		Svc::Settings::Set(v);
	};
	setMusic(true, 0);
	Settle();
	Sheet(out + "/y3-music-rows.png", 6, 40);
	setMusic(true, 1);  // system media (the source row also starts watching the sessions)
	Media::Start();
	{
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("music")) OS::Launch(*app);
	}
	OS::Pump(true);
	Settle();
	Sheet(out + "/y4-music-system-list.png", 6, 40);
	Press(Ui::Key::kRight);  // the player of the session shown
	Settle();
	Sheet(out + "/y5-music-system-player.png", 12, 40);
	Press(Ui::Key::kBack);
	setMusic(false, 0);  // own files for the rest
	Settle();

	// Dice app (hidden until its SolNet forum link; installed here through Settings, as the ini does): chips on Big,
	// Any Triple, a total and a single, then Shake: the dice hop under the dome, it lifts, the table pays out
	{
		auto v = Ui::GetSettings();
		v.casino = true;
		Ui::SetSettings(v);
		Apps::DiceSetCredits(12450);
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("dice")) OS::Launch(*app);
		else std::printf("dice: not installed\n");
	}
	OS::Pump(true);
	Sheet(out + "/dd-dice-open.png", 12, 40);
	Press(Ui::Key::kEnter);  // 100 on Big
	Press(Ui::Key::kEnter);
	Press(Ui::Key::kLeft);   // Any Triple
	Press(Ui::Key::kEnter);
	Press(Ui::Key::kUp);     // totals 11-17
	Press(Ui::Key::kEnter);
	Press(Ui::Key::kDown);
	Press(Ui::Key::kDown);   // singles
	Press(Ui::Key::kEnter);
	Press(Ui::Key::kDown);   // the buttons
	Settle();
	Sheet(out + "/dd1-dice-bets.png", 6, 40);
	Press(Ui::Key::kRight);  // from Clear (under the single picked) to Shake
	{
		std::lock_guard lk(OS::Lock());
		Apps::DiceForceNext(6, 6, 6);  // a triple: the Any Triple chip wins big, so the sheet shows the floating win
	}
	Press(Ui::Key::kEnter);
	OS::Pump(true);
	Sheet(out + "/dd2-dice-shake.png", 42, 60);
	Sheet(out + "/dd3-dice-result.png", 18, 150);
	// the in-game screen shape (PhoneTest.ini defaults: wider than tall): the whole table must still fit
	Ui::SetOrientation(0, false, 0.88f);
	Ui::SetInsets(0.14f, 0.06f, 0.02f, 0.02f);
	Settle();
	Sheet(out + "/dd5-dice-landscape.png", 6, 40);
	Ui::SetOrientation(0, false, 1332.0f / 756.0f);
	Ui::SetInsets(0.02f, 0.06f, 0.02f, 0.02f);
	Settle();
	Press(Ui::Key::kBack);
	OS::Pump(true);
	Settle();
	Sheet(out + "/dd4-dice-home.png", 6, 40);
	Apps::DiceSfxDump(out);  // the dice sounds, to listen to without the game

	// StarSpot: opened inside Chunks (New Atlantis) it starts on that shop; Back goes to its home page (here, nearby,
	// charts, categories); a reviewer's page; the same in Chinese
	{
		const int here = Reviews::FindShop("001440C4");
		std::vector<int> nearList;
		for (const char* k : { "0022ED89", "0022E558", "0022E53D", "0022E552", "0022E54F", "001C2BAC" }) nearList.push_back(Reviews::FindShop(k));
		Apps::ReviewsSetNear(here, nearList);
		Apps::ReviewsSetConds(std::vector<signed char>(Reviews::Atoms().size(), 0));
		Apps::ReviewsSetCredits(here, 4321);
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("starspot")) OS::Launch(*app);
		else std::printf("starspot: not registered\n");
	}
	OS::Pump(true);
	Settle();
	Sheet(out + "/sp1-starspot-here.png", 12, 40);
	for (int i = 0; i < 4; ++i) Press(Ui::Key::kDown);  // down to the first reviewers
	Settle();
	Sheet(out + "/sp2-starspot-reviews.png", 6, 40);
	Press(Ui::Key::kEnter);  // a reviewer
	Settle();
	Sheet(out + "/sp3-starspot-author.png", 12, 40);
	Press(Ui::Key::kBack);
	Press(Ui::Key::kBack);  // the home page
	Settle();
	Sheet(out + "/sp4-starspot-home.png", 12, 40);
	for (int i = 0; i < 9; ++i) Press(Ui::Key::kDown);  // charts and categories
	Settle();
	Sheet(out + "/sp5-starspot-categories.png", 6, 40);
	Press(Ui::Key::kEnter);
	Settle();
	Sheet(out + "/sp6-starspot-list.png", 12, 40);
	{
		auto v = Ui::GetSettings();
		v.language = 1;  // 中文
		Ui::SetSettings(v);
	}
	Press(Ui::Key::kBack);
	for (int i = 0; i < 9; ++i) Press(Ui::Key::kUp);
	Press(Ui::Key::kEnter);  // the shop the player is in
	Settle();
	Sheet(out + "/sp7-starspot-shop-zh.png", 12, 40);
	Ui::SetSignal(0, "");  // no signal: StarSpot shows only a notice
	OS::Invalidate();
	Sheet(out + "/sp8-starspot-offline.png", 12, 40);
	Ui::SetSignal(3, "飞船中继");
	{
		auto v = Ui::GetSettings();
		v.language = 2;
		Ui::SetSettings(v);
	}
	Press(Ui::Key::kBack);
	Press(Ui::Key::kBack);
	OS::Pump(true);
	Settle();

	// the mouse cursor (Settings > Mouse: cursor): swept over the home screen, it names what it points at; a click on
	// a tile opens that app; over Settings it selects the row under it
	for (int i = 0; i < 6 && !Ui::AtHome(); ++i) {
		Press(Ui::Key::kBack);
		OS::Pump(true);
		Settle();
	}
	Settle();
	Ui::PointerShow(true);
	Ui::SetMousePrompts(true);  // the prompt bars name the mouse buttons (m1-m4)
	auto pointTo = [](float a_x, float a_y) {
		Ui::PointerMove(-100000.0f, -100000.0f);  // the top left corner, then the place
		Ui::PointerMove(a_x, a_y);
	};
	// one line per target found, top to bottom: id and the first point over it
	auto sweep = [&](const char* a_what, int a_x0, int a_x1) {
		std::vector<int> seen;
		float            tx = -1, ty = -1;
		for (int y = 0; y < kH; y += 8) {
			for (int x = a_x0; x < a_x1; x += 8) {
				pointTo(float(x), float(y));
				const int id = Ui::PointerHover();
				if (id == INT_MIN || std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
				seen.push_back(id);
				std::printf("pointer %s: target 0x%X at %d,%d\n", a_what, unsigned(id), x, y);
				if (tx < 0 && id >= Kit::kHitTile && id < Kit::kHitCard) tx = float(x + 8), ty = float(y + 8);
			}
		}
		return std::pair{ tx, ty };
	};
	const auto [tileX, tileY] = sweep("home", 0, kW);
	{
		const bool back = Ui::HomeFlip(-1), again = Ui::HomeFlip(1);  // the wheel on the home screen
		std::printf("pointer: home page flip back %d, forward %d\n", int(back), int(again));
		Settle();
	}
	if (tileX >= 0) {
		pointTo(tileX, tileY);
		Settle();
		Sheet(out + "/m1-pointer-home.png", 6, 40);
		Ui::Key key = Ui::Key::kBack;
		const bool hit = Ui::PointerClick(&key);
		std::printf("pointer click on a tile: %d, key %d\n", int(hit), int(key));
		if (hit) Press(key);
		OS::Pump(true);
		Sheet(out + "/m2-pointer-open.png", 12, 40);
		std::string name;
		float       drain = 0;
		Ui::ShownApp(name, drain);
		std::printf("pointer: after the click the screen shows %s\n", name.c_str());
	} else {
		std::printf("pointer: no home tile found\n");
	}
	for (int i = 0; i < 6 && !Ui::AtHome(); ++i) {
		Press(Ui::Key::kBack);
		OS::Pump(true);
		Settle();
	}
	{
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("settings")) OS::Launch(*app);
	}
	OS::Pump(true);
	Settle();
	sweep("settings", kW / 2, kW / 2 + 1);
	pointTo(float(kW / 2), float(kH) * 0.55f);
	Sheet(out + "/m3-pointer-settings.png", 6, 40);
	std::printf("pointer: settings row under the cursor 0x%X\n", unsigned(Ui::PointerHover()));
	Press(Ui::Key::kBack);
	OS::Pump(true);
	Settle();
	// Profile: a click on the second tab opens it (no Enter follows)
	{
		std::lock_guard lk(OS::Lock());
		if (auto* app = OS::Find("profile")) OS::Launch(*app);
	}
	OS::Pump(true);
	Settle();
	float tabX = -1, tabY = -1;
	for (int y = 0; y < kH && tabX < 0; y += 4) {
		for (int x = 0; x < kW; x += 8) {
			pointTo(float(x), float(y));
			if (Ui::PointerHover() == 1) {
				tabX = float(x + 8), tabY = float(y + 4);
				break;
			}
		}
	}
	if (tabX >= 0) {
		pointTo(tabX, tabY);
		Ui::Key key = Ui::Key::kBack;
		const bool send = Ui::PointerClick(&key);
		std::printf("pointer: profile tab click at %d,%d sends a key %d (0 = the tab did it)\n", int(tabX), int(tabY), int(send));
		Settle();
		Sheet(out + "/m4-pointer-tab.png", 6, 40);
	} else {
		std::printf("pointer: profile tab 1 not found\n");
	}
	for (int i = 0; i < 6 && !Ui::AtHome(); ++i) {
		Press(Ui::Key::kBack);
		OS::Pump(true);
		Settle();
	}
	Ui::SetMousePrompts(false);
	Ui::PointerShow(false);

	// Russian (defaults/lang/ru.tsv): the longest texts; check nothing overflows. Each page is opened as another app.
	{
		auto v = Svc::Settings::Get();
		v.language = Lang::ModeOf("ru");
		std::printf("russian: mode %d, code %s\n", v.language, Lang::Code().c_str());
		Svc::Settings::Set(v);
		std::printf("russian: shown %s, Tr(设置) = %s\n", Lang::Code().c_str(), Tr("设置"));
	}
	for (const char* id : { "settings", "calendar", "quests", "web", "music" }) {
		{
			std::lock_guard lk(OS::Lock());
			if (auto* app = OS::Find(id)) OS::Launch(*app);
		}
		OS::Pump(true);
		Settle();
		if (std::string(id) == "settings") {
			for (int i = 0; i < 4; ++i) Press(Ui::Key::kDown);  // the language row
		}
		Sheet(out + "/z-ru-" + id + ".png", 6, 40);
	}
	Press(Ui::Key::kBack);
	OS::Pump(true);
	Settle();
	Sheet(out + "/z-ru-home.png", 6, 40);
	OS::Pump(false);  // phone put away
	std::printf("external app events: %s\n", g_extLog.c_str());
	return 0;
}
