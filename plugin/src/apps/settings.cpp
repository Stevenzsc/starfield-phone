// Settings app: the phone's settings (Left / Right change the selected one) and "About phone" (the OS, the device,
// the apps).

#include "apps/apps.h"
#include "gamepad.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/os.h"
#include "os/svc/settings.h"
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	// "语言 / Language" in every language but English, so a player who picked a language they cannot read finds it
	const char* LanguageLabel()
	{
		static std::string label;
		label = Tr("语言");
		if (Lang::Code() != "en") label += " / Language";
		return label.c_str();
	}

	// row height for a_rows rows between a_top and the button prompts (a_bottom): the usual height when they fit,
	// smaller on a short screen (the game's phone screen is shorter than the preview), so no row runs under the prompts
	int RowHeight(float a_h, int a_top, int a_bottom, int a_rows)
	{
		const int space = a_bottom - a_top - int(a_h * 0.01f);
		return std::max(1, std::min(int(a_h * 0.084f), space / std::max(1, a_rows)));
	}

	enum Screen
	{
		kList = 0,
		kAbout,
		kAppList,  // built-in apps with options, external apps with settings (StarPhoneAPI), then "App permissions"
		kPerms,    // what the player allowed or denied external apps (StarPhoneAPI Action)
		kAppPage,  // a built-in app's options (OS::App::Options)
		kWidgets,  // home widgets: which apps' cards the first home page shows
	};

	enum Row
	{
		kBrightness,
		kOpenKey,
		kSound,
		kVibration,
		kLanguage,
		kPadOpen,
		kBatteryMode,
		kMouseRow,
		kMouseSpeed,
		kWidgetsRow,  // opens Home widgets
		kAppsRow,   // opens App settings
		kAboutRow,  // opens the About screen
		kRowCount
	};

	class Settings final : public OS::App
	{
	public:
		Settings() : App({ "settings", "设置", "设", 0xE713, 0.05f }) {}  // Settings icon

		void OnOpen() override { m_sel = 0; }

		bool OnKey(OS::Key a_key) override
		{
			if (Screen() == kAbout) return false;  // Back pops (system)
			if (Screen() == kAppList) return AppListKey(a_key);
			if (Screen() == kPerms) return PermsKey(a_key);
			if (Screen() == kAppPage) return AppPageKey(a_key);
			if (Screen() == kWidgets) return WidgetsKey(a_key);
			switch (a_key) {
			case OS::Key::kUp: m_sel = (m_sel + kRowCount - 1) % kRowCount; return true;
			case OS::Key::kDown: m_sel = (m_sel + 1) % kRowCount; return true;
			case OS::Key::kEnter:
				if (m_sel == kAppsRow) {
					m_appSel = 0;
					Push(kAppList);
					return true;
				}
				if (m_sel == kWidgetsRow) {
					m_widgetSel = 0;
					m_full = false;
					Push(kWidgets);
					return true;
				}
				if (m_sel != kAboutRow) {  // a value: the next one (a mouse click on the row)
					Change(1);
					return true;
				}
				Push(kAbout);
				return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (m_sel == kAboutRow || m_sel == kAppsRow || m_sel == kWidgetsRow) return false;
				Change(a_key == OS::Key::kRight ? 1 : -1);
				return true;
			default: return false;
			}
		}

		// the mouse cursor over a row (Kit::Hit ids are row indexes of the screen shown)
		bool OnPoint(int a_id) override
		{
			if (a_id < 0) return false;
			switch (Screen()) {
			case kList: m_sel = std::min(a_id, kRowCount - 1); return true;
			case kAppList: m_appSel = a_id; return true;
			case kAppPage: m_optSel = a_id; return true;
			case kWidgets: m_widgetSel = a_id, m_full = false; return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kAbout) DrawAbout(c, a_y);
			else if (Screen() == kAppList) DrawAppList(c, a_y);
			else if (Screen() == kPerms) DrawPerms(c, a_y);
			else if (Screen() == kAppPage) DrawAppPage(c, a_y);
			else if (Screen() == kWidgets) DrawWidgets(c, a_y);
			else DrawList(c, a_y);
		}

	private:
		int m_sel = 0;
		int m_first = 0;  // first row shown on the main list (it scrolls on a short screen)
		int m_appSel = 0;
		int m_permSel = 0;
		int m_optSel = 0;
		int m_widgetSel = 0;
		bool m_full = false;  // the last pick was refused: kMaxWidgets are on
		std::string m_page;  // kAppPage: the app's id

		// apps that offer a home widget, in tile order
		static std::vector<OS::App*> CardApps()
		{
			std::vector<OS::App*> out;
			for (auto* app : OS::Apps()) {
				if (app->HasCard()) out.push_back(app);
			}
			return out;
		}

		// the picked widget ids, in order
		static std::vector<std::string> Picked()
		{
			std::vector<std::string> out;
			const std::string&       list = Svc::Settings::Get().widgets;
			std::size_t              at = 0;
			while (at < list.size()) {
				auto comma = list.find(',', at);
				if (comma == std::string::npos) comma = list.size();
				if (comma > at) out.push_back(list.substr(at, comma - at));
				at = comma + 1;
			}
			return out;
		}

		// Enter / Left / Right: the card on (at the end of the order) or off
		bool WidgetsKey(OS::Key a_key)
		{
			const auto apps = CardApps();
			const int  n = int(apps.size());
			if (n == 0) return false;
			switch (a_key) {
			case OS::Key::kUp: m_widgetSel = (m_widgetSel + n - 1) % n, m_full = false; return true;
			case OS::Key::kDown: m_widgetSel = (m_widgetSel + 1) % n, m_full = false; return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
			case OS::Key::kEnter: {
				const std::string id = apps[std::size_t(std::clamp(m_widgetSel, 0, n - 1))]->info.id;
				auto              picked = Picked();
				// ids of apps that are gone (an external app not installed now) keep their place but do not count
				int shown = 0;
				for (const auto& p : picked) {
					if (const auto* a = OS::Find(p.c_str()); a && a->HasCard()) ++shown;
				}
				if (const auto it = std::find(picked.begin(), picked.end(), id); it != picked.end()) {
					picked.erase(it);
					m_full = false;
				} else if (shown >= Svc::Settings::kMaxWidgets) {
					m_full = true;
					return true;
				} else {
					picked.push_back(id);
				}
				auto v = Svc::Settings::Get();
				v.widgets.clear();
				for (const auto& p : picked) v.widgets += (v.widgets.empty() ? "" : ",") + p;
				Svc::Settings::Set(v);
				Svc::Settings::Changed();
				return true;
			}
			default: return false;
			}
		}

		void DrawWidgets(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const int   bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("显示 / 隐藏") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("桌面小插件"));
			const auto  apps = CardApps();
			const auto  picked = Picked();
			const float nf = std::max(11.0f, H * 0.032f);
			Text(c, pad, y, Fit(m_full ? Tr("最多显示 4 个，先隐藏一个") : Tr("显示在第一页的应用上方，按选择的顺序排列"), nf, c.w - 2 * pad).c_str(), nf, m_full ? kWarn : kDim);
			y += int(nf * 1.8f);
			if (apps.empty()) return;
			m_widgetSel = std::clamp(m_widgetSel, 0, int(apps.size()) - 1);
			const int   rowH = RowHeight(H, y, bottom, int(apps.size()));
			const float f = std::min(std::max(13.0f, H * 0.042f), rowH * 0.5f);
			const int   inner = int(W * 0.03f);
			const FRect box = SelBox(SelId(), { pad, y + m_widgetSel * rowH, c.w - 2 * pad, rowH - 2 });
			for (int i = 0; i < int(apps.size()); ++i) {
				Hit(i, { pad, y + i * rowH, c.w - 2 * pad, rowH - 2 });
				if (!Covered(box, pad, y + i * rowH, c.w - 2 * pad, rowH - 2)) Rect(c, pad, y + i * rowH + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (const auto* app : apps) {
				const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
				const int  ty = y + rowH / 2 - int(f * 0.62f);
				int        tx = pad + inner;
				if (app->info.icon && HasIcon(app->info.icon)) {
					Icon(c, tx + int(f * 0.55f), ty + int(f * 0.62f), app->info.icon, f * 1.1f, sel ? kSelText : kText);
					tx += int(f * 1.6f);
				}
				Text(c, tx, ty, Fit(app->Label() ? app->Label() : Tr(app->info.nameZh), f, c.w / 2).c_str(), f, sel ? kSelText : kText);
				const auto  it = std::find(picked.begin(), picked.end(), std::string(app->info.id));
				std::string val = Tr("隐藏");
				if (it != picked.end()) {
					char buf[48];
					std::snprintf(buf, sizeof(buf), Tr("显示 · 第 %d 个"), int(it - picked.begin()) + 1);
					val = buf;
				}
				Text(c, c.w - pad - inner - TextWidth(val.c_str(), f), ty, val.c_str(), f, sel ? kSelText : (it != picked.end() ? kStripe[3] : kDim));
				y += rowH;
			}
		}

		// built-in apps that have options, in tile order
		static std::vector<OS::App*> OptionApps()
		{
			std::vector<OS::App*> out;
			std::vector<std::pair<std::string, std::string>> rows;
			for (auto* app : OS::Apps()) {
				rows.clear();
				app->Options(rows);
				if (!rows.empty()) out.push_back(app);
			}
			return out;
		}

		// the app list: built-in apps with options, external apps with settings, then App permissions
		bool AppListKey(OS::Key a_key)
		{
			const auto own = OptionApps();
			const auto apps = Ui::ExtSettingsApps();
			const int  n = int(own.size() + apps.size()) + 1;
			switch (a_key) {
			case OS::Key::kUp: m_appSel = (m_appSel + n - 1) % n; return true;
			case OS::Key::kDown: m_appSel = (m_appSel + 1) % n; return true;
			case OS::Key::kEnter:
				if (m_appSel == n - 1) {
					m_permSel = 0;
					Push(kPerms);
					return true;
				}
				if (m_appSel < 0 || m_appSel >= n - 1) return false;
				if (m_appSel < int(own.size())) {
					m_page = own[std::size_t(m_appSel)]->info.id;
					m_optSel = 0;
					Push(kAppPage);
					return true;
				}
				Pop();  // back on the list when the player comes back to Settings
				Ui::ExtOpenSettings(apps[std::size_t(m_appSel) - own.size()].first);
				return true;
			default: return false;
			}
		}

		bool AppPageKey(OS::Key a_key)
		{
			auto* app = OS::Find(m_page.c_str());
			if (!app) return false;
			std::vector<std::pair<std::string, std::string>> rows;
			app->Options(rows);
			const int n = int(rows.size());
			if (n == 0) return false;
			switch (a_key) {
			case OS::Key::kUp: m_optSel = (m_optSel + n - 1) % n; return true;
			case OS::Key::kDown: m_optSel = (m_optSel + 1) % n; return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
			case OS::Key::kEnter:
				app->ChangeOption(std::clamp(m_optSel, 0, n - 1), a_key == OS::Key::kLeft ? -1 : 1);
				return true;
			default: return false;
			}
		}

		// Enter on the only row (when there are answers) forgets them all: apps ask again
		bool PermsKey(OS::Key a_key)
		{
			if (a_key != OS::Key::kEnter || Ui::ExtPermissions().empty()) return false;
			Ui::ExtResetPermissions();
			return true;
		}

		void DrawPerms(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  perms = Ui::ExtPermissions();
			if (perms.empty()) Prompts(c, { { Tr("退格"), Tr("返回") } });
			else Prompts(c, { { "Enter", Tr("全部重置") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("应用权限"));
			const float f = std::max(13.0f, H * 0.04f);
			const int   inner = int(W * 0.03f);
			if (perms.empty()) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("还没有应用请求过权限"), f * 0.85f, kDim);
				return;
			}
			for (const auto& [app, what, allowed] : perms) {
				Text(c, pad + inner, y, Fit(app, f, c.w / 2).c_str(), f, kText);
				const char* v = allowed ? Tr("允许") : Tr("拒绝");
				Text(c, c.w - pad - inner - TextWidth(v, f), y, v, f, allowed ? kStripe[3] : kWarn);
				y += int(f * 1.3f);
				Text(c, pad + inner, y, Fit(what, f * 0.8f, c.w - 2 * pad - 2 * inner).c_str(), f * 0.8f, kDim);
				y += int(f * 1.4f);
				Rect(c, pad, y - int(f * 0.3f), c.w - 2 * pad, 1, kLine, 0.5f);
				if (y > c.h - int(H * 0.12f)) break;
			}
			TextCentered(c, c.w / 2, y + int(f * 0.4f), Tr("按 Enter 全部重置，应用下次会重新询问"), f * 0.75f, kDim);
		}

		void Change(int a_dir)
		{
			auto v = Svc::Settings::Get();
			auto wrap = [&](int a_value, int a_count) { return (a_value + a_dir + a_count) % a_count; };
			switch (m_sel) {
			case kBrightness: v.brightness += a_dir * 10; break;
			case kOpenKey: v.openKey = wrap(v.openKey, int(Svc::Settings::OpenKeys().size())); break;
			case kSound: v.sound = !v.sound; break;
			case kVibration: v.vibration = !v.vibration; break;
			case kLanguage: v.language = wrap(v.language, Lang::ModeCount()); break;  // auto / 中文 / English / files
			case kPadOpen: v.padOpen = wrap(v.padOpen, int(Gamepad::Open::kCount)); break;
			case kBatteryMode: v.battery = wrap(v.battery, 3); break;  // off / light / real
			case kMouseRow: v.mouse = wrap(v.mouse, int(std::size(Svc::Settings::kMouseModes))); break;  // off / buttons / cursor
			case kMouseSpeed: v.mouseSpeed += a_dir; break;  // clamped by Set
			default: return;
			}
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
		}

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const bool  onAbout = m_sel == kAboutRow || m_sel == kAppsRow || m_sel == kWidgetsRow;
			const int   bottom = onAbout ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } }) :
			                                   Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr("调整") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("设置"));
			// rows keep a readable height; when they do not all fit the list scrolls (only as far as the selection needs)
			const int   space = bottom - y - int(H * 0.01f);
			const int   minRowH = std::max(1, int(H * 0.072f));
			const bool  scrolls = space / minRowH < kRowCount;
			const int   rowH = scrolls ? minRowH : RowHeight(H, y, bottom, kRowCount);
			const int   visible = scrolls ? std::max(1, space / rowH) : kRowCount;
			const int   first = std::clamp(std::clamp(m_first, m_sel - visible + 1, m_sel), 0, kRowCount - visible);
			m_first = first;
			const int   last = std::min(int(kRowCount), first + visible);
			const float f = std::min(std::max(13.0f, H * 0.042f), rowH * 0.5f);
			const auto& v = Svc::Settings::Get();
			char        bright[16];
			std::snprintf(bright, sizeof(bright), "%d%%", v.brightness);
			const char* labels[kRowCount] = { Tr("屏幕亮度"), Tr("打开手机"), Tr("按键音效"), Tr("手柄震动"),
				LanguageLabel(), Tr("手柄打开"), Tr("电池消耗"), Tr("鼠标控制"), Tr("光标速度"), Tr("桌面小插件"), Tr("应用设置"), Tr("关于手机") };
			char speed[8];
			std::snprintf(speed, sizeof(speed), "%d", v.mouseSpeed + 1);
			const char* values[kRowCount] = { bright, Svc::Settings::OpenKeys()[std::size_t(v.openKey)].name,
				v.sound ? Tr("开") : Tr("关"), v.vibration ? Tr("开") : Tr("关"), Lang::ModeName(v.language),
				Tr(Gamepad::OpenName(Gamepad::Open(v.padOpen))), Tr(Svc::Settings::kBatteryModes[v.battery]),
				Tr(Svc::Settings::kMouseModes[v.mouse]), speed, "", "", "" };
			ListArea(y, y + visible * rowH);
			if (scrolls) ScrollBar(c, y, visible * rowH, kRowCount * rowH, first * rowH);
			const FRect box = SelBox(SelId(), { pad, y + (m_sel - first) * rowH, c.w - 2 * pad, rowH - 2 });
			for (int i = first; i < last; ++i) {
				const int ry = y + (i - first) * rowH;
				Hit(i, { pad, ry, c.w - 2 * pad, rowH - 2 });
				if (!Covered(box, pad, ry, c.w - 2 * pad, rowH - 2)) {
					Rect(c, pad, ry + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
				}
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = first; i < last; ++i) {
				RowMark(i, y);
				const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
				const int  ty = y + rowH / 2 - int(f * 0.62f);
				const int  inner = int(W * 0.03f);
				Text(c, pad + inner, ty, labels[i], f, sel ? kSelText : kText);
				// the value right-aligned in what the label leaves free (long ones end in "…")
				const int   free = c.w - 2 * pad - 2 * inner - TextWidth(labels[i], f) - int(f);
				std::string val = i == kAboutRow || i == kAppsRow || i == kWidgetsRow ? "›" : sel ? std::string("‹ ") + Fit(values[i], f, free - TextWidth("‹  ›", f)) + " ›" :
				                                               Fit(values[i], f, free);
				Text(c, c.w - pad - inner - TextWidth(val.c_str(), f), ty, val.c_str(), f, sel ? kSelText : kDim);
				y += rowH;
			}
		}

		void DrawAppList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  apps = Ui::ExtSettingsApps();
			const int   bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("应用设置"));
			std::vector<std::pair<int, std::string>> rowsList;
			for (auto* app : OptionApps()) rowsList.emplace_back(-2, app->Label() ? app->Label() : Tr(app->info.nameZh));
			for (const auto& a : apps) rowsList.emplace_back(a.first, a.second);
			rowsList.emplace_back(-1, Tr("应用权限"));
			m_appSel = std::clamp(m_appSel, 0, int(rowsList.size()) - 1);
			const int   rowH = RowHeight(H, y, bottom, int(rowsList.size()));
			const float f = std::min(std::max(13.0f, H * 0.042f), rowH * 0.5f);
			const FRect box = SelBox(SelId(), { pad, y + m_appSel * rowH, c.w - 2 * pad, rowH - 2 });
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			const int inner = int(W * 0.03f);
			int       row = 0;
			for (const auto& [handle, label] : rowsList) {
				Hit(row++, { pad, y, c.w - 2 * pad, rowH - 2 });
				const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
				if (!sel) Rect(c, pad, y + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
				const int ty = y + rowH / 2 - int(f * 0.62f);
				Text(c, pad + inner, ty, Fit(label, f, c.w - 2 * pad - 3 * inner).c_str(), f, sel ? kSelText : kText);
				Text(c, c.w - pad - inner - TextWidth("›", f), ty, "›", f, sel ? kSelText : kDim);
				y += rowH;
			}
		}

		// a built-in app's options: label left, value right ("‹ value ›" on the selected row)
		void DrawAppPage(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			auto*       app = OS::Find(m_page.c_str());
			const int bottom = Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr("调整") }, { Tr("退格"), Tr("返回") } });
			int       y = Header(c, a_y, app ? (app->Label() ? app->Label() : Tr(app->info.nameZh)) : Tr("应用设置"));
			if (!app) return;
			std::vector<std::pair<std::string, std::string>> rows;
			app->Options(rows);
			if (rows.empty()) return;
			m_optSel = std::clamp(m_optSel, 0, int(rows.size()) - 1);
			const int   rowH = RowHeight(H, y, bottom, int(rows.size()));
			const float f = std::min(std::max(13.0f, H * 0.042f), rowH * 0.5f);
			const int   inner = int(W * 0.03f);
			const FRect box = SelBox(SelId(), { pad, y + m_optSel * rowH, c.w - 2 * pad, rowH - 2 });
			for (int i = 0; i < int(rows.size()); ++i) {
				Hit(i, { pad, y + i * rowH, c.w - 2 * pad, rowH - 2 });
				if (!Covered(box, pad, y + i * rowH, c.w - 2 * pad, rowH - 2)) Rect(c, pad, y + i * rowH + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (const auto& [label, value] : rows) {
				const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
				const int  ty = y + rowH / 2 - int(f * 0.62f);
				Text(c, pad + inner, ty, label.c_str(), f, sel ? kSelText : kText);
				const int   free = c.w - 2 * pad - 2 * inner - TextWidth(label.c_str(), f) - int(f);
				std::string val = sel ? std::string("‹ ") + Fit(value.c_str(), f, free - TextWidth("‹  ›", f)) + " ›" : Fit(value.c_str(), f, free);
				Text(c, c.w - pad - inner - TextWidth(val.c_str(), f), ty, val.c_str(), f, sel ? kSelText : kDim);
				y += rowH;
			}
		}

		void DrawAbout(Canvas& c, int a_y)
		{
			const float H = float(c.h);
			const int   pad = Pad(c);
			Prompts(c, { { Tr("退格"), Tr("返回") } });
			int y = Header(c, a_y, Tr("关于手机"));
			// the OS name big, with the stripe under it
			const float nameF = std::max(20.0f, H * 0.075f);
			y += int(H * 0.02f);
			TextCentered(c, c.w / 2, y, OS::kName, nameF, kText);
			y += int(nameF * 1.35f);
			const int bw = std::max(6, int(H * 0.02f)), gap = std::max(2, bw / 3);
			Stripes(c, c.w / 2 - (4 * bw + 3 * gap) / 2, y, bw, std::max(3, int(H * 0.008f)), gap);
			y += int(H * 0.05f);
			// label / value rows
			const float f = std::max(13.0f, H * 0.04f);
			char        apps[16];
			std::snprintf(apps, sizeof(apps), "%zu", OS::Apps().size());
			const std::pair<const char*, const char*> rows[] = {
				{ Tr("设备"), "StarPhone Pro Max" },
				{ Tr("系统"), OS::kName },
				{ Tr("版本"), OS::kVersion },
				{ Tr("构建"), __DATE__ },
				{ Tr("内置应用"), apps },
				{ Tr("语言"), Lang::ModeName(Svc::Settings::Get().language) },
			};
			for (const auto& [label, value] : rows) {
				Text(c, pad, y, label, f, kDim);
				Text(c, c.w - pad - TextWidth(value, f), y, value, f, kText);
				y += int(f * 1.5f);
				Rect(c, pad, y - int(f * 0.3f), c.w - 2 * pad, 1, kLine, 0.5f);
			}
		}
	};
}

namespace Apps
{
	OS::App& SettingsApp()
	{
		static Settings app;
		return app;
	}
}
