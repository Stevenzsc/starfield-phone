#pragma once

#include <string>

namespace OS
{
	class App;
}
namespace Gfx
{
	struct Canvas;
}
namespace Ui
{
	enum class Info;
}

// The built-in ConstellationOS apps, one file each (apps/<name>.cpp). Registered in tile order by Apps::RegisterAll.
namespace Apps
{
	OS::App& MessagesApp();
	OS::App& QuestsApp();
	OS::App& ProfileApp();
	OS::App& MapApp();
	OS::App& CalendarApp();
	OS::App& CameraApp();
	OS::App& GalleryApp();
	OS::App& ContactsApp();
	OS::App& MusicApp();
	OS::App& ScannerApp();
	OS::App& WebApp();
	OS::App& SettingsApp();
	OS::App& ChargeApp();
	OS::App& DiceApp();  // hidden: not in RegisterAll, see InstallHidden

	void RegisterAll();  // once at startup

	// hidden apps: the dice app (星河骰宝) gets its tile once the player follows its SolNet forum link. InstallHidden
	// registers it when Settings say it is installed (after RegisterAll and after the ini is read); OpenHidden (a
	// SolNet "app:<id>" link, OnKey with the OS lock held) installs it, saves that, and opens it. False: no such app.
	void InstallHidden();
	bool OpenHidden(const std::string& a_id);

	// dice app, game side (without the OS lock): the player's credits (-1 unknown), and a refused round
	void DiceSetCredits(long long a_credits);
	void DiceRefused();
	void DiceForceNext(int a_d1, int a_d2, int a_d3);  // UiPreview: the next throw lands on these (OS lock held)
	void DiceSfxDump(const std::string& a_dir);        // UiPreview: every dice sound as sfx-*.wav in a_dir

	// info pages (apps/info.cpp), also shown by the Star Map app: the rows from a_y down to a_bottom ("loading" until
	// they arrive, a_empty when there are none), how many there are, and "loading" again (OS lock held)
	void DrawInfoRows(Gfx::Canvas& c, int a_y, int a_bottom, Ui::Info a_page, int a_scroll, const char* a_empty);
	int  InfoRowCount(Ui::Info a_page);
	void InfoReload(Ui::Info a_page);
}
