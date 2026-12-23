// Dial pad (src/dial.cpp): the stories in defaults/dial are whole (four languages, every recording there and decoding),
// a character's progress and parcels, and a story played through the call engine. Run by CI.
//   DialTest <defaults/dial> <scratch folder>

#include "call.h"
#include "courier.h"
#include "dial.h"
#include "wem.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace
{
	int g_fail = 0;

	void Problem(const char* a_what)
	{
		std::printf("FAIL: %s\n", a_what);
		++g_fail;
	}

	void Check(bool a_ok, const std::string& a_what)
	{
		if (!a_ok) Problem(a_what.c_str());
	}

	void Recordings(const std::filesystem::path& a_folder)
	{
		std::size_t n = 0;
		double      seconds = 0;
		for (const auto& f : std::filesystem::directory_iterator(a_folder)) {
			std::ifstream           in(f.path(), std::ios::binary);
			const std::vector<char> ogg{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
			Wem::Pcm                pcm;
			const bool              ok = Wem::DecodeOgg(ogg, pcm);
			const double            length = ok ? double(pcm.samples.size()) / pcm.rate / pcm.channels : 0;
			Check(ok && pcm.channels == 1 && length > 0.4 && length < 25, "recording " + f.path().filename().string());
			seconds += length;
			++n;
		}
		std::printf("%zu recordings, %.0f s\n", n, seconds);
		Wem::Pcm junk;
		Check(!Wem::DecodeOgg({}, junk) && !Wem::DecodeOgg(std::vector<char>(200, 'x'), junk), "junk is no recording");
	}

	void Stories(const std::filesystem::path& a_dir)
	{
		for (const auto& e : Dial::Entries()) {
			double hours = 1000;
			for (int i = 0; i < int(e.chapters.size()); ++i) {
				const auto& c = e.chapters[std::size_t(i)];
				int         chapter = -2;
				if (i) {
					Check(!Dial::Make(e, hours + c.wait / 2, chapter).steps.empty() && chapter == -1, e.key + ": waits for the next chapter");
					Check(!Dial::StateOf(e, hours + c.wait / 2).news && Dial::StateOf(e, hours + c.wait).news, e.key + ": news when it is ready");
					hours += c.wait;
				}
				const auto script = Dial::Make(e, hours, chapter);
				Check(chapter == i && script.steps.size() == c.steps.size() && script.id == e.Id(), e.key + ": chapter " + std::to_string(i));
				Dial::Called(e);
				Dial::Heard(e, chapter, { "flag" + std::to_string(i) }, hours);
				Dial::Heard(e, chapter, {}, hours);  // a second time changes nothing
				if (i % 2) Dial::Open(a_dir);        // the game was closed and started again
				if (!c.reward.items.empty()) {
					Check(Dial::Due(hours + c.reward.hours - 0.5).empty(), e.key + ": the parcel is on its way");
					const auto due = Dial::Due(hours + c.reward.hours + 0.5);
					Check(due.size() == 1 && due[0].from == &e && due[0].what == &c.reward, e.key + ": the parcel arrives");
					Check(Dial::Due(hours + 1000).empty(), e.key + ": once");
				}
			}
			int        chapter = -2;
			const auto script = Dial::Make(e, hours + 1000, chapter);
			Check(chapter == -1 && script.steps.size() == 1 && script.flags.size() == e.chapters.size(), e.key + ": the story is over");
		}
	}

	// a courier goes out once, comes back once, and what it brought holds while they stay there
	void Couriers(const std::filesystem::path& a_dir)
	{
		Check(!Courier::Send("dial:a", 10) && Courier::Back(100).empty(), "no courier without a character");
		Courier::Open(a_dir);
		Check(Courier::Send("dial:a", 10) && !Courier::Send("dial:a", 10.1) && Courier::OnWay("dial:a"), "one courier at a time");
		Check(Courier::Send("crew:0029D488", 10.3) && !Courier::Knows("dial:a", 0), "nothing is known yet");
		Courier::Open(a_dir);  // the game was closed and started again
		Check(Courier::Back(10.4).empty(), "on its way");
		auto back = Courier::Back(10.6);
		Check(back.size() == 1 && back[0] == "dial:a" && Courier::Back(10.6).empty(), "the first is back, once");
		Courier::Learned("dial:a", 0);
		Check(Courier::Back(10.9).size() == 1, "the second is back");
		Courier::Learned("crew:0029D488", 0x3F5A1);
		Courier::Open(a_dir);
		Check(Courier::Knows("dial:a", 0) && Courier::Knows("crew:0029D488", 0x3F5A1), "both are known, also after a restart");
		Check(!Courier::Knows("crew:0029D488", 0x3F59A) && !Courier::Knows("dial:b", 0), "not when they moved on, not somebody else");
		Check(Courier::Send("crew:0029D488", 20) && !Courier::Knows("crew:0029D488", 0x3F5A1), "ask again");
		Check(Courier::Back(5).size() == 1, "an older save does not wait for ever");
		Courier::Close();
		Check(!Courier::OnWay("dial:a") && !Courier::Knows("dial:a", 0), "closed");
	}

	// plays a chapter, first choices, lines skipped
	void Play()
	{
		const auto* e = Dial::Find("pdin");
		int         chapter = -1;
		auto        script = Dial::Make(*e, 5, chapter);
		script.flags.clear();
		Check(Call::StartScript(script), "a story starts");
		bool said = false, asked = false;
		for (int i = 0; i < 3000 && Call::Active(); ++i) {
			const auto v = Call::Get();
			if (v.phase == Call::Phase::kTalking) said |= !v.line.empty() && !v.player, Call::Skip();
			if (v.phase == Call::Phase::kMenu) asked = true, Call::Choose(0);
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		Call::Result r;
		Check(said && asked && Call::Get().phase == Call::Phase::kEnded, "it is played to the end");
		Check(Call::TakeResult(r) && r.id == e->Id() && r.flags == std::set<std::string>{ "potato" } && !Call::TakeResult(r), "and counts, with the choice");
		Check(Call::StartScript(script), "again");
		std::this_thread::sleep_for(std::chrono::milliseconds(300));
		Call::Stop();
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		Check(!Call::TakeResult(r), "hung up early: does not count");
		script.tooFar = true;
		script.farNote = "a courier";
		Check(Call::StartScript(script), "too far away");
		for (int i = 0; i < 200 && Call::Active(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
		Check(Call::Get().tooFar && Call::Get().line == "a courier" && !Call::TakeResult(r), "does not get through");
		Call::Stop();
	}
}

int main(int argc, char** argv)
{
	const std::filesystem::path folder = argc > 1 ? argv[1] : "defaults/dial", scratch = argc > 2 ? argv[2] : "dial-scratch";
	Dial::SetLog([](const char* a_msg) { std::printf("%s\n", a_msg); });
	Call::SetLog([](const char* a_msg) { std::printf("%s\n", a_msg); });
	Check(Dial::Load(folder), "the numbers load");
	const auto lines = Dial::Check(Problem);
	std::printf("%zu spoken lines\n", lines);
	Check(lines > 200, "all lines are read");
	Recordings(folder / "voice");
	Check(Dial::Match("1957").size() == 1 && Dial::Match("1957")[0]->Number() == "1957:PDIN", "1957");
	Check(Dial::Match("3974").size() == 2, "two numbers share 3974");
	Check(Dial::Match("2233").size() == 1 && Dial::Match("2233")[0]->Number() == "CAFFIEND", "the number made of letters");
	Check(Dial::Match("4393").empty() && Dial::Match("0000").empty(), "no such number");
	std::filesystem::remove_all(scratch);
	std::filesystem::create_directories(scratch);
	Dial::Open(scratch);
	Stories(scratch);
	Dial::Close();
	Couriers(scratch);
	Play();
	std::printf(g_fail ? "%d failed\n" : "ok\n", g_fail);
	return g_fail ? 1 : 0;
}
