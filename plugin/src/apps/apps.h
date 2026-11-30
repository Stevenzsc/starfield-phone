#pragma once

namespace OS
{
	class App;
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

	void RegisterAll();  // once at startup
}
