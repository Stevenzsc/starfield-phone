#include "os/events.h"

#include <chrono>
#include <mutex>
#include <unordered_map>

namespace
{
	using Clock = std::chrono::steady_clock;

	struct Provider
	{
		std::string prefix;
		OS::Fill    fill;
	};
	std::vector<Provider>                           g_providers;  // startup only, then read by the game thread
	std::unordered_map<std::string, Clock::time_point> g_due;      // topic -> next fill (game thread)

	struct Command
	{
		std::string prefix;
		OS::Handler handler;
	};
	std::vector<Command>     g_handlers;  // startup only
	std::mutex               g_commandLock;
	std::vector<std::string> g_commands;  // sent, not run yet (g_commandLock)

	const Provider* Find(const std::string& a_topic)
	{
		const Provider* best = nullptr;
		for (const auto& p : g_providers) {
			if (a_topic.starts_with(p.prefix) && (!best || p.prefix.size() > best->prefix.size())) best = &p;
		}
		return best;
	}
}

namespace OS
{
	void Provide(std::string a_prefix, Fill a_fill) { g_providers.push_back({ std::move(a_prefix), std::move(a_fill) }); }

	void Handle(std::string a_prefix, Handler a_handler) { g_handlers.push_back({ std::move(a_prefix), std::move(a_handler) }); }

	void Send(std::string a_command)
	{
		std::lock_guard lk(g_commandLock);
		g_commands.push_back(std::move(a_command));
	}

	void RunCommands()
	{
		std::vector<std::string> commands;
		{
			std::lock_guard lk(g_commandLock);
			if (g_commands.empty()) return;
			commands.swap(g_commands);
		}
		for (const auto& c : commands) {
			const Command* best = nullptr;
			for (const auto& h : g_handlers) {
				if (c.starts_with(h.prefix) && (!best || h.prefix.size() > best->prefix.size())) best = &h;
			}
			if (best) best->handler(c);
		}
	}

	void Feed(const std::vector<std::string>& a_topics)
	{
		// forget topics that left the screen (few topics: a linear scan beats a set)
		for (auto it = g_due.begin(); it != g_due.end();) {
			bool wanted = false;
			for (const auto& t : a_topics) wanted = wanted || t == it->first;
			it = wanted ? std::next(it) : g_due.erase(it);
		}
		const auto now = Clock::now();
		for (const auto& t : a_topics) {
			auto [it, added] = g_due.try_emplace(t, now);
			if (!added && now < it->second) continue;
			const Provider* p = Find(t);
			// no provider (UiPreview, a topic nobody serves): never ask again while it stays wanted
			const int ms = p ? p->fill(t) : 24 * 3600 * 1000;
			it->second = now + std::chrono::milliseconds(ms);
		}
	}
}
