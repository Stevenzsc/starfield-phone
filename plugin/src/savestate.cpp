// Per-save phone state store. See savestate.h.

#include "savestate.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace
{
	void (*g_log)(const std::string&) = nullptr;
	void Log(const std::string& a_line)
	{
		if (g_log) g_log(a_line);
	}

	constexpr const char* kHeader = "SPSTATE1";
	constexpr const wchar_t* kStateDir = L".state";

	fs::path StateDir(const fs::path& a_dir) { return a_dir / kStateDir; }
	fs::path ObjectDir(const fs::path& a_dir) { return StateDir(a_dir) / L"objects"; }
	fs::path SavesDir(const fs::path& a_dir) { return StateDir(a_dir) / L"saves"; }
	fs::path ManifestOf(const fs::path& a_dir, const std::string& a_save) { return SavesDir(a_dir) / fs::path(a_save + ".tsv"); }

	std::string U8(const fs::path& a_p)
	{
		const auto s = a_p.generic_u8string();
		return std::string(s.begin(), s.end());
	}
	fs::path FromU8(const std::string& a_s) { return fs::path(std::u8string(a_s.begin(), a_s.end())); }

	// content key of a file: FNV-1a 64 over the bytes + the size; "" if it cannot be read
	std::string HashFile(const fs::path& a_file)
	{
		std::ifstream in(a_file, std::ios::binary);
		if (!in) return {};
		std::uint64_t h = 0xcbf29ce484222325ull;
		std::uint64_t size = 0;
		char          buf[65536];
		while (in) {
			in.read(buf, sizeof(buf));
			const auto n = in.gcount();
			for (std::streamsize i = 0; i < n; ++i) {
				h ^= static_cast<unsigned char>(buf[i]);
				h *= 0x100000001b3ull;
			}
			size += std::uint64_t(n);
		}
		char key[48];
		std::snprintf(key, sizeof(key), "%016llx-%llu", static_cast<unsigned long long>(h), static_cast<unsigned long long>(size));
		return key;
	}

	// the key of a file, from a cache by (size, write time): only changed files are read again
	struct Stamp
	{
		std::uintmax_t           size = 0;
		fs::file_time_type::rep  time = 0;
		std::string              key;
	};
	std::map<std::wstring, Stamp> g_stamps;

	std::string KeyOf(const fs::path& a_file)
	{
		std::error_code ec;
		const auto      size = fs::file_size(a_file, ec);
		if (ec) return {};
		const auto time = fs::last_write_time(a_file, ec);
		if (ec) return {};
		auto& s = g_stamps[a_file.wstring()];
		if (!s.key.empty() && s.size == size && s.time == time.time_since_epoch().count()) return s.key;
		s.key = HashFile(a_file);
		s.size = size;
		s.time = time.time_since_epoch().count();
		return s.key;
	}

	void Remember(const fs::path& a_file, const std::string& a_key)
	{
		std::error_code ec;
		const auto      size = fs::file_size(a_file, ec);
		if (ec) return;
		const auto time = fs::last_write_time(a_file, ec);
		if (ec) return;
		g_stamps[a_file.wstring()] = { size, time.time_since_epoch().count(), a_key };
	}

	bool ValidKey(const std::string& a_key)
	{
		if (a_key.size() < 18 || a_key.size() > 40 || a_key[16] != '-') return false;
		for (std::size_t i = 0; i < a_key.size(); ++i) {
			const char c = a_key[i];
			if (i == 16) continue;
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		}
		return true;
	}

	// relative paths inside the character folder: no absolute paths, no "..", nothing in .state
	bool ValidRel(const fs::path& a_rel)
	{
		if (a_rel.empty() || a_rel.is_absolute() || a_rel.has_root_name() || a_rel.has_root_directory()) return false;
		bool first = true;
		for (const auto& part : a_rel) {
			if (part == L".." || part == L".") return false;
			if (first && part == kStateDir) return false;
			first = false;
		}
		return true;
	}

	// the folder's files (relative path -> absolute path), .state and *.tmp left out
	std::map<std::string, fs::path> ListFiles(const fs::path& a_dir)
	{
		std::map<std::string, fs::path> out;
		std::error_code                 ec;
		if (!fs::is_directory(a_dir, ec)) return out;
		for (auto it = fs::recursive_directory_iterator(a_dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
			const auto rel = it->path().lexically_relative(a_dir);
			if (it->is_directory(ec)) {
				if (rel == kStateDir) it.disable_recursion_pending();
				continue;
			}
			if (!it->is_regular_file(ec)) continue;
			if (it->path().extension() == L".tmp") continue;
			if (!ValidRel(rel)) continue;
			out[U8(rel)] = it->path();
		}
		return out;
	}

	// copy a_from to a_to through a temporary file (the target is replaced as a whole or not at all)
	bool CopyAtomic(const fs::path& a_from, const fs::path& a_to)
	{
		std::error_code ec;
		fs::create_directories(a_to.parent_path(), ec);
		auto tmp = a_to;
		tmp += L".tmp";
		fs::copy_file(a_from, tmp, fs::copy_options::overwrite_existing, ec);
		if (ec) {
			Log("savestate: copy failed " + U8(a_from) + " -> " + U8(tmp) + ": " + ec.message());
			fs::remove(tmp, ec);
			return false;
		}
		fs::rename(tmp, a_to, ec);
		if (ec) {
			Log("savestate: rename failed " + U8(tmp) + ": " + ec.message());
			fs::remove(tmp, ec);
			return false;
		}
		return true;
	}

	struct Entry
	{
		std::string key, rel;
	};

	// a snapshot's entries; false if the file is missing or not a snapshot
	bool ReadManifest(const fs::path& a_file, std::vector<Entry>& a_out)
	{
		std::ifstream in(a_file, std::ios::binary);
		if (!in) return false;
		std::string line;
		if (!std::getline(in, line)) return false;
		if (!line.empty() && line.back() == '\r') line.pop_back();
		if (line != kHeader) return false;
		bool ended = false;
		while (std::getline(in, line)) {
			if (!line.empty() && line.back() == '\r') line.pop_back();
			if (line.empty()) continue;
			if (ended) return false;  // nothing after the end line
			if (line.rfind("END\t", 0) == 0) {
				// the count of entries: a manifest cut short is not used
				if (std::strtoull(line.c_str() + 4, nullptr, 10) != a_out.size()) return false;
				ended = true;
				continue;
			}
			const auto tab = line.find('\t');
			if (tab == std::string::npos) return false;
			Entry e{ line.substr(0, tab), line.substr(tab + 1) };
			if (!ValidKey(e.key) || !ValidRel(FromU8(e.rel))) return false;  // damaged or made up: not used at all
			a_out.push_back(std::move(e));
		}
		return ended;
	}
}

namespace SaveState
{
	void SetLog(void (*a_log)(const std::string&)) { g_log = a_log; }

	bool ValidName(const std::string& a_save)
	{
		if (a_save.empty() || a_save.size() > 200 || a_save[0] == '.') return false;
		for (const char c : a_save) {
			if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
		}
		return true;
	}

	std::string CharacterOf(const std::string& a_save)
	{
		const auto a = a_save.find('_');
		if (a == std::string::npos || a + 9 > a_save.size()) return {};
		const auto id = a_save.substr(a + 1, 8);
		if (a + 9 < a_save.size() && a_save[a + 9] != '_') return {};
		for (const char c : id) {
			if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) return {};
		}
		return id == "00000000" ? std::string{} : id;
	}

	bool Has(const fs::path& a_dir, const std::string& a_save)
	{
		std::error_code ec;
		return ValidName(a_save) && fs::is_regular_file(ManifestOf(a_dir, a_save), ec);
	}

	bool Snapshot(const fs::path& a_dir, const std::string& a_save)
	{
		if (!ValidName(a_save)) {
			Log("savestate: not a usable save name '" + a_save + "'");
			return false;
		}
		const auto      started = std::chrono::steady_clock::now();
		std::error_code ec;
		fs::create_directories(ObjectDir(a_dir), ec);
		fs::create_directories(SavesDir(a_dir), ec);
		if (!fs::is_directory(ObjectDir(a_dir), ec) || !fs::is_directory(SavesDir(a_dir), ec)) {
			Log("savestate: cannot create " + U8(StateDir(a_dir)));
			return false;
		}
		std::string body = std::string(kHeader) + "\n";
		std::size_t files = 0, stored = 0;
		// each file is copied first and the copy hashed: a file written meanwhile cannot get a key that does not match
		// what is stored under it. A file that cannot be read fails the whole snapshot: a snapshot without it would
		// delete it on restore.
		const auto incoming = ObjectDir(a_dir) / L"incoming.tmp";
		for (const auto& [rel, path] : ListFiles(a_dir)) {
			fs::copy_file(path, incoming, fs::copy_options::overwrite_existing, ec);
			const auto key = ec ? std::string{} : HashFile(incoming);
			if (key.empty()) {
				Log("savestate: cannot read " + rel + (ec ? ": " + ec.message() : std::string{}) + "; no snapshot for " + a_save);
				fs::remove(incoming, ec);
				return false;
			}
			const auto obj = ObjectDir(a_dir) / fs::path(key);
			if (fs::exists(obj, ec)) {
				fs::remove(incoming, ec);
			} else {
				fs::rename(incoming, obj, ec);
				if (ec) {
					Log("savestate: cannot store " + rel + ": " + ec.message() + "; no snapshot for " + a_save);
					fs::remove(incoming, ec);
					return false;
				}
				++stored;
			}
			body += key + "\t" + rel + "\n";
			++files;
		}
		body += "END\t" + std::to_string(files) + "\n";
		const auto manifest = ManifestOf(a_dir, a_save);
		auto       tmp = manifest;
		tmp += L".tmp";
		{
			std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
			out << body;
			out.close();
			if (out.fail()) {
				Log("savestate: cannot write " + U8(tmp));
				return false;
			}
		}
		fs::rename(tmp, manifest, ec);
		if (ec) {
			Log("savestate: cannot write " + U8(manifest) + ": " + ec.message());
			fs::remove(tmp, ec);
			return false;
		}
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
		Log("savestate: snapshot " + a_save + ": " + std::to_string(files) + " files, " + std::to_string(stored) + " new, " +
			std::to_string(ms) + " ms");
		return true;
	}

	Restored Restore(const fs::path& a_dir, const std::string& a_save)
	{
		if (!Has(a_dir, a_save)) return Restored::kNoSnapshot;
		const auto         started = std::chrono::steady_clock::now();
		std::vector<Entry> entries;
		if (!ReadManifest(ManifestOf(a_dir, a_save), entries)) {
			Log("savestate: snapshot " + a_save + " is not readable");
			return Restored::kNoSnapshot;
		}
		std::error_code ec;
		// every object first: a snapshot with a missing object leaves the folder untouched
		for (const auto& e : entries) {
			if (!fs::is_regular_file(ObjectDir(a_dir) / fs::path(e.key), ec)) {
				Log("savestate: snapshot " + a_save + " misses object " + e.key + " (" + e.rel + "); folder left as it is");
				return Restored::kNoSnapshot;
			}
		}
		auto        live = ListFiles(a_dir);
		bool        ok = true;
		std::size_t written = 0, removed = 0;
		for (const auto& e : entries) {
			const auto target = a_dir / FromU8(e.rel);
			const auto it = live.find(e.rel);
			if (it != live.end()) {
				live.erase(it);
				if (KeyOf(target) == e.key) continue;
			}
			if (CopyAtomic(ObjectDir(a_dir) / fs::path(e.key), target)) {
				Remember(target, e.key);
				++written;
			} else {
				ok = false;
			}
		}
		for (const auto& [rel, path] : live) {  // files the snapshot does not have: made after that save
			if (fs::remove(path, ec)) {
				g_stamps.erase(path.wstring());
				++removed;
			} else if (ec) {
				Log("savestate: cannot remove " + rel + ": " + ec.message());
				ok = false;
			}
		}
		const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
		Log("savestate: restored " + a_save + ": " + std::to_string(entries.size()) + " files, " + std::to_string(written) + " written, " +
			std::to_string(removed) + " removed, " + std::to_string(ms) + " ms" + (ok ? "" : " (with errors)"));
		return ok ? Restored::kOk : Restored::kFailed;
	}

	int Collect(const fs::path& a_dir, const std::set<std::string>& a_saves)
	{
		if (a_saves.empty()) return 0;
		std::error_code ec;
		if (!fs::is_directory(SavesDir(a_dir), ec)) return 0;
		int                   dropped = 0;
		std::set<std::string> used;
		bool                  sweep = true;  // objects go only when every kept snapshot's list is known
		for (auto it = fs::directory_iterator(SavesDir(a_dir), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
			const auto&     p = it->path();
			std::error_code rec;
			if (p.extension() != L".tsv") {
				if (p.extension() == L".tmp") fs::remove(p, rec);
				continue;
			}
			const auto name = U8(p.stem());
			if (!a_saves.contains(name)) {
				if (fs::remove(p, rec)) ++dropped;
				continue;
			}
			std::vector<Entry> entries;
			if (!ReadManifest(p, entries)) {
				sweep = false;
				continue;
			}
			for (const auto& e : entries) used.insert(e.key);
		}
		if (ec) {
			Log("savestate: cannot list " + U8(SavesDir(a_dir)) + ": " + ec.message() + "; objects kept");
			sweep = false;
		}
		std::size_t objects = 0;
		if (sweep && fs::is_directory(ObjectDir(a_dir), ec)) {
			std::vector<fs::path> drop;
			for (auto it = fs::directory_iterator(ObjectDir(a_dir), ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
				if (!used.contains(U8(it->path().filename()))) drop.push_back(it->path());
			}
			if (ec) drop.clear();  // a partial list: keep everything
			for (const auto& p : drop) {
				std::error_code rec;
				if (fs::remove(p, rec)) ++objects;
			}
		}
		if (dropped || objects) {
			Log("savestate: collected " + std::to_string(dropped) + " snapshots of deleted saves, " + std::to_string(objects) + " unused objects");
		}
		return dropped;
	}
}
