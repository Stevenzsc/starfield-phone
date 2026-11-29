#include "apps/apps.h"
#include "os/app.h"

namespace Apps
{
	void RegisterAll()
	{
		OS::Register(MessagesApp());
		OS::Register(CalendarApp());
		OS::Register(ContactsApp());
		OS::Register(ScannerApp());
		OS::Register(SettingsApp());
	}
}
