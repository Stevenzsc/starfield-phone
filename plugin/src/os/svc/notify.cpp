#include "os/svc/notify.h"
#include "os/svc/settings.h"
#include "os/svc/time.h"

#include "lang.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace
{
	constexpr std::size_t kMaxMessages = 200;  // read from the file; Messages' option keeps 50 / 100 / 200

	std::size_t Keep() { return std::size_t(Svc::Settings::kMsgKeep[std::size_t(Svc::Settings::Get().msgKeep)]); }

	std::vector<Svc::Notify::Message> g_messages;  // newest first
	std::string                       g_file;      // UTF-8; empty until a character is loaded
	unsigned                          g_seq = 0;
	int                               g_unread = 0;
	bool                              g_reading = false;
	Svc::Notify::Banner               g_banner;

	std::filesystem::path PathOf(const std::string& a_u8) { return std::filesystem::path(std::u8string(a_u8.begin(), a_u8.end())); }

	void Save()
	{
		if (g_file.empty()) return;
		std::ofstream out(PathOf(g_file), std::ios::binary | std::ios::trunc);
		auto clean = [](std::string a_s) {
			for (auto& ch : a_s) {
				if (ch == '\t' || ch == '\n' || ch == '\r') ch = ' ';
			}
			return a_s;
		};
		for (const auto& m : g_messages) out << clean(m.stamp) << '\t' << clean(m.title) << '\t' << clean(m.text) << '\n';
	}

	void Load()
	{
		g_messages.clear();
		std::ifstream in(PathOf(g_file), std::ios::binary);
		for (std::string line; std::getline(in, line) && g_messages.size() < kMaxMessages;) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			const auto t1 = line.find('\t');
			const auto t2 = t1 == std::string::npos ? std::string::npos : line.find('\t', t1 + 1);
			if (t2 == std::string::npos) continue;
			g_messages.push_back({ line.substr(t1 + 1, t2 - t1 - 1), line.substr(t2 + 1), line.substr(0, t1) });
		}
	}
}

namespace Svc::Notify
{
	void Push(std::string a_title, std::string a_text)
	{
		char clock[16], stamp[48];
		Time::Clock(clock);
		std::snprintf(stamp, sizeof(stamp), "%s %s", Lang::MonthDay(Time::Get().month, Time::Get().day).c_str(), clock);
		if (Settings::Get().msgBanner) g_banner = { a_title, a_text, std::chrono::steady_clock::now() + kBannerTime };
		g_messages.insert(g_messages.begin(), Message{ std::move(a_title), std::move(a_text), stamp });
		if (g_messages.size() > Keep()) g_messages.resize(Keep());
		Save();
		++g_seq;
		if (!g_reading) ++g_unread;
	}

	void Flash(std::string a_title, std::string a_text)
	{
		g_banner = { std::move(a_title), std::move(a_text), std::chrono::steady_clock::now() + kBannerTime };
	}

	const std::vector<Message>& Messages() { return g_messages; }
	unsigned                    Seq() { return g_seq; }
	int                         Unread() { return g_unread; }
	void                        SetReading(bool a_reading) { g_reading = a_reading; }
	void                        MarkRead() { g_unread = 0; }

	void Clear()
	{
		g_messages.clear();
		Save();
		++g_seq;
	}

	void SetFile(const std::string& a_file)
	{
		if (a_file == g_file) return;
		g_file = a_file;
		Load();
		g_unread = 0;
		++g_seq;
	}

	const Banner& LastBanner() { return g_banner; }
}
