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

	void Register(App& a_app)
	{
		a_app.m_slot = int(g_apps.size());
		g_apps.push_back(&a_app);
	}

	void App::Push(int a_screen)
	{
		if (m_depth == kMaxDepth) return;  // deeper than any app goes: stay
		m_nav[m_depth++] = a_screen;
		Transition(1);
	}

	void App::Pop()
	{
		if (m_depth == 1) return;
		--m_depth;
		Transition(-1);
	}

	std::span<App* const> Apps() { return g_apps; }

	App* Find(const char* a_id)
	{
		for (App* a : g_apps) {
			if (std::strcmp(a->info.id, a_id) == 0) return a;
		}
		return nullptr;
	}
}
