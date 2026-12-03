// ShareCodeTest: the Star Map coordinate share codes (src/sharecode.cpp). Run by CI.
//   ShareCodeTest.exe     exit code 0 = all checks passed

#include "sharecode.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <string>

namespace
{
	int g_failed = 0;

	void Check(bool a_ok, const char* a_what)
	{
		std::printf("%s  %s\n", a_ok ? "ok  " : "FAIL", a_what);
		if (!a_ok) ++g_failed;
	}

	bool Same(const ShareCode::Place& a, const ShareCode::Place& b)
	{
		return a.master == b.master && a.planet == b.planet && (a.master || a.plugin == b.plugin) &&
		       std::fabs(a.lat - b.lat) <= 0.00051 &&
		       std::fabs(std::remainder(a.lon - b.lon, 360.0)) <= 0.00051;
	}

	constexpr char kAlphabet[] = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
}

int main()
{
	using namespace ShareCode;

	// fixed vectors: the format must not change (codes posted by players stay valid); computed by an independent port
	Check(Encode({ true, 0, 0x3F5A1, 12.345, -67.89 }) == "2ZPN7-KZ6MF-HG5H", "Jemison vector");
	Check(Encode({ true, 0, 0x3F5A1, -90.0, 179.9996 }) == "2ZPN6-22222-22QJ", "south pole, longitude wraps to -180");
	Check(PluginHash("ShatteredSpace.esm") == 0xC640, "plugin hash");
	Check(PluginHash("SHATTEREDSPACE.ESM") == 0xC640, "plugin hash ignores case");
	Check(Encode({ false, 0xC640, 0x2BA29, 45.5, 100.25 }) == "WEJ24-RANSA-NT48-RCE2", "plugin planet vector");

	Place p;
	Check(Decode("2ZPN7-KZ6MF-HG5H", p) == Error::kNone && p.master && p.planet == 0x3F5A1 && std::fabs(p.lat - 12.345) < 1e-9 &&
	          std::fabs(p.lon + 67.89) < 1e-9,
		"decode vector");
	Check(Decode("2zpn7kz6mfhg5h", p) == Error::kNone && p.planet == 0x3F5A1, "lower case, no dashes");
	Check(Decode(" 2ZPN7 KZ6MF HG5H ", p) == Error::kNone, "spaces");
	Check(Decode("WEJ24-RANSA-NT48-RCE2", p) == Error::kNone && !p.master && p.plugin == 0xC640 && p.planet == 0x2BA29, "decode plugin vector");

	Check(Decode("", p) == Error::kLength, "empty");
	Check(Decode("2ZPN7-KZ6MF-HG5", p) == Error::kLength, "one symbol short");
	Check(Decode("2ZPN7-KZ6MF-HG5HH", p) == Error::kLength, "one symbol long");
	Check(Decode("2ZPN7-KZ6MF-HG0H", p) == Error::kSymbol, "0 is not a symbol");
	Check(Decode("2ZPN7-KZ6MF-HGOH", p) == Error::kSymbol, "O is not a symbol");
	Check(Decode("2ZPN7-KZ6MF-HG1H", p) == Error::kSymbol, "1 is not a symbol");
	Check(Decode("2ZPN7-KZ6MF-HGIH", p) == Error::kSymbol, "I is not a symbol");
	Check(Decode("2ZPN7-KZ6MF-HG5J", p) != Error::kNone, "last symbol changed");
	// a kind-1 code cut to 14 symbols and a kind-0 code padded to 18 are refused by length / kind
	Check(Decode("WEJ24-RANSA-NT48", p) != Error::kNone, "plugin code cut short");

	Check(Encode({ true, 0, kMasterIdLimit, 0, 0 }).empty(), "master ID too big");
	Check(Encode({ false, 1, kLocalIdLimit, 0, 0 }).empty(), "local ID too big");
	Check(Encode({ true, 0, 1, 91.0, 0 }).empty(), "latitude over 90");
	Check(Encode({ true, 0, 1, NAN, 0 }).empty(), "NaN");

	// round trips, and every single-symbol change and adjacent swap of the codes
	std::mt19937                           rng(12345);
	std::uniform_real_distribution<double> lat(-90.0, 90.0), lon(-180.0, 180.0);
	int                                    trips = 0, tripsOk = 0, typos = 0, typosCaught = 0, swaps = 0, swapsCaught = 0;
	for (int i = 0; i < 2000; ++i) {
		Place in;
		in.master = i % 3 != 0;
		in.planet = std::uint32_t(rng()) % (in.master ? kMasterIdLimit : kLocalIdLimit);
		in.plugin = in.master ? 0 : std::uint16_t(rng());
		in.lat = lat(rng);
		in.lon = lon(rng);
		const auto code = Encode(in);
		++trips;
		Place out;
		if (Decode(code, out) == Error::kNone && Same(in, out) && Encode(out) == code) ++tripsOk;
		if (i % 10) continue;
		const auto s = Normalize(code);
		for (std::size_t k = 0; k < s.size(); ++k) {
			for (const char* a = kAlphabet; *a; ++a) {
				if (*a == s[k]) continue;
				auto t = s;
				t[k] = *a;
				++typos;
				if (Decode(t, out) != Error::kNone) ++typosCaught;
			}
			if (k + 1 < s.size() && s[k] != s[k + 1]) {
				auto t = s;
				std::swap(t[k], t[k + 1]);
				++swaps;
				if (Decode(t, out) != Error::kNone) ++swapsCaught;
			}
		}
	}
	std::printf("round trips %d / %d, typos caught %d / %d, swaps caught %d / %d\n", tripsOk, trips, typosCaught, typos, swapsCaught, swaps);
	Check(tripsOk == trips, "round trips");
	Check(typosCaught >= typos * 99 / 100, "single typos caught (>= 99%)");
	Check(swapsCaught >= swaps * 99 / 100, "adjacent swaps caught (>= 99%)");

	std::printf(g_failed ? "%d FAILED\n" : "all passed\n", g_failed);
	return g_failed ? 1 : 0;
}
