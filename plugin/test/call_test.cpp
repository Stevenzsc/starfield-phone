// Phone calls (src/call.cpp). In CI: the table in defaults/web is whole (every goto exists, every call can end).
//   CallTest <calls.tsv>
// By hand, with an installed game (nothing of it is in the repo):
//   CallTest wem <codebooks.bin> <starts.bin> <out folder> <file.wem>...   decode voice files to .wav
//   CallTest voice <Data> <voice type> <8 hex ID> <out.wem>                a voice file out of the Voices archives
//   CallTest portrait <Textures10.ba2> <texture name> <out.bmp>
//   CallTest talk <calls.tsv> <Data> <NPC hex> <codebooks.bin> <starts.bin>   a call, first choices picked by themselves

#include "call.h"
#include "gamefiles.h"
#include "os/mosaic.h"
#include "wem.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

	void Check(bool a_ok, const char* a_what)
	{
		if (!a_ok) Problem(a_what);
	}

	std::vector<char> Bytes(const std::filesystem::path& a_path)
	{
		std::ifstream in(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	bool Codebooks(const char* a_data, const char* a_starts)
	{
		const auto                 d = Bytes(a_data), s = Bytes(a_starts);
		std::vector<std::uint32_t> starts(s.size() / 4);
		std::memcpy(starts.data(), s.data(), starts.size() * 4);
		return Wem::SetCodebooks({ d.begin(), d.end() }, starts);
	}

	int DecodeAll(int argc, char** argv)
	{
		Check(Codebooks(argv[2], argv[3]), "codebooks");
		for (int i = 5; i < argc; ++i) {
			Wem::Pcm    pcm;
			const char* err = "";
			const bool  ok = Wem::Decode(Bytes(argv[i]), pcm, &err);
			std::printf("%s: %s %zu samples, %d Hz, %d ch\n", argv[i], ok ? "ok" : err, pcm.samples.size(), pcm.rate, pcm.channels);
			Check(ok, "voice file decodes");
			// a damaged file must fail, not crash
			for (int k = 0; k < 200; ++k) {
				auto bad = Bytes(argv[i]);
				if (k % 2) bad.resize(bad.size() * std::size_t(k) / 200);
				else bad[std::size_t(k * 7919) % bad.size()] ^= char(0x55 + k);
				Wem::Pcm junk;
				Wem::Decode(bad, junk);
			}
			std::ofstream out(std::filesystem::path(argv[4]) / std::filesystem::path(argv[i]).filename().replace_extension(".wav"), std::ios::binary);
			const std::uint32_t bytes = std::uint32_t(pcm.samples.size() * 2), riff = bytes + 36, sixteen = 16, rate = std::uint32_t(pcm.rate);
			const std::uint16_t one = 1, ch = std::uint16_t(pcm.channels), align = std::uint16_t(ch * 2), bits = 16;
			const std::uint32_t avg = rate * align;
			auto                put = [&](const auto& a_v) { out.write(reinterpret_cast<const char*>(&a_v), sizeof(a_v)); };
			out.write("RIFF", 4), put(riff), out.write("WAVEfmt ", 8), put(sixteen), put(one), put(ch), put(rate), put(avg), put(align), put(bits);
			out.write("data", 4), put(bytes), out.write(reinterpret_cast<const char*>(pcm.samples.data()), bytes);
		}
		return g_fail;
	}

	// the avatar on the HUD card: the patches cover the disc once, each closed
	void MosaicChecks()
	{
		const int                 w = 320, h = 200;
		std::vector<std::uint8_t> px;
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				for (const int v : { x * 7 % 256, y * 5 % 256, (x ^ y) % 256, 255 }) px.push_back(std::uint8_t(v));
			}
		}
		const auto patches = Mosaic::Disc(px.data(), w, h, 10, 20, 72);
		double     area = 0;
		std::size_t ops = 0;
		for (std::size_t i = 1; i < patches.size(); ++i) {  // [0] is the base disc
			float sx = 0, sy = 0, lx = 0, ly = 0;
			for (const auto& op : patches[i].path) {
				++ops;
				if (op.kind == 0 || op.kind == 3) Check(lx == sx && ly == sy, "a contour is closed");
				if (op.kind == 0) sx = lx = op.x, sy = ly = op.y;
				if (op.kind != 1) continue;
				area += (double(lx) * op.y - double(op.x) * ly) / 2;
				lx = op.x, ly = op.y;
				Check(lx >= 10 && lx <= 82.01f && ly >= 20 && ly <= 92.01f, "inside the box");
			}
			Check(patches[i].path.back().kind == 3, "a patch ends its fill");
		}
		std::printf("mosaic: %zu patches, %zu ops, area %.1f\n", patches.size(), ops, area);
		Check(patches.size() > 8 && patches.size() <= 33 && std::abs(area - 3.14159 * 36 * 36) < 60, "the patches cover the disc");
		Check(Mosaic::Disc(nullptr, 0, 0, 0, 0, 10).empty(), "no picture");
	}

	int Portrait(char** argv)
	{
		std::vector<std::uint8_t> px;
		int                       w = 0, h = 0;
		if (!GameFiles::Texture(argv[2], argv[3], 512, px, w, h)) return Problem("texture"), 1;
		for (std::size_t i = 0; i + 3 < px.size(); i += 4) std::swap(px[i], px[i + 2]);
		std::ofstream       out(argv[4], std::ios::binary);
		const std::uint32_t head[] = { std::uint32_t(54 + px.size()), 0, 54, 40, std::uint32_t(w), std::uint32_t(-h), 0x00200001, 0, 0, 0, 0, 0, 0 };
		out.write("BM", 2), out.write(reinterpret_cast<const char*>(head), sizeof(head)), out.write(reinterpret_cast<const char*>(px.data()), std::streamsize(px.size()));
		std::printf("%d x %d\n", w, h);
		return 0;
	}

	int Talk(char** argv)
	{
		Check(Codebooks(argv[5], argv[6]), "codebooks");
		Call::LoadTable(argv[2]);
		Call::SetVolume(5);
		Call::Setup s;
		s.id = 1;
		s.npc = std::uint32_t(std::strtoul(argv[4], nullptr, 16));
		s.player = "Player";
		s.data = argv[3];
		s.langs = { "en" };
		s.wants = true;
		for (const auto& t : Call::Terms(s.npc)) {  // calm, not involved
			if (t.ends_with("=0") || t.ends_with("{0") || t.ends_with("<2")) s.holds.insert(t);
		}
		Check(Call::Start(s), "call starts");
		std::string last;
		int         menu = 0;
		const auto  until = std::chrono::steady_clock::now() + std::chrono::seconds(60);
		while (Call::Active() && std::chrono::steady_clock::now() < until) {
			const auto v = Call::Get();
			if (v.line != last && !v.line.empty()) std::printf("%s %s\n", v.player ? ">" : " ", v.line.c_str());
			if (v.line != last) std::this_thread::sleep_for(std::chrono::milliseconds(800)), Call::Skip();
			last = v.line;
			if (v.phase == Call::Phase::kMenu && v.menu != menu) {
				menu = v.menu;
				for (const auto& o : v.options) std::printf("    [%s]\n", o.c_str());
				Call::Choose(menu % int(v.options.size()));
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
		std::printf("ended: %d\n", Call::Get().phase == Call::Phase::kEnded);
		return g_fail;
	}
}

int main(int argc, char** argv)
{
	const std::string mode = argc > 1 ? argv[1] : "defaults/web/calls.tsv";
	Call::SetLog([](const char* a_msg) { std::printf("%s\n", a_msg); });
	if (mode == "wem" && argc > 5) return DecodeAll(argc, argv);
	if (mode == "portrait" && argc > 4) return Portrait(argv);
	if (mode == "talk" && argc > 6) return Talk(argv);
	if (mode == "voice" && argc > 5) {
		GameFiles::Voices v;
		std::vector<char> data;
		std::printf("%zu files\n", v.Open(argv[2], argv[3]));
		if (!v.Read(std::uint32_t(std::strtoul(argv[4], nullptr, 16)), data)) return Problem("voice file"), 1;
		std::ofstream(argv[5], std::ios::binary).write(data.data(), std::streamsize(data.size()));
		return 0;
	}

	Check(Call::LoadTable(mode), "the table loads");
	Check(Call::Check(Problem) >= 30, "at least 30 people");
	for (const std::uint32_t npc : { 0x5983u, 0x5999u, 0x59A7u, 0x5787u }) Check(Call::Has(npc) && !Call::Terms(npc).empty(), "a companion");
	Check(!Call::Has(0x7), "nobody else");

	// no game files here: a call to somebody unknown does not start, one that finds no text ends by itself, an incoming
	// one can be answered or hung up
	Call::Setup s;
	s.id = 5;
	s.npc = 0x7;
	Check(!Call::Start(s), "unknown person");
	Check(Call::Get().phase == Call::Phase::kNone, "no call");
	auto wait = [](Call::Phase a_phase, int a_seconds) {
		for (int i = 0; i < a_seconds * 50 && Call::Get().phase != a_phase; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
		return Call::Get().phase == a_phase;
	};
	s.npc = 0x5983;
	s.data = "no-such-folder";
	Check(Call::Start(s) && Call::Active() && Call::Get().id == 5, "ringing");
	Check(wait(Call::Phase::kEnded, 10), "a call without text ends");
	s.incoming = s.wants = true;
	Check(Call::Start(s) && Call::Get().phase == Call::Phase::kIncoming, "incoming");
	Call::Answer();
	Check(wait(Call::Phase::kEnded, 5) && !Call::Get().missed, "answered");
	s.incoming = false;
	s.declines = true;
	Check(Call::Start(s) && wait(Call::Phase::kEnded, 10) && Call::Get().declined, "somebody close by declines");
	s.incoming = true;
	s.declines = false;
	MosaicChecks();
	Check(Call::Start(s), "incoming again");
	Call::Stop();
	Check(Call::Get().phase == Call::Phase::kNone && !Call::Active(), "declined");
	std::printf(g_fail ? "%d problems\n" : "calls: all checks passed\n", g_fail);
	return g_fail ? 1 : 0;
}
