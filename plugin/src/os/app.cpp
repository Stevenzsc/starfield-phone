#include "os/app.h"
#include "os/os.h"

#include <cstring>
#include <vector>

namespace
{
	std::vector<OS::App*> g_apps;
}

namespace OS
{
	std::mutex& Lock()
	{
		static std::mutex m;
		return m;
	}

	void Register(App& a_app) { g_apps.push_back(&a_app); }

	std::span<App* const> Apps() { return g_apps; }

	App* Find(const char* a_id)
	{
		for (App* a : g_apps) {
			if (std::strcmp(a->info.id, a_id) == 0) return a;
		}
		return nullptr;
	}
}
