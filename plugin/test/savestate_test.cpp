// SaveStateTest: per-save snapshots of a character folder (src/savestate.cpp). Run by CI.
//   SaveStateTest.exe <scratch dir>     exit code 0 = all checks passed

#include "savestate.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
	int g_failed = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("%s  %s\n", a_ok ? "ok  " : "FAIL", a_what);
		if (!a_ok) ++g_failed;
	}

	void Put(const fs::path& a_file, const std::string& a_text)
	{
		fs::create_directories(a_file.parent_path());
		std::ofstream out(a_file, std::ios::binary | std::ios::trunc);
		out << a_text;
	}

	std::string Get(const fs::path& a_file)
	{
		std::ifstream      in(a_file, std::ios::binary);
		std::ostringstream s;
		s << in.rdbuf();
		return in ? s.str() : (fs::exists(a_file) ? s.str() : std::string("<missing>"));
	}

	std::size_t Count(const fs::path& a_dir)
	{
		std::size_t n = 0;
		if (!fs::is_directory(a_dir)) return 0;
		for ([[maybe_unused]] const auto& e : fs::directory_iterator(a_dir)) ++n;
		return n;
	}

	void Print(const std::string& a_line) { std::printf("      %s\n", a_line.c_str()); }
}

int main(int argc, char** argv)
{
	const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::path("savestate-scratch");
	fs::remove_all(root);
	const auto dir = root / "6567F5C6";
	SaveState::SetLog(Print);

	const std::string s1 = "Save1_6567F5C6_5A7363_000831_20261208142753_23_1_4";
	const std::string s2 = "Quicksave0_6567F5C6_5A7363_000833_20261208143142_23_1_4";
	const std::string s3 = "Autosave1_6567F5C6_5A7363_000835_20261208143247_23_1_4";

	Check(SaveState::CharacterOf(s1) == "6567F5C6", "character ID from a save name");
	Check(SaveState::CharacterOf("Exitsave0_00000000_53756D6D6572_182126_20261021135016_129_3_4").empty(), "no character in 00000000");
	Check(SaveState::CharacterOf("Save1").empty() && SaveState::CharacterOf("Save1_6567F5C").empty(), "no character in short names");
	Check(SaveState::ValidName(s1) && !SaveState::ValidName("..\\x") && !SaveState::ValidName("a/b") && !SaveState::ValidName(""),
		"save names usable as file names only");

	// the folder at the first save
	Put(dir / "seg-00001.tsv", "1\t1\t10\t100\n");
	Put(dir / "mail.tsv", "mail one\n");
	Put(dir / "apps" / "com.x.json", "{\"a\":\"1\"}");
	Check(SaveState::Snapshot(dir, s1), "snapshot 1");
	Check(SaveState::Has(dir, s1), "snapshot 1 is there");

	// play on: changes, a new file, a removed file, then the second save
	Put(dir / "seg-00001.tsv", "1\t1\t10\t100\n2\t1\t11\t150\n");
	Put(dir / "battery.txt", "level=80\n");
	fs::remove(dir / "mail.tsv");
	Check(SaveState::Snapshot(dir, s2), "snapshot 2");
	Check(Count(dir / ".state" / "objects") == 5, "objects shared: 3 + 2 new contents (the app file is shared)");

	// play on without saving, then load save 1
	Put(dir / "seg-00001.tsv", "lost progress\n");
	Put(dir / "starspot.tsv", "unsaved\n");
	Check(SaveState::Restore(dir, s1) == SaveState::Restored::kOk, "restore 1");
	Check(Get(dir / "seg-00001.tsv") == "1\t1\t10\t100\n", "restore 1: ledger as at save 1");
	Check(Get(dir / "mail.tsv") == "mail one\n", "restore 1: removed file back");
	Check(!fs::exists(dir / "battery.txt") && !fs::exists(dir / "starspot.tsv"), "restore 1: later files gone");
	Check(Get(dir / "apps" / "com.x.json") == "{\"a\":\"1\"}", "restore 1: sub folder");
	Check(fs::exists(dir / ".state" / "saves"), "restore 1: store untouched");

	// a new branch from save 1, then back to save 2
	Put(dir / "seg-00001.tsv", "1\t1\t10\t100\n2\t2\t11\t90\n");
	Check(SaveState::Snapshot(dir, s3), "snapshot 3 (other branch)");
	Check(SaveState::Restore(dir, s2) == SaveState::Restored::kOk, "restore 2");
	Check(Get(dir / "seg-00001.tsv") == "1\t1\t10\t100\n2\t1\t11\t150\n" && Get(dir / "battery.txt") == "level=80\n" && !fs::exists(dir / "mail.tsv"),
		"restore 2: save 2's branch");
	Check(SaveState::Restore(dir, s3) == SaveState::Restored::kOk && Get(dir / "seg-00001.tsv") == "1\t1\t10\t100\n2\t2\t11\t90\n",
		"restore 3: the other branch");

	// restoring the same snapshot twice changes nothing
	Check(SaveState::Restore(dir, s3) == SaveState::Restored::kOk, "restore 3 again");

	// unknown save: untouched
	Put(dir / "note.txt", "keep\n");
	Check(SaveState::Restore(dir, "Save99_6567F5C6_x") == SaveState::Restored::kNoSnapshot && Get(dir / "note.txt") == "keep\n",
		"no snapshot: folder untouched");

	// a snapshot with a missing object leaves the folder alone
	{
		const auto snap = dir / ".state" / "saves" / (s2 + ".tsv");
		std::string text = Get(snap);
		std::ofstream(snap, std::ios::binary | std::ios::trunc) << text << "0123456789abcdef-5\tghost.txt\n";
		Check(SaveState::Restore(dir, s2) == SaveState::Restored::kNoSnapshot && Get(dir / "note.txt") == "keep\n",
			"missing object: folder untouched");
		std::ofstream(snap, std::ios::binary | std::ios::trunc) << text;
	}

	// a manifest cannot write outside the folder
	{
		const auto evil = dir / ".state" / "saves" / "Save7_6567F5C6_x.tsv";
		Put(root / "outside.txt", "outside\n");
		const auto key = [&] {
			for (const auto& e : fs::directory_iterator(dir / ".state" / "objects")) return e.path().filename().string();
			return std::string{};
		}();
		Put(evil, "SPSTATE1\n" + key + "\t../outside.txt\n" + key + "\t.state/saves/x.tsv\n");
		Check(SaveState::Restore(dir, "Save7_6567F5C6_x") == SaveState::Restored::kNoSnapshot, "bad manifest is not used");
		Check(Get(root / "outside.txt") == "outside\n" && Get(dir / "note.txt") == "keep\n", "manifest paths stay inside the folder");
		Check(!fs::exists(dir / ".state" / "saves" / "x.tsv"), "manifest cannot write into the store");
		Put(evil, "SPSTATE1\n" + key + "\t/outside.txt\nEND\t1\n");
		Check(SaveState::Restore(dir, "Save7_6567F5C6_x") == SaveState::Restored::kNoSnapshot && Get(dir / "note.txt") == "keep\n",
			"rooted path in a manifest: not used");
	}

	// a manifest cut short (no end line, or a wrong count) is not used
	{
		const auto snap = dir / ".state" / "saves" / (s3 + ".tsv");
		const std::string text = Get(snap);
		const auto        end = text.find("END\t");
		std::ofstream(snap, std::ios::binary | std::ios::trunc) << text.substr(0, end);
		Check(SaveState::Restore(dir, s3) == SaveState::Restored::kNoSnapshot && Get(dir / "note.txt") == "keep\n", "manifest without its end line: not used");
		std::ofstream(snap, std::ios::binary | std::ios::trunc) << text.substr(0, end) << "END\t9\n";
		Check(SaveState::Restore(dir, s3) == SaveState::Restored::kNoSnapshot, "manifest with a wrong count: not used");
		std::ofstream(snap, std::ios::binary | std::ios::trunc) << text;
		Check(SaveState::Has(dir, s3), "manifest repaired");
	}

	// deleted saves: their snapshots and the objects only they used go
	Check(SaveState::Collect(dir, {}) == 0 && SaveState::Has(dir, s1), "empty save list collects nothing");
	Check(SaveState::Collect(dir, { s2 }) == 3, "collect: 3 snapshots of deleted saves");
	Check(!SaveState::Has(dir, s1) && SaveState::Has(dir, s2) && !SaveState::Has(dir, s3), "collect: only save 2 left");
	Check(Count(dir / ".state" / "objects") == 3, "collect: save 2 uses 3 objects");
	Check(SaveState::Restore(dir, s2) == SaveState::Restored::kOk && Get(dir / "battery.txt") == "level=80\n", "save 2 still restores");

	std::printf("%s\n", g_failed ? "FAILED" : "all passed");
	return g_failed ? 1 : 0;
}
