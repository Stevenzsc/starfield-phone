#include "apps/apps.h"
#include "os/app.h"

namespace Apps
{
	void RegisterAll()
	{
		OS::Register(MessagesApp());
		OS::Register(QuestsApp());
		OS::Register(ProfileApp());
		OS::Register(MapApp());
		OS::Register(CalendarApp());
		OS::Register(CameraApp());
		OS::Register(GalleryApp());
		OS::Register(MusicApp());
		OS::Register(ContactsApp());
		OS::Register(ScannerApp());
		OS::Register(WebApp());
		OS::Register(ReviewsApp());
		OS::Register(SettingsApp());
		OS::Register(ChargeApp());
	}
}
