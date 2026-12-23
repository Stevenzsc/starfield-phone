// Wwise Vorbis (.wem) to PCM, see wem.h. The packet layout was worked out from the game's voice files (fmt chunk of 66
// bytes, 2-byte packet headers, one shortened setup packet) and follows the public description in ww2ogg.
//
// fmt chunk + 0x18: u32 samples, then + 0x10 u32 setup packet offset, + 0x14 u32 first audio packet offset (both in the
// data chunk), + 0x28 u8 and + 0x29 u8 the two block sizes (log2). A packet is a u16 size and its bytes. Audio packets
// lack the packet type bit and, for long blocks, the two window bits (taken from the neighbours).

#include "wem.h"

#define STB_VORBIS_HEADER_ONLY
#if __has_include(<stb_vorbis.c>)
#	include <stb_vorbis.c>
#else
#	include <stb/stb_vorbis.c>
#endif

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace
{
	std::mutex                 g_lock;  // guards the codebooks; they are set once
	std::vector<std::uint8_t>  g_books;
	std::vector<std::uint32_t> g_starts;

	using Bytes = std::vector<std::uint8_t>;

	std::uint32_t U16(const std::uint8_t* a_p) { return a_p[0] | a_p[1] << 8; }
	std::uint32_t U32(const std::uint8_t* a_p) { return U16(a_p) | U16(a_p + 2) << 16; }

	// bits, lowest first; past the end: zeros and bad = true
	struct Reader
	{
		const std::uint8_t* p;
		std::size_t         size;  // bytes
		std::size_t         at = 0;  // bit
		bool                bad = false;

		std::uint32_t operator()(int a_bits)
		{
			std::uint32_t v = 0;
			for (int i = 0; i < a_bits; ++i, ++at) {
				if (at / 8 >= size) {
					bad = true;
					return 0;
				}
				v |= std::uint32_t(p[at / 8] >> (at % 8) & 1) << i;
			}
			return v;
		}
	};

	struct Writer
	{
		Bytes       out;
		std::size_t at = 0;

		void operator()(std::uint32_t a_v, int a_bits)
		{
			for (int i = 0; i < a_bits; ++i, ++at) {
				if (at % 8 == 0) out.push_back(0);
				if (a_v >> i & 1) out.back() |= std::uint8_t(1u << (at % 8));
			}
		}
		void Text(const char* a_s)
		{
			for (; *a_s; ++a_s) (*this)(std::uint8_t(*a_s), 8);
		}
	};

	int Log2(std::uint32_t a_v)
	{
		int n = 0;
		for (; a_v; a_v >>= 1) ++n;
		return n;
	}

	// how many values a lattice codebook lists: the largest r with r ^ dimensions <= entries
	std::uint32_t LatticeValues(std::uint32_t a_entries, std::uint32_t a_dims)
	{
		auto fits = [&](std::uint64_t r) {
			std::uint64_t v = 1;
			for (std::uint32_t i = 0; i < a_dims; ++i) {
				v *= r;
				if (v > a_entries) return false;
			}
			return true;
		};
		std::uint32_t r = 0;
		if (!a_dims) return 0;
		while (r < a_entries && fits(std::uint64_t(r) + 1)) ++r;
		return r;
	}

	bool PackedBook(std::uint32_t a_id, Writer& w)
	{
		if (a_id + 1 >= g_starts.size()) return false;
		Reader r{ g_books.data() + g_starts[a_id], g_starts[a_id + 1] - g_starts[a_id] };
		auto   copy = [&](int a_bits) {
			const auto v = r(a_bits);
			w(v, a_bits);
			return v;
		};
		const auto dims = r(4), entries = r(14);
		w(0x564342, 24);
		w(dims, 16);
		w(entries, 24);
		if (copy(1)) {  // ordered
			copy(5);
			for (std::uint32_t cur = 0; cur < entries && !r.bad;) cur += copy(Log2(entries - cur));
		} else {
			const int  bits = int(r(3));
			const bool sparse = copy(1) != 0;
			if (bits < 1 || bits > 5) return false;
			for (std::uint32_t i = 0; i < entries && !r.bad; ++i) {
				if (!sparse || copy(1)) w(r(bits), 5);
			}
		}
		const auto lookup = r(1);
		w(lookup, 4);
		if (lookup) {
			copy(32);
			copy(32);
			const int bits = int(copy(4)) + 1;
			copy(1);
			for (std::uint32_t i = 0, n = LatticeValues(entries, dims); i < n && !r.bad; ++i) copy(bits);
		}
		return !r.bad;
	}

	// the setup packet; a_long = per mode: long blocks
	bool Setup(const std::uint8_t* a_p, std::size_t a_size, int a_channels, Writer& w, std::vector<bool>& a_long)
	{
		Reader r{ a_p, a_size };
		auto   copy = [&](int a_bits) {
			const auto v = r(a_bits);
			w(v, a_bits);
			return v;
		};
		w(5, 8);
		w.Text("vorbis");
		for (auto n = copy(8) + 1; n; --n) {
			if (!PackedBook(r(10), w) || r.bad) return false;
		}
		w(0, 6);   // one time domain placeholder
		w(0, 16);
		for (auto n = copy(6) + 1; n && !r.bad; --n) {  // floors, type 1
			w(1, 16);
			std::uint32_t parts[32]{}, dims[16]{}, classes = 0;
			const auto    count = copy(5);
			for (std::uint32_t i = 0; i < count; ++i) {
				parts[i] = copy(4);
				classes = std::max(classes, parts[i] + 1);
			}
			for (std::uint32_t i = 0; i < classes; ++i) {
				dims[i] = copy(3) + 1;
				const auto sub = copy(2);
				if (sub) copy(8);
				for (std::uint32_t k = 0; k < (1u << sub); ++k) copy(8);
			}
			copy(2);
			const int range = int(copy(4));
			for (std::uint32_t i = 0; i < count; ++i) {
				for (std::uint32_t k = 0; k < dims[parts[i]]; ++k) copy(range);
			}
		}
		for (auto n = copy(6) + 1; n && !r.bad; --n) {  // residues
			w(r(2), 16);
			copy(24);
			copy(24);
			copy(24);
			const auto classes = copy(6) + 1;
			copy(8);
			std::uint32_t cascade[64]{};
			for (std::uint32_t i = 0; i < classes; ++i) {
				const auto low = copy(3);
				cascade[i] = (copy(1) ? copy(5) : 0) * 8 + low;
			}
			for (std::uint32_t i = 0; i < classes; ++i) {
				for (int k = 0; k < 8; ++k) {
					if (cascade[i] >> k & 1) copy(8);
				}
			}
		}
		for (auto n = copy(6) + 1; n && !r.bad; --n) {  // mappings
			w(0, 16);
			const auto submaps = copy(1) ? copy(4) + 1 : 1;
			if (copy(1)) {
				const int bits = Log2(std::uint32_t(a_channels - 1));
				for (auto k = copy(8) + 1; k; --k) {
					copy(bits);
					copy(bits);
				}
			}
			if (copy(2)) return false;  // reserved
			if (submaps > 1) {
				for (int k = 0; k < a_channels; ++k) copy(4);
			}
			for (std::uint32_t k = 0; k < submaps * 3; ++k) copy(8);
		}
		for (auto n = copy(6) + 1; n && !r.bad; --n) {  // modes
			a_long.push_back(copy(1) != 0);
			w(0, 32);
			copy(8);
		}
		w(1, 1);
		return !r.bad;
	}

	// one packet as Ogg pages (no checksum: stb_vorbis does not look at it when it has the whole file)
	void Page(Bytes& a_out, const Bytes& a_packet, std::uint64_t a_granule, std::uint32_t& a_seq, bool a_last)
	{
		std::size_t segments = a_packet.size() / 255 + 1, done = 0;
		const bool  begin = a_seq == 0;
		for (bool first = true; segments; first = false) {
			const std::size_t n = std::min<std::size_t>(segments, 255);
			segments -= n;
			const bool          end = segments == 0;
			const std::size_t   bytes = end ? a_packet.size() - done : n * 255;
			const std::uint64_t granule = end ? a_granule : ~0ull;
			std::uint8_t        head[27] = { 'O', 'g', 'g', 'S', 0, std::uint8_t((first ? 0 : 1) | (begin && first ? 2 : 0) | (a_last && end ? 4 : 0)) };
			std::memcpy(head + 6, &granule, 8);
			head[14] = 1;  // stream number
			std::memcpy(head + 18, &a_seq, 4);
			head[26] = std::uint8_t(n);
			++a_seq;
			a_out.insert(a_out.end(), head, head + 27);
			for (std::size_t i = 0; i < n; ++i) a_out.push_back(end && i + 1 == n ? std::uint8_t(bytes - (n - 1) * 255) : std::uint8_t(255));
			a_out.insert(a_out.end(), a_packet.begin() + std::ptrdiff_t(done), a_packet.begin() + std::ptrdiff_t(done + bytes));
			done += bytes;
		}
	}
}

namespace Wem
{
	bool SetCodebooks(std::vector<std::uint8_t> a_data, std::vector<std::uint32_t> a_starts)
	{
		if (a_starts.size() != kCodebooks + 1 || a_starts.back() > a_data.size() || !std::is_sorted(a_starts.begin(), a_starts.end())) return false;
		std::lock_guard lk(g_lock);
		g_books = std::move(a_data);
		g_starts = std::move(a_starts);
		return true;
	}

	bool HasCodebooks()
	{
		std::lock_guard lk(g_lock);
		return !g_starts.empty();
	}

	bool Decode(const std::vector<char>& a_wem, Pcm& a_out, const char** a_err)
	{
		auto fail = [&](const char* a_why) {
			if (a_err) *a_err = a_why;
			return false;
		};
		const auto*       b = reinterpret_cast<const std::uint8_t*>(a_wem.data());
		const std::size_t size = a_wem.size();
		std::size_t       fmt = 0, fmtSize = 0, data = 0, dataSize = 0;
		if (size < 12 || size > (16u << 20) || std::memcmp(b, "RIFF", 4)) return fail("not a wem file");
		for (std::size_t o = 12; o + 8 <= size;) {
			const std::size_t n = U32(b + o + 4);
			if (n > size - o - 8) break;
			if (!std::memcmp(b + o, "fmt ", 4)) fmt = o + 8, fmtSize = n;
			if (!std::memcmp(b + o, "data", 4)) data = o + 8, dataSize = n;
			o += 8 + n + (n & 1);
		}
		if (!fmt || !data || fmtSize < 0x42 || U16(b + fmt) != 0xFFFF) return fail("not Wwise Vorbis");
		const int  channels = int(U16(b + fmt + 2));
		const auto rate = U32(b + fmt + 4);
		const auto samples = U32(b + fmt + 0x18);
		const auto setup = U32(b + fmt + 0x28), audio = U32(b + fmt + 0x2C);
		const int  small = b[fmt + 0x40], large = b[fmt + 0x41];
		if (channels < 1 || channels > 2 || rate < 8000 || rate > 96000) return fail("unusual sound format");
		if (small < 6 || large > 13 || small > large) return fail("bad block sizes");
		if (samples > rate * 600) return fail("too long");
		if (dataSize < 2 || setup > dataSize - 2 || audio > dataSize) return fail("damaged file");
		const auto setupSize = U16(b + data + setup);
		if (setupSize > dataSize - setup - 2) return fail("damaged file");

		Bytes         ogg;
		std::uint32_t seq = 0;
		{
			Writer w;
			w(1, 8);
			w.Text("vorbis");
			w(0, 32);
			w(std::uint32_t(channels), 8);
			w(rate, 32);
			w(0, 32);
			w(0, 32);
			w(0, 32);
			w(std::uint32_t(small), 4);
			w(std::uint32_t(large), 4);
			w(1, 1);
			Page(ogg, w.out, 0, seq, false);
		}
		{
			Writer w;
			w(3, 8);
			w.Text("vorbis");
			w(0, 32);
			w(0, 32);
			w(1, 1);
			Page(ogg, w.out, 0, seq, false);
		}
		std::vector<bool> longs;
		{
			std::lock_guard lk(g_lock);
			Writer          w;
			if (g_starts.empty()) return fail("no codebooks");
			if (!Setup(b + data + setup + 2, setupSize, channels, w, longs)) return fail("damaged setup packet");
			Page(ogg, w.out, 0, seq, false);
		}
		const int           modeBits = Log2(std::uint32_t(longs.size() - 1));
		const auto          mask = (1u << modeBits) - 1;
		const std::uint8_t* end = b + data + dataSize;
		const std::uint8_t* p = b + data + audio;
		bool                prev = false;
		int                 lastBlock = 0;
		std::uint64_t       granule = 0;
		while (end - p >= 3) {
			const std::size_t n = U16(p);
			p += 2;
			if (!n || n > std::size_t(end - p)) break;
			const std::uint8_t* next = p + n;
			const auto          mode = p[0] & mask;
			if (mode >= longs.size()) return fail("damaged packet");
			Writer w;
			w.out.reserve(n + 2);
			w(0, 1);
			w(mode, modeBits);
			if (longs[mode]) {
				bool nextLong = false;
				if (end - next >= 3 && U16(next)) {
					const auto m = next[2] & mask;
					nextLong = m < longs.size() && longs[m];
				}
				w(prev, 1);
				w(nextLong, 1);
			}
			w(std::uint32_t(p[0]) >> modeBits, 8 - modeBits);
			for (std::size_t i = 1; i < n; ++i) w(p[i], 8);
			prev = longs[mode];
			const int block = 1 << (prev ? large : small);
			if (lastBlock) granule += std::uint64_t(lastBlock / 4 + block / 4);
			lastBlock = block;
			p = next;
			const bool last = !(end - p >= 3 && U16(p) && U16(p) <= std::size_t(end - p - 2));
			Page(ogg, w.out, std::min<std::uint64_t>(granule, samples), seq, last);
		}
		if (!lastBlock) return fail("no sound");

		short*    pcm = nullptr;
		int       ch = 0, hz = 0;
		const int got = stb_vorbis_decode_memory(ogg.data(), int(ogg.size()), &ch, &hz, &pcm);
		if (got <= 0 || !pcm || ch != channels) {
			std::free(pcm);
			return fail("cannot decode");
		}
		a_out.rate = int(rate);
		a_out.channels = ch;
		a_out.samples.assign(pcm, pcm + std::size_t(std::min<std::uint32_t>(std::uint32_t(got), samples)) * std::size_t(ch));
		std::free(pcm);
		return true;
	}

	bool DecodeOgg(const std::vector<char>& a_ogg, Pcm& a_out)
	{
		if (a_ogg.empty()) return false;
		short*    pcm = nullptr;
		int       ch = 0, hz = 0;
		const int got = stb_vorbis_decode_memory(reinterpret_cast<const std::uint8_t*>(a_ogg.data()), int(a_ogg.size()), &ch, &hz, &pcm);
		const bool ok = got > 0 && pcm && ch > 0 && hz > 0;
		if (ok) {
			a_out.rate = hz;
			a_out.channels = ch;
			a_out.samples.assign(pcm, pcm + std::size_t(got) * std::size_t(ch));
		}
		std::free(pcm);
		return ok;
	}
}

// the decoder itself (public domain), last: it defines short macros
#undef STB_VORBIS_HEADER_ONLY
#pragma warning(push, 0)
#pragma warning(disable : 4244 4245 4456 4457 4701)
#if __has_include(<stb_vorbis.c>)
#	include <stb_vorbis.c>
#else
#	include <stb/stb_vorbis.c>
#endif
#pragma warning(pop)
