// Settings app: the phone's settings (Left / Right change the selected one) and "About phone" (the OS, the device,
// the apps).

#include "apps/apps.h"
#include "gamepad.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/os.h"
#include "os/svc/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kList = 0,
		kAbout,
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
			switch (a_key) {
			case OS::Key::kUp: m_sel = (m_sel + kRowCount - 1) % kRowCount; return true;
			case OS::Key::kDown: m_sel = (m_sel + 1) % kRowCount; return true;
			case OS::Key::kEnter:
				if (m_sel != kAboutRow) return false;
				Push(kAbout);
				return true;
			case OS::Key::kLeft:
			case OS::Key::kRight:
				if (m_sel == kAboutRow) return false;
				Change(a_key == OS::Key::kRight ? 1 : -1);
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kAbout) DrawAbout(c, a_y);
			else DrawList(c, a_y);
		}

	private:
		int m_sel = 0;

		void Change(int a_dir)
		{
			auto v = Svc::Settings::Get();
			auto wrap = [&](int a_value, int a_count) { return (a_value + a_dir + a_count) % a_count; };
			switch (m_sel) {
			case kBrightness: v.brightness += a_dir * 10; break;
			case kOpenKey: v.openKey = wrap(v.openKey, int(Svc::Settings::OpenKeys().size())); break;
			case kSound: v.sound = !v.sound; break;
			case kVibration: v.vibration = !v.vibration; break;
			case kLanguage: v.language = wrap(v.language, 3); break;  // auto / 中文 / English
			case kPadOpen: v.padOpen = wrap(v.padOpen, int(Gamepad::Open::kCount)); break;
			case kBatteryMode: v.battery = wrap(v.battery, 3); break;  // off / light / real
			default: return;
			}
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
		}

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const bool  onAbout = m_sel == kAboutRow;
			if (onAbout) Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("打开") }, { Tr("退格"), Tr("返回") } });
			else Prompts(c, { { "↑↓", Tr("选择") }, { "←→", Tr("调整") }, { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("设置"));
			const int   rowH = int(H * 0.084f);
			const float f = std::max(13.0f, H * 0.042f);
			const auto& v = Svc::Settings::Get();
			char        bright[16];
			std::snprintf(bright, sizeof(bright), "%d%%", v.brightness);
			const char* labels[kRowCount] = { Tr("屏幕亮度"), Tr("打开手机"), Tr("按键音效"), Tr("手柄震动"),
				Lang::English() ? "Language" : "语言 / Language", Tr("手柄打开"), Tr("电池消耗"), Tr("关于手机") };
			const char* values[kRowCount] = { bright, Svc::Settings::OpenKeys()[std::size_t(v.openKey)].name,
				v.sound ? Tr("开") : Tr("关"), v.vibration ? Tr("开") : Tr("关"), Lang::ModeName(v.language),
				Tr(Gamepad::OpenName(Gamepad::Open(v.padOpen))), Tr(Svc::Settings::kBatteryModes[v.battery]), "" };
			const FRect box = SelBox(SelId(), { pad, y + m_sel * rowH, c.w - 2 * pad, rowH - 2 });
			for (int i = 0; i < kRowCount; ++i) {
				if (!Covered(box, pad, y + i * rowH, c.w - 2 * pad, rowH - 2)) {
					Rect(c, pad, y + i * rowH + rowH - 2, c.w - 2 * pad, 1, kLine, 0.7f);
				}
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = 0; i < kRowCount; ++i) {
				const bool sel = Covered(box, pad, y, c.w - 2 * pad, rowH - 2);
				const int  ty = y + rowH / 2 - int(f * 0.62f);
				const int  inner = int(W * 0.03f);
				Text(c, pad + inner, ty, labels[i], f, sel ? kSelText : kText);
				// the value right-aligned in what the label leaves free (long ones end in "…")
				const int   free = c.w - 2 * pad - 2 * inner - TextWidth(labels[i], f) - int(f);
				std::string val = i == kAboutRow ? "›" : sel ? std::string("‹ ") + Fit(values[i], f, free - TextWidth("‹  ›", f)) + " ›" :
				                                               Fit(values[i], f, free);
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
