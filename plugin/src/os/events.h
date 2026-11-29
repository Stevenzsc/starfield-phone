#pragma once

#include <functional>
#include <string>
#include <vector>

// ConstellationOS data feeds: the game side provides, the shown page asks.
//
// A page that shows game data names topics ("quests", "info:ship", "radar:50", "@news"). The game side registers one
// provider per topic prefix at startup. Every tick OS::Pump (game thread) works out the topics the screen needs and
// calls each provider when it is due, without the OS lock: at once when its topic appears, then after the delay the
// provider returned. A topic that leaves the screen is forgotten, so coming back fills it at once again.
// This file does not use CommonLibSF.
namespace OS
{
	// a_fill(topic) loads the data and hands it to the UI (Ui::Set*); returns milliseconds until the next fill
	using Fill = std::function<int(const std::string& a_topic)>;
	void Provide(std::string a_prefix, Fill a_fill);  // startup; the longest matching prefix wins

	// OS::Pump: feed the topics wanted now (game thread, without the OS lock)
	void Feed(const std::vector<std::string>& a_topics);

	// ---- commands: an app asks the game side to do something ("summon:0001ABCD") ----
	// Send from any thread (also with the OS lock held); the handler with the longest matching prefix runs in
	// OS::Pump on the game thread without the OS lock, in the order sent.
	using Handler = std::function<void(const std::string& a_command)>;
	void Handle(std::string a_prefix, Handler a_handler);  // game side, startup
	void Send(std::string a_command);
	void RunCommands();  // OS::Pump
}
