// SSNN stories: table, unlock rules, text from the game's strings files (loose or in the localization archive). See ssnn.h.
//
// BA2 (GNRL): "BTDX", u32 version, "GNRL", u32 file count, u64 name table offset; version 2 adds 8 bytes, version 3
// 12 (the last u32 = compression, 3 = LZ4). Entries of 36 bytes: u32 name hash, char[4] ext, u32 dir hash, u32 flags,
// u64 data offset, u32 packed size (0 = stored), u32 size, u32 align. Name table: u16 length + bytes per file.
// .ilstrings: u32 count, u32 data size, count x (u32 id, u32 offset), then at 8 + 8 * count + offset: u32 length (with
// the trailing 0) and the UTF-8 text.

#include "ssnn.h"

#include "lang.h"

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>

namespace
{
	namespace fs = std::filesystem;

	void (*g_log)(const char*) = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	struct Cond
	{
		std::uint32_t quest = 0, stage = 0;
		bool          done = true;
	};

	std::vector<Ssnn::Story>                     g_stories;
	std::vector<std::uint32_t>                   g_intro;
	std::map<int, std::pair<std::uint32_t, std::vector<Cond>>> g_rules;  // rule -> (scene, conditions)
	bool                                         g_tableLoaded = false;

	std::mutex                                       g_textLock;
	std::unordered_map<std::uint32_t, std::string>   g_text;  // g_textLock
	std::string                                      g_textLang;  // Key() of the languages g_text was loaded for (g_textLock)
	std::string                                      g_failed;    // g_textLock
	std::atomic_bool                                 g_loading{ false };

	std::vector<std::string> Split(const std::string& a_line)
	{
		std::vector<std::string> out(1);
		for (char ch : a_line) {
			if (ch == '\t') out.emplace_back();
			else if (ch != '\r') out.back() += ch;
		}
		return out;
	}

	std::uint32_t Hex(const std::string& a_s) { return std::uint32_t(std::strtoul(a_s.c_str(), nullptr, 16)); }

	std::string Lower(std::string a_s)
	{
		for (auto& c : a_s) c = char(std::tolower(static_cast<unsigned char>(c)));
		return a_s;
	}

	// one file out of a GNRL archive
	bool ReadFromBa2(const fs::path& a_ba2, const std::string& a_name, std::vector<char>& a_out, std::string& a_err)
	{
		std::error_code ec;
		const auto      fileSize = fs::file_size(a_ba2, ec);
		if (ec) return a_err = "cannot open the archive", false;
		std::ifstream f(a_ba2, std::ios::binary);
		if (!f) return a_err = "cannot open the archive", false;
		char          magic[4], type[4];
		std::uint32_t version = 0, count = 0, comp = 0;
		std::uint64_t nameOffset = 0;
		f.read(magic, 4).read(reinterpret_cast<char*>(&version), 4).read(type, 4).read(reinterpret_cast<char*>(&count), 4);
		f.read(reinterpret_cast<char*>(&nameOffset), 8);
		if (!f || std::memcmp(magic, "BTDX", 4) || std::memcmp(type, "GNRL", 4)) return a_err = "not a GNRL archive", false;
		if (version >= 2) f.ignore(8);
		if (version == 3) f.read(reinterpret_cast<char*>(&comp), 4);
		// the header's numbers come from a file any mod can ship: every size is checked against the file before it is
		// allocated (a damaged count would ask for gigabytes and end the game)
		constexpr std::uint64_t kMaxEntry = 64ull << 20;  // a strings file is a few MB
		if (std::uint64_t(count) * 36 > fileSize || nameOffset > fileSize) return a_err = "damaged archive", false;
		struct Ent
		{
			std::uint64_t offset;
			std::uint32_t packed, size;
		};
		std::vector<Ent> ents(count);
		for (auto& e : ents) {
			char raw[36];
			f.read(raw, 36);
			std::memcpy(&e.offset, raw + 16, 8);
			std::memcpy(&e.packed, raw + 24, 4);
			std::memcpy(&e.size, raw + 28, 4);
		}
		f.seekg(std::streamoff(nameOffset));
		const auto want = Lower(a_name);
		for (std::uint32_t i = 0; i < count && f; ++i) {
			std::uint16_t len = 0;
			f.read(reinterpret_cast<char*>(&len), 2);
			std::string name(len, '\0');
			f.read(name.data(), len);
			for (auto& c : name) {
				if (c == '\\') c = '/';
			}
			if (Lower(name) != want) continue;
			const auto&         e = ents[i];
			const std::uint64_t stored = e.packed ? e.packed : e.size;
			if (stored > kMaxEntry || e.size > kMaxEntry || e.offset > fileSize || stored > fileSize - e.offset) {
				return a_err = a_name + " is damaged in the archive", false;
			}
			std::vector<char> raw(stored);
			f.clear();
			f.seekg(std::streamoff(e.offset));
			f.read(raw.data(), std::streamsize(raw.size()));
			if (!f) return a_err = "cannot read " + a_name, false;
			if (!e.packed) {
				a_out = std::move(raw);
				return true;
			}
			if (comp == 3) return a_err = "LZ4 archives are not supported", false;
			a_out.resize(e.size);
			uLongf outLen = e.size;
			if (uncompress(reinterpret_cast<Bytef*>(a_out.data()), &outLen, reinterpret_cast<const Bytef*>(raw.data()), uLong(raw.size())) != Z_OK ||
				outLen != e.size) {
				return a_err = "cannot decompress " + a_name, false;
			}
			return true;
		}
		return a_err = a_name + " not found in the archive", false;
	}

	// strings/starfield_<lang>.ilstrings: loose in Data\Strings (next to the archive) first, then out of the archive
	bool ReadStrings(const fs::path& a_ba2, const std::string& a_lang, std::vector<char>& a_out, std::string& a_from, std::string& a_err)
	{
		const std::string name = "starfield_" + a_lang + ".ilstrings";
		std::ifstream     loose(a_ba2.parent_path() / "Strings" / name, std::ios::binary);
		if (loose) {
			a_out.assign(std::istreambuf_iterator<char>(loose), std::istreambuf_iterator<char>());
			a_from = "Data\\Strings";
			return true;
		}
		a_from = "archive";
		return ReadFromBa2(a_ba2, "strings/" + name, a_out, a_err);
	}

	std::string Key(const std::vector<std::string>& a_langs)
	{
		std::string key;
		for (const auto& l : a_langs) key += (key.empty() ? "" : ",") + l;
		return key;
	}

	// the first of a_langs whose strings file can be read and has any of a_ids; "" or why there is none
	std::string ReadText(const fs::path& a_ba2, const std::vector<std::string>& a_langs, const std::set<std::uint32_t>& a_ids,
		std::unordered_map<std::uint32_t, std::string>& a_text, std::string& a_from)
	{
		std::vector<char> data;
		std::string       err;
		for (const auto& lang : a_langs) {
			std::string from, e;
			data.clear();
			if (!ReadStrings(a_ba2, lang, data, from, e)) {
				Log("ssnn: starfield_%s.ilstrings: %s", lang.c_str(), e.c_str());
				err = e;
				continue;
			}
			std::uint32_t count = 0;
			if (data.size() >= 8) std::memcpy(&count, data.data(), 4);
			const std::size_t base = 8 + std::size_t(count) * 8;
			for (std::uint32_t i = 0; base <= data.size() && i < count; ++i) {
				std::uint32_t id = 0, off = 0;
				std::memcpy(&id, data.data() + 8 + std::size_t(i) * 8, 4);
				std::memcpy(&off, data.data() + 12 + std::size_t(i) * 8, 4);
				if (!a_ids.count(id) || base + off + 4 > data.size()) continue;
				std::uint32_t len = 0;
				std::memcpy(&len, data.data() + base + off, 4);
				if (base + off + 4 + len > data.size()) continue;
				std::string s(data.data() + base + off + 4, len);
				while (!s.empty() && s.back() == '\0') s.pop_back();
				a_text[id] = std::move(s);
			}
			a_from = "starfield_" + lang + ".ilstrings, " + from;
			if (!a_text.empty()) return {};
			err = "no text in starfield_" + lang + ".ilstrings";
		}
		return err;
	}

	void LoadText(fs::path a_ba2, std::vector<std::string> a_langs, std::set<std::uint32_t> a_ids)
	{
		std::string                                    err, from;
		std::unordered_map<std::uint32_t, std::string> text;
		// a worker thread: an exception leaving it (out of memory on a damaged file) would end the game
		try {
			err = ReadText(a_ba2, a_langs, a_ids, text, from);
			Log("ssnn: %zu of %zu lines read (%s)", text.size(), a_ids.size(), from.c_str());
		} catch (const std::exception& e) {
			text.clear();
			err = std::string("cannot read the news text: ") + e.what();
			Log("ssnn: %s", err.c_str());
		}
		{
			std::lock_guard lk(g_textLock);
			g_text = std::move(text);
			g_textLang = Key(a_langs);
			g_failed = err;
		}
		g_loading = false;
	}
}

namespace Ssnn
{
	void SetLog(void (*a_log)(const char*)) { g_log = a_log; }

	bool ReadArchive(const std::filesystem::path& a_ba2, const std::string& a_name, std::vector<char>& a_out, std::string& a_err)
	{
		return ReadFromBa2(a_ba2, a_name, a_out, a_err);
	}

	std::string ReadLines(const fs::path& a_ba2, const std::vector<std::string>& a_langs, const std::set<std::uint32_t>& a_ids,
		std::unordered_map<std::uint32_t, std::string>& a_text, std::string& a_from)
	{
		return ReadText(a_ba2, a_langs, a_ids, a_text, a_from);
	}

	bool LoadTable(const fs::path& a_tsv)
	{
		if (g_tableLoaded) return !g_stories.empty();
		g_tableLoaded = true;
		std::ifstream in(a_tsv, std::ios::binary);
		for (std::string line; std::getline(in, line);) {
			if (line.empty() || line[0] == '#') continue;
			const auto f = Split(line);
			if (f[0] == "S" && f.size() >= 5) {
				Story s;
				s.scene = Hex(f[1]);
				s.kind = f[2];
				s.edid = f[3];
				std::string part;
				for (char c : f[4] + ",") {
					if (c == ',') {
						if (!part.empty()) s.lines.push_back(Hex(part));
						part.clear();
					} else {
						part += c;
					}
				}
				g_stories.push_back(std::move(s));
			} else if (f[0] == "I" && f.size() >= 2) {
				g_intro.push_back(Hex(f[1]));
			} else if (f[0] == "R" && f.size() >= 3) {
				g_rules[std::atoi(f[1].c_str())].first = Hex(f[2]);
			} else if (f[0] == "C" && f.size() >= 5) {
				g_rules[std::atoi(f[1].c_str())].second.push_back({ Hex(f[2]), std::uint32_t(std::atoi(f[3].c_str())), f[4] == "1" });
			}
		}
		Log("ssnn: table with %zu stories, %zu rules, %zu station lines", g_stories.size(), g_rules.size(), g_intro.size());
		return !g_stories.empty();
	}

	const std::vector<Story>& Stories() { return g_stories; }

	const Story* Find(std::uint32_t a_scene)
	{
		for (const auto& s : g_stories) {
			if (s.scene == a_scene) return &s;
		}
		return nullptr;
	}

	std::size_t IntroCount() { return g_intro.size(); }

	std::vector<std::uint32_t> Unlocked(StageDoneFn a_stageDone)
	{
		std::set<std::uint32_t> on;
		for (const auto& [n, rule] : g_rules) {
			const auto& [scene, conds] = rule;
			if (conds.empty() || on.count(scene)) continue;
			const bool all = std::all_of(conds.begin(), conds.end(), [&](const Cond& c) { return a_stageDone(c.quest, c.stage) == c.done; });
			if (all) on.insert(scene);
		}
		return { on.begin(), on.end() };
	}

	void RequestText(const fs::path& a_ba2, const std::vector<std::string>& a_langs)
	{
		{
			std::lock_guard lk(g_textLock);
			if (g_textLang == Key(a_langs)) return;
		}
		if (g_loading.exchange(true)) return;
		std::set<std::uint32_t> ids(g_intro.begin(), g_intro.end());
		for (const auto& s : g_stories) ids.insert(s.lines.begin(), s.lines.end());
		std::thread(LoadText, a_ba2, a_langs, std::move(ids)).detach();
	}

	bool Ready(const std::vector<std::string>& a_langs)
	{
		std::lock_guard lk(g_textLock);
		return g_textLang == Key(a_langs) && !g_text.empty();
	}

	std::string Failed()
	{
		std::lock_guard lk(g_textLock);
		return g_failed;
	}

	std::string Line(std::uint32_t a_id)
	{
		char key[24];
		std::snprintf(key, sizeof(key), "@ssnn:%08X", static_cast<unsigned>(a_id));
		if (const auto* s = Lang::Find(key)) return *s;
		std::lock_guard lk(g_textLock);
		const auto      it = g_text.find(a_id);
		return it == g_text.end() ? std::string{} : it->second;
	}

	std::string Intro(std::size_t a_index) { return g_intro.empty() ? std::string{} : Line(g_intro[a_index % g_intro.size()]); }

	std::string Headline(const Story& a_story)
	{
		std::string first;
		for (const auto id : a_story.lines) {
			first = Line(id);
			if (!first.empty()) break;
		}
		// up to the end of the first sentence (". ", "! ", "? ", "。", "！", "？"), at most ~90 columns (a CJK character = 3, its bytes)
		std::size_t end = std::string::npos;
		for (const char* stop : { ". ", "! ", "? ", "。", "！", "？" }) {
			const auto at = first.find(stop);
			if (at != std::string::npos && at < end) end = at + (stop[0] & 0x80 ? std::strlen(stop) : 1);
		}
		std::string head = end == std::string::npos ? first : first.substr(0, end);
		// a two-byte character (Cyrillic, accented Latin) is as wide as an ASCII one: its lead byte does not count
		std::size_t width = 0, cut = 0;  // cut = the start of the character that passes column 87
		for (std::size_t i = 0; i < head.size(); ++i) {
			const auto b = static_cast<unsigned char>(head[i]);
			if (width <= 87 && (b & 0xC0) != 0x80) cut = i;
			if ((b & 0xE0) != 0xC0) ++width;
		}
		if (width > 90) head = head.substr(0, cut) + "…";
		return head;
	}
}
