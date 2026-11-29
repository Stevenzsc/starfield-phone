// BatteryTest: drain, standby, fill and the battery file (src/battery.cpp). Run by CI.
//   BatteryTest.exe <scratch dir>     exit code 0 = all checks passed

#include "battery.h"

#include <cmath>
#include <cstdio>
#include <filesystem>

namespace
{
	int g_failed = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("%s  %s\n", a_ok ? "ok  " : "FAIL", a_what);
		if (!a_ok) ++g_failed;
	}

	bool Near(double a, double b) { return std::abs(a - b) < 1e-6; }

	double Used(const char* a_name)
	{
		const auto& u = Battery::UsageSinceFull().used;
		const auto  it = u.find(a_name);
		return it == u.end() ? 0.0 : it->second;
	}
}

int main(int argc, char** argv)
{
	namespace fs = std::filesystem;
	const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::path("battery-scratch");
	fs::remove_all(root);
	fs::create_directories(root / "a");
	fs::create_directories(root / "b");

	Battery::Open(root / "a");
	Check(Near(Battery::Level(), 100.0), "new character starts full");

	Battery::Load screen;
	screen.screenOn = true;
	Battery::Drain(2.5 * 3600.0, screen, Battery::kReal);
	Check(Near(Battery::Level(), 0.0) && Battery::Empty(), "real mode: 2.5 h of screen at full brightness empties it");
	Check(Battery::Percent() == 0, "empty shows 0 %");

	Battery::Fill();
	Check(Near(Battery::Level(), 100.0), "fill");

	Battery::Drain(2.5 * 3600.0, screen, Battery::kLight);
	Check(Near(Battery::Level(), 50.0), "light mode drains half");

	Battery::Drain(3600.0, screen, Battery::kOff);
	Battery::Standby(100.0, Battery::kOff);
	Check(Near(Battery::Level(), 50.0), "off mode does not drain");

	Battery::Standby(24.0, Battery::kReal);
	Check(Near(Battery::Level(), 44.0), "standby: 6 % a game day");
	Battery::Standby(-5.0, Battery::kReal);
	Check(Near(Battery::Level(), 44.0), "clock moving back changes nothing");

	Battery::Load camera = screen;
	camera.app = "相机";
	camera.appDrain = 1.0;
	Battery::Fill();
	Battery::Drain(900.0, camera, Battery::kReal);
	Check(Near(Battery::Level(), 80.0), "camera doubles the drain");
	Check(Near(Used("相机"), 20.0), "usage: the screen and the app's drain count for the shown app");
	Check(Near(Battery::UsageSinceFull().screenSeconds, 900.0), "usage: screen-on time");
	Battery::Load both = camera;
	both.music = true;
	Battery::Drain(900.0, both, Battery::kReal);
	Check(Near(Used("相机"), 40.0) && Near(Used(Battery::kMusicUse), 3.0), "usage: music playback counts on its own");
	Battery::Fill();
	Check(Battery::UsageSinceFull().used.empty() && Near(Battery::UsageSinceFull().screenSeconds, 0.0), "fill clears the usage");
	Battery::Drain(1e9, screen, Battery::kReal);
	Check(Near(Used("主屏幕"), 100.0), "usage stops at an empty battery");

	Battery::Load music;
	music.music = true;
	Battery::Fill();
	Battery::Drain(3600.0, music, Battery::kReal);
	Check(Battery::Level() < 100.0 && Battery::Level() > 85.0, "music drains with the phone away");

	Battery::Drain(1e9, screen, Battery::kReal);
	Check(Near(Battery::Level(), 0.0), "never below 0");
	Battery::Fill();
	Battery::Drain(0.5, screen, Battery::kReal);
	Check(Battery::Percent() == 100, "99.99 % shows 100 %");

	// files: each character keeps its own level
	Battery::Fill();
	Battery::Standby(48.0, Battery::kReal);  // 88 %
	Battery::Open(root / "b");               // saves a
	Check(Near(Battery::Level(), 100.0), "second character starts full");
	Battery::Standby(24.0, Battery::kReal);  // 94 %
	Battery::Open(root / "a");               // saves b
	Check(Near(Battery::Level(), 88.0), "first character's level read back");
	Check(Near(Used(Battery::kStandbyUse), 12.0), "first character's usage read back");
	Battery::Open(root / "b");
	Check(Near(Battery::Level(), 94.0), "second character's level read back");

	std::printf("%s\n", g_failed ? "FAILED" : "all passed");
	return g_failed ? 1 : 0;
}
