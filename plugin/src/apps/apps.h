#pragma once

namespace OS
{
	class App;
}

// The built-in ConstellationOS apps, one file each (apps/<name>.cpp). Registered in tile order by Apps::RegisterAll.
namespace Apps
{
	OS::App& CalendarApp();
	OS::App& SettingsApp();

	void RegisterAll();  // once at startup
}
