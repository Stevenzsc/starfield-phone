// Voices and pictures from the game's archives, see gamefiles.h.
//
// BA2: "BTDX", u32 version, "GNRL" / "DX10", u32 count, u64 name table offset; version 2 adds 8 bytes, version 3 12 (the
// last u32 = compression, 3 = LZ4). GNRL entries: 36 bytes (u64 offset at + 16, u32 packed at + 24, u32 size at + 28).
// DX10 entries: 24 bytes (u8 chunks at + 13, u16 height at + 16, u16 width, u8 mips, u8 DXGI format), then per chunk 24
// bytes: u64 offset, u32 packed, u32 size, u16 first mip, u16 last mip, u32 align. Name table: u16 length + bytes.

#include "gamefiles.h"

#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

namespace
{
	namespace fs = std::filesystem;

	constexpr std::uint64_t kMaxNames = 256ull << 20;
	constexpr std::uint32_t kMaxFile = 32u << 20;

	template <class T>
	T Get(const char* a_p)
	{
		T v;
		std::memcpy(&v, a_p, sizeof(T));
		return v;
	}

	struct Archive
	{
		std::ifstream     file;
		std::uint64_t     size = 0;
		std::uint32_t     count = 0, compression = 0;
		std::uint64_t     tableAt = 0, namesAt = 0;
		std::vector<char> names;

		bool Open(const fs::path& a_path, const char* a_kind)
		{
			std::error_code ec;
			size = fs::file_size(a_path, ec);
			if (ec || size < 36) return false;
			file.open(a_path, std::ios::binary);
			char head[36];
			if (!file.read(head, 36) || std::memcmp(head, "BTDX", 4) || std::memcmp(head + 8, a_kind, 4)) return false;
			const auto version = Get<std::uint32_t>(head + 4);
			count = Get<std::uint32_t>(head + 12);
			namesAt = Get<std::uint64_t>(head + 16);
			tableAt = 24 + (version >= 2 ? 8 : 0) + (version == 3 ? 4 : 0);
			if (version == 3) compression = Get<std::uint32_t>(head + 32);
			if (namesAt < tableAt || namesAt > size || size - namesAt > kMaxNames || count > (size - tableAt) / 24) return false;
			names.resize(std::size_t(size - namesAt));
			return Read(namesAt, names.data(), names.size());
		}

		bool Read(std::uint64_t a_at, char* a_to, std::size_t a_n)
		{
			if (a_at > size || a_n > size - a_at) return false;
			file.clear();
			file.seekg(std::streamoff(a_at));
			return bool(file.read(a_to, std::streamsize(a_n)));
		}

		// a_each(index, name in lower case with forward slashes); false stops
		template <class F>
		void Names(F a_each) const
		{
			std::size_t at = 0;
			std::string name;
			for (std::uint32_t i = 0; i < count && at + 2 <= names.size(); ++i) {
				const std::size_t n = Get<std::uint16_t>(names.data() + at);
				at += 2;
				if (n > names.size() - at) return;
				name.assign(names.data() + at, n);
				at += n;
				for (auto& c : name) c = c == '\\' ? '/' : c >= 'A' && c <= 'Z' ? char(c + 32) : c;
				if (!a_each(i, name)) return;
			}
		}
	};

	// LZ4 block; false unless it fills a_out exactly
	bool Lz4(const std::vector<char>& a_in, std::vector<char>& a_out)
	{
		const auto*       in = reinterpret_cast<const std::uint8_t*>(a_in.data());
		const std::size_t n = a_in.size(), size = a_out.size();
		std::size_t       i = 0, o = 0;
		auto              more = [&](std::size_t& a_len) {
			for (std::uint8_t b = 255; b == 255;) {
				if (i >= n) return false;
				b = in[i++];
				a_len += b;
			}
			return true;
		};
		while (i < n) {
			const auto  token = in[i++];
			std::size_t len = token >> 4;
			if (len == 15 && !more(len)) return false;
			if (len > n - i || len > size - o) return false;
			std::memcpy(a_out.data() + o, in + i, len);
			i += len, o += len;
			if (i >= n) break;  // the last sequence has no match
			if (n - i < 2) return false;
			const std::size_t back = in[i] | in[i + 1] << 8;
			i += 2;
			len = token & 15;
			if (len == 15 && !more(len)) return false;
			len += 4;
			if (!back || back > o || len > size - o) return false;
			for (; len; --len, ++o) a_out[o] = a_out[o - back];
		}
		return o == size;
	}

	bool Unpack(const std::vector<char>& a_in, std::uint32_t a_size, std::uint32_t a_compression, std::vector<char>& a_out)
	{
		a_out.resize(a_size);
		if (a_compression == 3) return Lz4(a_in, a_out);
		uLongf n = a_size;
		return uncompress(reinterpret_cast<Bytef*>(a_out.data()), &n, reinterpret_cast<const Bytef*>(a_in.data()), uLong(a_in.size())) == Z_OK && n == a_size;
	}

	bool ReadPacked(Archive& a_ba2, std::uint64_t a_at, std::uint32_t a_packed, std::uint32_t a_size, std::vector<char>& a_out)
	{
		if (a_packed > kMaxFile || a_size > kMaxFile || !a_size) return false;
		std::vector<char> raw(a_packed ? a_packed : a_size);
		if (!a_ba2.Read(a_at, raw.data(), raw.size())) return false;
		if (!a_packed) {
			a_out = std::move(raw);
			return true;
		}
		return Unpack(raw, a_size, a_ba2.compression, a_out);
	}

	// BC1 to RGBA8; a_in holds every 4 x 4 block of the picture
	void Bc1(const std::uint8_t* a_in, int a_w, int a_h, std::vector<std::uint8_t>& a_out)
	{
		a_out.assign(std::size_t(a_w) * std::size_t(a_h) * 4, 255);
		for (int by = 0; by < a_h; by += 4) {
			for (int bx = 0; bx < a_w; bx += 4, a_in += 8) {
				const int c0 = a_in[0] | a_in[1] << 8, c1 = a_in[2] | a_in[3] << 8;
				int       col[4][3];
				for (int k = 0; k < 2; ++k) {
					const int c = k ? c1 : c0;
					col[k][0] = (c >> 11) * 255 / 31;
					col[k][1] = (c >> 5 & 63) * 255 / 63;
					col[k][2] = (c & 31) * 255 / 31;
				}
				for (int k = 0; k < 3; ++k) {
					col[2][k] = c0 > c1 ? (2 * col[0][k] + col[1][k]) / 3 : (col[0][k] + col[1][k]) / 2;
					col[3][k] = c0 > c1 ? (col[0][k] + 2 * col[1][k]) / 3 : 0;
				}
				for (int y = 0; y < 4 && by + y < a_h; ++y) {
					for (int x = 0; x < 4 && bx + x < a_w; ++x) {
						const auto& c = col[a_in[4 + y] >> (2 * x) & 3];
						auto*       p = &a_out[(std::size_t(by + y) * std::size_t(a_w) + std::size_t(bx + x)) * 4];
						for (int k = 0; k < 3; ++k) p[k] = std::uint8_t(c[k]);
					}
				}
			}
		}
	}
}

namespace GameFiles
{
	std::size_t Voices::Open(const fs::path& a_data, const std::string& a_type)
	{
		m_archives.clear();
		m_files.clear();
		m_loose = a_data / "Sound" / "Voice" / "Starfield.esm" / a_type;
		std::error_code ec;
		for (const auto& e : fs::directory_iterator(a_data, ec)) {
			const auto name = e.path().filename().wstring();
			if (name.rfind(L"Starfield - Voices", 0) == 0 && e.path().extension() == L".ba2") m_archives.push_back(e.path());
		}
		auto patch = [](const fs::path& a_p) { return a_p.filename().wstring().find(L"Patch") != std::wstring::npos; };
		std::sort(m_archives.begin(), m_archives.end(), [&](const fs::path& a, const fs::path& b) {
			return patch(a) != patch(b) ? patch(a) : a < b;
		});
		const std::string folder = "sound/voice/starfield.esm/" + a_type + "/";
		for (std::uint32_t k = 0; k < m_archives.size(); ++k) {
			Archive ba2;
			if (!ba2.Open(m_archives[k], "GNRL") || ba2.compression) continue;  // the game's own are stored or zlib
			if (ba2.count > (ba2.size - ba2.tableAt) / 36) continue;
			std::vector<char> table(std::size_t(ba2.count) * 36);
			if (table.empty() || !ba2.Read(ba2.tableAt, table.data(), table.size())) continue;
			ba2.Names([&](std::uint32_t a_i, const std::string& a_name) {
				if (a_name.size() != folder.size() + 12 || a_name.compare(0, folder.size(), folder) || a_name.compare(a_name.size() - 4, 4, ".wem")) return true;
				char*      end = nullptr;
				const auto text = a_name.substr(folder.size(), 8);
				const auto id = std::uint32_t(std::strtoul(text.c_str(), &end, 16));
				if (end != text.c_str() + 8) return true;
				const char* e = table.data() + std::size_t(a_i) * 36;
				Entry       f;
				f.archive = k;
				f.offset = Get<std::uint64_t>(e + 16);
				f.packed = Get<std::uint32_t>(e + 24);
				f.size = Get<std::uint32_t>(e + 28);
				m_files.try_emplace(id, f);  // the first archive wins: the patch
				return true;
			});
		}
		return m_files.size();
	}

	bool Voices::Read(std::uint32_t a_id, std::vector<char>& a_out) const
	{
		char name[16];
		std::snprintf(name, sizeof(name), "%08x.wem", static_cast<unsigned>(a_id));
		std::error_code ec;
		const auto      loose = m_loose / name;
		if (const auto n = fs::file_size(loose, ec); !ec && n > 0 && n <= kMaxFile) {
			std::ifstream in(loose, std::ios::binary);
			a_out.resize(std::size_t(n));
			if (in.read(a_out.data(), std::streamsize(n))) return true;
		}
		const auto it = m_files.find(a_id);
		if (it == m_files.end()) return false;
		Archive     ba2;  // only the file: its lists are not needed again
		const auto& f = it->second;
		ba2.size = fs::file_size(m_archives[f.archive], ec);
		if (ec) return false;
		ba2.file.open(m_archives[f.archive], std::ios::binary);
		return ba2.file && ReadPacked(ba2, f.offset, f.packed, f.size, a_out);
	}

	bool Texture(const fs::path& a_ba2, const std::string& a_name, int a_max, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h)
	{
		Archive ba2;
		if (!ba2.Open(a_ba2, "DX10")) return false;
		std::uint32_t index = ba2.count;
		ba2.Names([&](std::uint32_t a_i, const std::string& a_n) {
			if (a_n != a_name) return true;
			index = a_i;
			return false;
		});
		if (index >= ba2.count) return false;
		std::vector<char> table(std::size_t(ba2.namesAt - ba2.tableAt));  // entries of different length: walk to ours
		if (table.size() > (512u << 20)) return false;
		// the texture data lies between the table and the names: read only as much as the entries can take
		table.resize(std::min<std::size_t>(table.size(), std::size_t(ba2.count) * (24 + 24 * 16)));
		if (!ba2.Read(ba2.tableAt, table.data(), table.size())) return false;
		std::size_t at = 0;
		for (std::uint32_t i = 0; i < index; ++i) {
			if (at + 24 > table.size()) return false;
			at += 24 + 24 * std::size_t(std::uint8_t(table[at + 13]));
		}
		if (at + 24 > table.size()) return false;
		const char* e = table.data() + at;
		const int   chunks = std::uint8_t(e[13]), mips = std::uint8_t(e[20]), format = std::uint8_t(e[21]);
		const int   h = Get<std::uint16_t>(e + 16), w = Get<std::uint16_t>(e + 18);
		if (format < 70 || format > 72 || !w || !h || at + 24 + 24 * std::size_t(chunks) > table.size()) return false;
		int mip = 0;
		while (mip + 1 < mips && std::max(w, h) >> mip > a_max) ++mip;
		auto blocks = [&](int a_mip) { return std::size_t((std::max(1, w >> a_mip) + 3) / 4) * std::size_t((std::max(1, h >> a_mip) + 3) / 4) * 8; };
		for (int k = 0; k < chunks; ++k) {
			const char* c = e + 24 + 24 * k;
			const int   from = Get<std::uint16_t>(c + 16), to = Get<std::uint16_t>(c + 18);
			if (mip < from || mip > to) continue;
			std::vector<char> data;
			if (!ReadPacked(ba2, Get<std::uint64_t>(c), Get<std::uint32_t>(c + 8), Get<std::uint32_t>(c + 12), data)) return false;
			std::size_t skip = 0;
			for (int m = from; m < mip; ++m) skip += blocks(m);
			if (skip + blocks(mip) > data.size()) return false;
			a_w = std::max(1, w >> mip), a_h = std::max(1, h >> mip);
			Bc1(reinterpret_cast<const std::uint8_t*>(data.data()) + skip, a_w, a_h, a_rgba);
			return true;
		}
		return false;
	}

	bool Portrait(const std::string& a_who, int a_max, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h)
	{
		try {
			return Texture(fs::path("Data") / "Starfield - Textures10.ba2", "textures/setdressing/memorialeasel/companions/" + a_who + "_color.dds",
				a_max, a_rgba, a_w, a_h);
		} catch (const std::exception&) {  // out of memory on a damaged archive
			return false;
		}
	}
}
