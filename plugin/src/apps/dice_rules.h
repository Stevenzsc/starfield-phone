#pragma once

#include <array>
#include <cstdint>

// Sic Bo rules of the dice app (星河骰宝), shared by the app (apps/dice.cpp) and the game side (main.cpp), which works
// the payout out again from the bets and the dice before it moves any credits. The table and the odds follow the
// user's own game (i-need-watermelon, DiceLogic): payouts are "N to 1", a winning bet returns its stake plus N times it.
//   Small 4-10 / Big 11-17   1:1, any triple loses both
//   Any triple               30:1
//   Single 1..6              1:1, 2:1 or 3:1 for one, two or three dice showing it
//   Total 4..17              kSumPay
// This file does not use CommonLibSF.
namespace DiceRules
{
	enum Zone : int
	{
		kSmall,
		kTriple,
		kBig,
		kSingle1,  // .. kSingle1 + 5
		kSum4 = kSingle1 + 6,  // .. kSum4 + 13 (total 17)
		kZoneCount = kSum4 + 14
	};

	inline constexpr int kChips[] = { 10, 50, 100, 500, 1000 };  // red, blue, yellow, green, white
	inline constexpr int kRoundCap = 5000;                       // most credits on the felt in one round
	inline constexpr int kTriplePay = 30;
	inline constexpr int kSumPay[14] = { 60, 20, 18, 12, 8, 6, 6, 6, 6, 8, 12, 18, 20, 60 };  // totals 4..17
	inline constexpr int kMaxReturn = 61;  // the most one credit on the felt can bring back (a total of 4 or 17)

	using Dice = std::array<int, 3>;
	using Bets = std::array<int, kZoneCount>;

	constexpr bool IsTriple(const Dice& d) { return d[0] == d[1] && d[1] == d[2]; }
	constexpr int  Sum(const Dice& d) { return d[0] + d[1] + d[2]; }

	// what a_stake on a_zone brings back (stake + winnings), 0 when lost
	constexpr long long Returns(int a_zone, long long a_stake, const Dice& d)
	{
		if (a_stake <= 0) return 0;
		const int s = Sum(d);
		if (a_zone == kSmall || a_zone == kBig) {
			if (IsTriple(d) || (a_zone == kBig) != (s >= 11)) return 0;
			return a_stake * 2;
		}
		if (a_zone == kTriple) return IsTriple(d) ? a_stake * (kTriplePay + 1) : 0;
		if (a_zone >= kSingle1 && a_zone < kSingle1 + 6) {
			const int n = a_zone - kSingle1 + 1;
			const int hits = (d[0] == n) + (d[1] == n) + (d[2] == n);
			return hits ? a_stake * (hits + 1) : 0;
		}
		if (a_zone >= kSum4 && a_zone < kZoneCount) {
			const int t = a_zone - kSum4 + 4;
			return t == s ? a_stake * (kSumPay[t - 4] + 1) : 0;
		}
		return 0;
	}

	constexpr long long Stake(const Bets& a_bets)
	{
		long long t = 0;
		for (const int b : a_bets) t += b > 0 ? b : 0;
		return t;
	}

	constexpr long long Back(const Bets& a_bets, const Dice& d)
	{
		long long t = 0;
		for (int z = 0; z < kZoneCount; ++z) t += Returns(z, a_bets[std::size_t(z)], d);
		return t;
	}

	constexpr bool Valid(const Dice& d) { return d[0] >= 1 && d[0] <= 6 && d[1] >= 1 && d[1] <= 6 && d[2] >= 1 && d[2] <= 6; }
}
