#include "apps/apps.h"
#include "os/app.h"

namespace Apps
{
	void RegisterAll()
	{
		OS::Register(CalendarApp());
		OS::Register(SettingsApp());
	}
}
