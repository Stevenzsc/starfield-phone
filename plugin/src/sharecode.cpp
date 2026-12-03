// Coordinate share codes: format in sharecode.h.

#include "sharecode.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace
{
	constexpr char        kAlphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
	constexpr std::size_t kMasterSymbols = 14, kPluginSymbols = 18;
	constexpr int         kLatBits = 18, kLonBits = 19, kCheckBits = 10;
	constexpr std::uint32_t kLatSteps = 180000, kLonSteps = 360000;

	int SymbolValue(char a_c)
	{
		if (a_c >= 'a' && a_c <= 'z') a_c = char(a_c - 'a' + 'A');
		const char* p = a_c ? std::strchr(kAlphabet, a_c) : nullptr;
		return p ? int(p - kAlphabet) : -1;
	}

	class Bits
	{
	public:
		void Put(std::uint32_t a_value, int a_count)
		{
			for (int i = a_count - 1; i >= 0; --i) m_bits.push_back(std::uint8_t((a_value >> i) & 1));
		}
		std::uint32_t Get(int a_count)
		{
			std::uint32_t v = 0;
			for (int i = 0; i < a_count; ++i) v = (v << 1) | (m_pos < m_bits.size() ? m_bits[m_pos++] : 0u);
			return v;
		}
		std::size_t Size() const { return m_bits.size(); }
		// FNV-1a over the first a_count bits (8 to a byte) and the count, folded to kCheckBits
		std::uint32_t Check(std::size_t a_count) const
		{
			std::uint32_t h = 2166136261u;
			auto          mix = [&](std::uint8_t b) { h = (h ^ b) * 16777619u; };
			for (std::size_t i = 0; i < a_count; i += 8) {
				std::uint8_t b = 0;
				for (std::size_t k = 0; k < 8; ++k) b = std::uint8_t((b << 1) | (i + k < a_count ? m_bits[i + k] : 0));
				mix(b);
			}
			mix(std::uint8_t(a_count));
			return (h ^ (h >> 10) ^ (h >> 20) ^ (h >> 30)) & ((1u << kCheckBits) - 1);
		}

		std::vector<std::uint8_t> m_bits;
		std::size_t               m_pos = 0;
	};

	bool Quantize(double a_lat, double a_lon, std::uint32_t& a_latQ, std::uint32_t& a_lonQ)
	{
		if (!std::isfinite(a_lat) || !std::isfinite(a_lon) || std::fabs(a_lat) > 90.0) return false;
		double lon = std::fmod(a_lon + 180.0, 360.0);
		if (lon < 0) lon += 360.0;
		a_latQ = std::uint32_t(std::lround((a_lat + 90.0) * 1000.0));
		a_lonQ = std::uint32_t(std::lround(lon * 1000.0)) % kLonSteps;
		if (a_latQ > kLatSteps) a_latQ = kLatSteps;
		return true;
	}
}

namespace ShareCode
{
	std::uint16_t PluginHash(std::string_view a_fileName)
	{
		std::uint32_t h = 2166136261u;
		for (char c : a_fileName) {
			if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
			h = (h ^ std::uint8_t(c)) * 16777619u;
		}
		return std::uint16_t(h ^ (h >> 16));
	}

	std::string Normalize(std::string_view a_code)
	{
		std::string s;
		for (char c : a_code) {
			if (c == '-' || c == ' ' || c == '\t' || c == '_') continue;
			s.push_back(c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c);
		}
		return s;
	}

	std::string Group(std::string_view a_symbols)
	{
		std::string s;
		std::size_t i = 0, group = 5, n = 0;
		for (char c : a_symbols) {
			if (n == group) {
				s.push_back('-');
				n = 0;
				if (++i >= 2) group = 4;  // 5, 5, then 4s
			}
			s.push_back(c);
			++n;
		}
		return s;
	}

	std::string Encode(const Place& a_place)
	{
		std::uint32_t latQ = 0, lonQ = 0;
		if (!Quantize(a_place.lat, a_place.lon, latQ, lonQ)) return {};
		Bits b;
		if (a_place.master) {
			if (a_place.planet >= kMasterIdLimit) return {};
			b.Put(0, 1);
			b.Put(a_place.planet, 22);
		} else {
			if (a_place.planet >= kLocalIdLimit) return {};
			b.Put(1, 1);
			b.Put(a_place.plugin, 16);
			b.Put(a_place.planet, 24);
		}
		b.Put(latQ, kLatBits);
		b.Put(lonQ, kLonBits);
		b.Put(b.Check(b.Size()), kCheckBits);
		while (b.Size() % 5) b.Put(0, 1);
		std::string s;
		while (b.m_pos < b.Size()) s.push_back(kAlphabet[b.Get(5)]);
		return Group(s);
	}

	Error Decode(std::string_view a_code, Place& a_out)
	{
		const auto s = Normalize(a_code);
		if (s.size() != kMasterSymbols && s.size() != kPluginSymbols) return Error::kLength;
		Bits b;
		for (char c : s) {
			const int v = SymbolValue(c);
			if (v < 0) return Error::kSymbol;
			b.Put(std::uint32_t(v), 5);
		}
		Place p;
		p.master = b.Get(1) == 0;
		if (p.master != (s.size() == kMasterSymbols)) return Error::kLength;
		if (p.master) {
			p.planet = b.Get(22);
		} else {
			p.plugin = std::uint16_t(b.Get(16));
			p.planet = b.Get(24);
		}
		const std::uint32_t latQ = b.Get(kLatBits), lonQ = b.Get(kLonBits);
		const std::size_t   payload = b.m_pos;
		const std::uint32_t check = b.Get(kCheckBits);
		if (check != b.Check(payload)) return Error::kCheck;
		if (b.Get(int(b.Size() - b.m_pos)) != 0) return Error::kCheck;  // the padding must be zero
		if (latQ > kLatSteps || lonQ >= kLonSteps) return Error::kRange;
		p.lat = latQ / 1000.0 - 90.0;
		p.lon = lonQ / 1000.0 - 180.0;
		a_out = p;
		return Error::kNone;
	}
}
