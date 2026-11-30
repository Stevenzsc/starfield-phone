// Dice app (星河骰宝): the Sic Bo table of the user's own game (i-need-watermelon, 瓜籽骰宝), as pixel art on the phone.
// Chips go on the felt (Big / Small, Any Triple, single numbers, totals 4-17), the dealer switches on the electric
// shaker: the plate buzzes and three dice hop about under the glass dome, faces turning live, settle, the dome lifts
// and the table pays out. The dealer (the user's art, 8 expressions: tools/make_dice_dealer.py -> apps/dice_dealer.h)
// stands behind the table and reacts with a face and a line. Rules: apps/dice_rules.h.
//
// Hidden until the player follows the casino link in a SolNet forum thread (Apps::OpenHidden("dice")); Settings keep
// it installed (ini casino=1).
//
// Credits never change here: the game side reads them ("dice:credits" feed -> Apps::DiceSetCredits) and settles a
// round once, at the reveal ("dice:bet:<d1><d2><d3>:<zone>=<credits>,..." -> payout worked out again from the rules ->
// Stats::DiceBet), so the game's own credits note does not give the result away. The dice are drawn at the throw, and
// a round in flight is settled at once when the app leaves the screen, so putting the phone away changes nothing.
// Bets above the balance (or the table limit) are refused here and again there. The result stays until a key; a win
// floats up as a number, bigger and louder for bigger wins.
//
// Drawing: the scene is a small pixel canvas (about 190 px wide) scaled up by a whole number. The room, the table and
// its printed zones are drawn once into a cached layer; each redraw copies it, adds what moves (dealer, dome, dice,
// chips, cursor) and scales it up. Seq() only changes while something moves (a round, a speech bubble popping up),
// so an idle table costs nothing.
// This file does not use CommonLibSF.

#include "apps/apps.h"
#include "apps/dice_dealer.h"
#include "apps/dice_rules.h"
#include "apps/dice_sfx.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/log.h"
#include "os/os.h"
#include "os/svc/settings.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using Clock = std::chrono::steady_clock;
	namespace R = DiceRules;

	constexpr float kPi = 3.14159265f;

	// ---- a round, seconds from the throw ----
	constexpr float kMotor = 1.6f;   // the shaker buzzes
	constexpr float kSettle = 2.1f;  // the dice have stopped
	constexpr float kLift = 2.5f;    // the dome is up: the result
	constexpr float kFlash = 4.3f;   // winning zones blink until here; the result then stays until a key
	constexpr float kLowerTime = 0.3f;  // the dome coming down once the player dismissed the result

	// ---- pixel art: colours ----
	constexpr Rgb kWood{ 62, 36, 24 }, kWoodDark{ 44, 26, 18 }, kBeam{ 122, 68, 34 }, kBeamHi{ 158, 92, 46 };
	constexpr Rgb kBrick{ 80, 48, 32 }, kSlat{ 86, 48, 26 }, kSlat2{ 70, 38, 20 };
	constexpr Rgb kFloor{ 58, 54, 66 }, kFloor2{ 48, 45, 56 };
	constexpr Rgb kRail{ 212, 130, 62 }, kRail2{ 194, 114, 50 }, kRailHi{ 238, 172, 92 }, kLip{ 118, 60, 28 }, kLip2{ 94, 46, 22 };
	constexpr Rgb kBand{ 176, 36, 42 }, kBand2{ 150, 28, 34 }, kStud{ 240, 190, 70 };
	constexpr Rgb kFelt{ 40, 112, 58 }, kFelt2{ 34, 100, 52 }, kCell{ 32, 88, 48 }, kCell2{ 28, 78, 42 }, kCream{ 238, 226, 188 };
	constexpr Rgb kBlue{ 64, 96, 162 }, kBlue2{ 56, 86, 148 }, kRed{ 210, 58, 58 }, kRed2{ 192, 48, 50 };
	constexpr Rgb kGreen{ 60, 132, 64 }, kGreen2{ 52, 120, 58 }, kGoldPx{ 240, 192, 64 }, kCursor{ 255, 240, 120 };
	constexpr Rgb kChalk{ 216, 220, 208 }, kBoard{ 30, 46, 38 }, kBoard2{ 34, 52, 42 }, kFrameWood{ 108, 60, 30 };
	constexpr Rgb kIvory{ 239, 230, 207 }, kIvoryShade{ 206, 192, 160 }, kDieEdge{ 106, 90, 72 }, kPipRed{ 200, 48, 58 }, kPip{ 26, 20, 30 };
	constexpr Rgb kChipCol[] = { { 200, 40, 46 }, { 70, 92, 168 }, { 232, 162, 40 }, { 60, 142, 62 }, { 234, 222, 214 } };
	constexpr Rgb kRoadSmall{ 90, 138, 216 }, kRoadBig{ 224, 72, 74 }, kRoadTriple{ 240, 192, 64 };

	// ---- pixel drawing on the small canvas (opaque writes) ----
	void Put(Canvas& c, int x, int y, Rgb k)
	{
		if (unsigned(x) >= unsigned(c.w) || unsigned(y) >= unsigned(c.h)) return;
		auto* p = &c.px[(std::size_t(y) * c.w + x) * 4];
		p[0] = k.r, p[1] = k.g, p[2] = k.b, p[3] = 255;
	}
	void Fill(Canvas& c, int x, int y, int w, int h, Rgb k)
	{
		for (int yy = std::max(0, y); yy < std::min(c.h, y + h); ++yy)
			for (int xx = std::max(0, x); xx < std::min(c.w, x + w); ++xx) Put(c, xx, yy, k);
	}
	void Dither(Canvas& c, int x, int y, int w, int h, Rgb a, Rgb b)
	{
		for (int yy = std::max(0, y); yy < std::min(c.h, y + h); ++yy)
			for (int xx = std::max(0, x); xx < std::min(c.w, x + w); ++xx) Put(c, xx, yy, ((xx + yy) & 1) ? a : b);
	}
	void Outline(Canvas& c, int x, int y, int w, int h, Rgb k)
	{
		Fill(c, x, y, w, 1, k), Fill(c, x, y + h - 1, w, 1, k), Fill(c, x, y, 1, h, k), Fill(c, x + w - 1, y, 1, h, k);
	}
	void Tint(Canvas& c, int x, int y, int w, int h, Rgb k, float a)
	{
		for (int yy = std::max(0, y); yy < std::min(c.h, y + h); ++yy)
			for (int xx = std::max(0, x); xx < std::min(c.w, x + w); ++xx) c.Blend(xx, yy, k, a);
	}

	// 3x5 pixel font: digits and a few signs (bits 4 2 1 = left, middle, right)
	constexpr char         kGlyphChars[] = "0123456789x:-+,.k";
	constexpr std::uint8_t kGlyph[][5] = { { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 3, 1, 7 }, { 5, 5, 7, 1, 1 },
		{ 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 2, 2 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 }, { 0, 5, 2, 5, 0 }, { 0, 2, 0, 2, 0 },
		{ 0, 0, 7, 0, 0 }, { 0, 2, 7, 2, 0 }, { 0, 0, 0, 2, 2 }, { 0, 0, 0, 0, 2 }, { 4, 5, 6, 5, 5 } };

	int PixW(const char* a_s, int a_sc) { return std::max(0, int(std::strlen(a_s)) * 4 * a_sc - a_sc); }

	void PixText(Canvas& c, int x, int y, const char* a_s, Rgb a_col, int a_sc = 1, bool a_shadow = false)
	{
		for (const char* p = a_s; *p; ++p, x += 4 * a_sc) {
			const char* at = std::strchr(kGlyphChars, *p);
			if (!at || !*p) continue;
			const auto& g = kGlyph[at - kGlyphChars];
			for (int r = 0; r < 5; ++r)
				for (int b = 0; b < 3; ++b) {
					if (!(g[r] & (4 >> b))) continue;
					if (a_shadow) Fill(c, x + b * a_sc + 1, y + r * a_sc + 1, a_sc, a_sc, { 20, 14, 18 });
					Fill(c, x + b * a_sc, y + r * a_sc, a_sc, a_sc, a_col);
				}
		}
	}
	// the same, blended (a_alpha), without a shadow
	void PixTextA(Canvas& c, int x, int y, const char* a_s, Rgb a_col, int a_sc, float a_alpha)
	{
		for (const char* p = a_s; *p; ++p, x += 4 * a_sc) {
			const char* at = std::strchr(kGlyphChars, *p);
			if (!at) continue;
			const auto& g = kGlyph[at - kGlyphChars];
			for (int r = 0; r < 5; ++r)
				for (int b = 0; b < 3; ++b)
					if (g[r] & (4 >> b)) Tint(c, x + b * a_sc, y + r * a_sc, a_sc, a_sc, a_col, a_alpha);
		}
	}
	void PixTextC(Canvas& c, int a_cx, int y, const char* a_s, Rgb a_col, int a_sc = 1, bool a_shadow = false)
	{
		PixText(c, a_cx - PixW(a_s, a_sc) / 2, y, a_s, a_col, a_sc, a_shadow);
	}

	// a 9x9 die, a_face up; a_tumble: turned 45 degrees mid-air (a corner up)
	void Die(Canvas& c, int x, int y, int a_face, bool a_tumble = false)
	{
		if (a_tumble) {
			for (int dy = -4; dy <= 4; ++dy)
				for (int dx = -4; dx <= 4; ++dx) {
					const int d = std::abs(dx) + std::abs(dy);
					if (d > 4) continue;
					Put(c, x + 4 + dx, y + 4 + dy, d == 4 ? kDieEdge : (dx + dy > 1 ? kIvoryShade : kIvory));
				}
			Put(c, x + 4, y + 2, a_face == 1 || a_face == 4 ? kPipRed : kPip);
			Put(c, x + 3, y + 5, kPip);
			Put(c, x + 5, y + 5, kPip);
			return;
		}
		for (int dy = 0; dy < 9; ++dy)
			for (int dx = 0; dx < 9; ++dx) {
				const bool corner = (dx == 0 || dx == 8) && (dy == 0 || dy == 8);
				if (corner) continue;
				const bool edge = dx == 0 || dx == 8 || dy == 0 || dy == 8;
				Put(c, x + dx, y + dy, edge ? kDieEdge : (dx == 7 || dy == 7) ? kIvoryShade : kIvory);
			}
		static constexpr int kSpots[7][6][2] = { {}, { { 4, 4 } }, { { 2, 2 }, { 6, 6 } }, { { 2, 2 }, { 4, 4 }, { 6, 6 } },
			{ { 2, 2 }, { 6, 2 }, { 2, 6 }, { 6, 6 } }, { { 2, 2 }, { 6, 2 }, { 4, 4 }, { 2, 6 }, { 6, 6 } },
			{ { 2, 2 }, { 6, 2 }, { 2, 4 }, { 6, 4 }, { 2, 6 }, { 6, 6 } } };
		const Rgb pip = a_face == 1 || a_face == 4 ? kPipRed : kPip;
		for (int k = 0; k < std::clamp(a_face, 1, 6); ++k) {
			const int px = x + kSpots[a_face][k][0], py = y + kSpots[a_face][k][1];
			Put(c, px, py, pip);
			if (a_face == 1) Put(c, px + 1, py, pip), Put(c, px, py + 1, pip), Put(c, px + 1, py + 1, pip);
		}
	}

	// a flat chip on the felt (7x5), a_col its colour
	void Token(Canvas& c, int x, int y, Rgb a_col)
	{
		const Rgb hi = Mix(a_col, { 255, 255, 255 }, 0.3f), lo = Mix(a_col, { 0, 0, 0 }, 0.35f);
		Fill(c, x + 1, y, 5, 1, hi);
		Fill(c, x, y + 1, 7, 2, a_col);
		Fill(c, x, y + 3, 7, 1, lo);
		Fill(c, x + 1, y + 4, 5, 1, lo);
		Put(c, x + 1, y + 2, { 250, 246, 236 }), Put(c, x + 5, y + 2, { 250, 246, 236 });  // the edge stripes
	}

	// a stack of chips on the rack (8x9)
	void Stack(Canvas& c, int x, int y, Rgb a_col)
	{
		const Rgb hi = Mix(a_col, { 255, 255, 255 }, 0.35f), lo = Mix(a_col, { 0, 0, 0 }, 0.35f);
		for (int i = 0; i < 4; ++i) {
			const int yy = y + 1 + i * 2;
			Fill(c, x, yy, 8, 2, a_col);
			Fill(c, x, yy + 1, 8, 1, lo);
			Put(c, x + 2, yy, { 250, 246, 236 }), Put(c, x + 5, yy, { 250, 246, 236 });
		}
		Fill(c, x + 1, y, 6, 1, hi);
		Fill(c, x, y + 1, 1, 8, lo), Fill(c, x + 7, y + 1, 1, 8, lo);
	}

	std::string Group(long long a_v)
	{
		std::string s = std::to_string(a_v < 0 ? -a_v : a_v);
		for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(std::size_t(i), ",");
		return a_v < 0 ? "-" + s : s;
	}

	std::string Short(int a_v)  // chip amounts on the felt: 500, 1k, 2.5k
	{
		if (a_v < 1000) return std::to_string(a_v);
		if (a_v % 1000 == 0) return std::to_string(a_v / 1000) + "k";
		char b[16];
		std::snprintf(b, sizeof(b), "%d.%dk", a_v / 1000, (a_v % 1000) / 100);
		return b;
	}

	// ---- the dealer ----
	enum Face
	{
		kWelcome,  // smiling, hand out
		kWink,     // wink, finger gun
		kThink,
		kCheer,
		kAnnoyed,
		kSurprised,
		kBeckon,  // hand held out to the player
		kSad
	};
	struct Line
	{
		const char* zh;
		Face        face;
	};
	constexpr Line kHello[] = { { "哟，又来找我了？是想我，还是想赢钱？", kWink }, { "坐近点，我又不咬人……除非你押错。", kBeckon },
		{ "今晚手气好不好，先让姐姐看看你的眼睛。", kWelcome } };
	constexpr Line kChat[] = { { "你盯着骰盅看，还是盯着我看？", kWink }, { "筹码放稳点，手别抖，我看着呢。", kThink },
		{ "这三颗骰子跟了我十年，比男人靠谱。", kWelcome }, { "押大还是押小？别让我等太久。", kBeckon },
		{ "从新亚特兰蒂斯到阿基拉城，没人比我摇得更稳。", kCheer }, { "在星海里漂久了，总要赌一把运气。", kThink } };
	constexpr Line kShake[] = { { "屏住呼吸……我摇得可温柔了。", kThink }, { "开了哦，别眨眼。", kWink }, { "想看点数？求我呀。", kWink } };
	constexpr Line kWin[] = { { "赢了？今天的你，有点迷人。", kBeckon }, { "运气这么好，是不是偷偷许愿了？", kSurprised },
		{ "拿去吧，别说我没疼你。", kBeckon } };
	constexpr Line kLose[] = { { "输了也别哭，姐姐替你保管着。", kCheer }, { "信用币我收下了，心意也收下了。", kCheer },
		{ "再来一把？我知道你舍不得走。", kWink } };
	constexpr Line kTripleLine{ "豹子！连骰子都为我神魂颠倒。", kSurprised };
	constexpr Line kTripleWin{ "押中豹子……算你狠，我心跳都乱了。", kSad };
	constexpr Line kBigWin{ "赢这么多……老板要扣我工资了。", kSad };
	constexpr Line kBroke{ "信用币不够哦，先去接几单活吧。", kAnnoyed };
	constexpr Line kCap{ "桌上最多押五千，贪心可不好。", kAnnoyed };
	static_assert(R::kRoundCap == 5000, "kCap names the table limit");
	constexpr Line kEven{ "不输不赢，再来一把？", kThink };
	constexpr Line kNoBet{ "先下注吧，我等着呢。", kBeckon };
	constexpr Line kAllIn{ "全押？好大胆，我喜欢。", kSurprised };
	constexpr Line kSmallBet{ "押小也没关系，小的……有时候更精致。", kWink };
	constexpr Line kReading{ "稍等，我先看看你的账户。", kThink };
	constexpr Line kRefused{ "账上的信用币对不上，这把不算。", kAnnoyed };

	// her expressions decoded once (palette indices, 0 = transparent)
	const std::vector<std::uint8_t>& Expression(int a_face)
	{
		static std::array<std::vector<std::uint8_t>, DiceArt::kExpressions> s;
		auto& v = s[std::size_t(std::clamp(a_face, 0, DiceArt::kExpressions - 1))];
		if (v.empty()) {
			v.assign(std::size_t(DiceArt::kW) * DiceArt::kH, 0);
			const auto* rle = DiceArt::kRle[std::clamp(a_face, 0, DiceArt::kExpressions - 1)];
			const auto  n = DiceArt::kRleSize[std::clamp(a_face, 0, DiceArt::kExpressions - 1)];
			for (std::size_t i = 0, o = 0; i + 1 < n && o < v.size(); i += 2) {
				const std::size_t run = std::min<std::size_t>(rle[i], v.size() - o);
				std::memset(&v[o], rle[i + 1], run);
				o += run;
			}
		}
		return v;
	}

	// ---- navigation: the felt's rows, then the buttons ----
	constexpr int kButtons = 4;  // chip, undo, clear, shake
	constexpr int kRows = 5;
	int RowLen(int a_row) { return a_row == 0 || a_row == 1 ? 7 : a_row == 2 ? 3 : a_row == 3 ? 6 : kButtons; }
	int ZoneAt(int a_row, int a_col)  // -1: a button
	{
		switch (a_row) {
		case 0: return R::kSum4 + a_col;
		case 1: return R::kSum4 + 7 + a_col;
		case 2: return a_col == 0 ? R::kSmall : a_col == 1 ? R::kTriple : R::kBig;
		case 3: return R::kSingle1 + a_col;
		default: return -1;
		}
	}

	// the scene's layout on the small canvas
	struct Scene
	{
		int   s = 0, W = 0, H = 0, ox = 0, top = 0;  // scale, size, where it sits on the phone canvas
		int   railY = 0, tableY = 0, feltB = 0, tableB = 0;
		int   domeX = 0, plateY = 0, rackX = 0, headX = 0, dealerY = 0;
		IRect board, sign;
		IRect zone[R::kZoneCount];
	};

	class DiceApp final : public OS::App
	{
	public:
		DiceApp() : App({ "dice", "星河骰宝", "骰", 0xE7FC, 3.00f }) {}  // Game icon; a casino drains the battery fast (the user's choice)

		void Wants(std::vector<std::string>& a_out) const override { a_out.emplace_back("dice:credits"); }

		void OnOpen() override
		{
			const auto now = Clock::now();
			m_rng.seed(std::uint32_t(now.time_since_epoch().count()));
			if (m_phase == Phase::kBet) Say(kHello[Pick(std::size(kHello))], now);
			m_nextChat = now + std::chrono::seconds(16);
			static bool warm = false;  // make the sounds now, not mid-round (the fanfares take a moment)
			if (!warm) {
				warm = true;
				Sfx::Prepare();
				DiceSfx::Tick(), DiceSfx::Select(), DiceSfx::Undo(), DiceSfx::Clear(), DiceSfx::Deny();
				DiceSfx::Lift(), DiceSfx::Lower(), DiceSfx::Ding(), DiceSfx::Lose();
				for (int i = 0; i < 5; ++i) DiceSfx::Chip(i);
				for (int i = 0; i < 4; ++i) DiceSfx::Win(i);
			}
		}

		bool OnKey(OS::Key a_key) override
		{
			const auto now = Clock::now();
			if (m_phase == Phase::kRound) {  // a round on the table: keys wait; once it shows the result, any key clears it
				if (a_key == OS::Key::kBack) return false;
				if (m_revealed && !m_dismissed) {
					m_dismissed = true;
					m_dismissAt = now;
					Sfx::Play(DiceSfx::Lower(), 0.7f);
					++m_seq;
				}
				return true;
			}
			switch (a_key) {
			case OS::Key::kLeft:
			case OS::Key::kRight: {
				const int n = RowLen(m_row);
				m_col = (m_col + (a_key == OS::Key::kRight ? 1 : n - 1)) % n;
				Sfx::Play(DiceSfx::Tick(), 0.5f);
				return true;
			}
			case OS::Key::kUp:
			case OS::Key::kDown: {
				const int to = std::clamp(m_row + (a_key == OS::Key::kDown ? 1 : -1), 0, kRows - 1);
				if (to == m_row) return true;
				m_col = std::clamp(int((m_col + 0.5f) / RowLen(m_row) * RowLen(to)), 0, RowLen(to) - 1);  // the nearest column
				m_row = to;
				Sfx::Play(DiceSfx::Tick(), 0.5f);
				return true;
			}
			case OS::Key::kEnter:
				if (m_phase != Phase::kBet) return true;
				if (const int z = ZoneAt(m_row, m_col); z >= 0) Place(z, now);
				else Button(m_col, now);
				return true;
			default: return false;  // Back: the system closes the app (nothing on the felt is paid until the reveal)
			}
		}

		// the phone put away or another app opened mid-round: settle now (the result was drawn at the throw)
		void OnClose() override
		{
			SendRound();
			Sfx::Stop(m_shakeSnd);
		}

		unsigned Seq() const override
		{
			const auto now = Clock::now();
			m_self->Update(now);
			unsigned   v = m_seq;
			const float t = Since(m_throwAt, now);
			const bool moving = (m_phase == Phase::kRound && (!m_revealed || t < kFlash || m_dismissed)) || Since(m_lineAt, now) < 0.25f ||
			                    (m_float > 0 && Since(m_floatAt, now) < FloatSeconds(m_float));
			if (moving) v += unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() / 33);
			return v;
		}

		void Draw(Canvas& c, int a_top) override
		{
			const auto  now = Clock::now();
			Update(now);
			const float H = float(c.h);
			const int   pad = Pad(c);
			const float f = std::max(12.0f, H * 0.03f);
			const bool  held = m_phase == Phase::kRound && m_revealed && !m_dismissed;  // the result waits for a key
			const int   bottom = held ? Prompts(c, { { "Enter", Tr("继续") }, { Tr("退格"), Tr("返回") } }) :
			                            Prompts(c, { { "↑↓←→", Tr("选择") }, { "Enter", Tr(m_row == kRows - 1 ? "确定" : "下注") }, { Tr("退格"), Tr("返回") } });
			const int   btnH = int(H * 0.05f);
			const int   btnY = bottom - btnH - int(H * 0.012f);
			const int   infoY = btnY - int(f * 1.7f);
			Layout(c, a_top, infoY - int(H * 0.006f));
			BuildBase();
			m_work.px = m_base.px;
			const float t = m_phase == Phase::kRound ? Since(m_throwAt, now) : 99.0f;
			DrawRoad(m_work);
			DrawDealer(m_work);
			DrawRack(m_work);
			DrawDome(m_work, t);
			DrawChips(m_work, t);
			DrawCursor(m_work);
			DrawPopup(m_work, t);
			DrawFloat(m_work, now);
			Blit(c);
			DrawBubble(c, now);
			DrawInfo(c, infoY, f, t);
			DrawButtons(c, btnY, btnH, f);
		}

		// game side (Apps::DiceSetCredits), OS lock held
		void SetCredits(long long a_v)
		{
			m_credits = a_v;
			if (m_phase != Phase::kBet) return;  // the shown balance waits for the result
			if (m_shown != a_v) {
				m_shown = a_v;
				++m_seq;
				OS::Invalidate();
			}
		}
		// game side: the round was not settled (the balance changed, a bad command); OS lock held
		void ForceNext(const R::Dice& a_dice) { m_forced = a_dice; }
		void Refused()
		{
			m_refused = true;
			if (!m_revealed) return;
			m_shown = m_credits;
			m_float = 0;
			Say(kRefused, Clock::now());
			OS::Invalidate();
		}

	private:
		enum class Phase
		{
			kBet,
			kRound
		};

		DiceApp* const m_self = this;  // Seq() is const but runs the timers (OS lock held)
		std::mt19937   m_rng{ 1 };
		unsigned       m_seq = 0;
		Phase          m_phase = Phase::kBet;
		int            m_row = 2, m_col = 2;  // on Big
		int            m_chip = 2;            // index into R::kChips
		long long      m_credits = -1, m_shown = -1;
		bool           m_refused = false;
		// the felt
		R::Bets                          m_bets{}, m_lastBets{}, m_roundBets{};
		std::vector<std::pair<int, int>> m_placed;  // (zone, credits) in order, for Undo
		bool                             m_saidAllIn = false, m_saidSmall = false;
		// the round
		R::Dice                          m_dice{ 4, 5, 6 }, m_shownDice{ 0, 0, 0 }, m_forced{};
		long long                        m_roundStake = 0, m_roundBack = 0;
		bool                             m_revealed = false, m_sent = false, m_dismissed = false;
		std::string                      m_cmd;  // the round for the game side, sent at the reveal
		Clock::time_point                m_throwAt{}, m_dismissAt{};
		long long                        m_float = 0;  // the win floating up (credits won), 0 = none
		Clock::time_point                m_floatAt{};
		int                              m_shakeSnd = 0;  // the shaker's sound (Sfx handle), stopped when the app leaves
		bool                             m_sndLift = false;
		struct Hop
		{
			float period, amp, phase, xph;
			int   faces[24];
		};
		std::array<Hop, 3> m_hops{};
		std::deque<int>    m_road;  // results oldest first: 0 small, 1 big, 2 triple
		// the dealer
		const char*       m_line = nullptr;
		Face              m_face = kWelcome;
		Clock::time_point m_lineAt{}, m_lineUntil{}, m_nextChat{};
		// drawing
		Scene  m_sc;
		int    m_baseKey[6]{};
		Canvas m_base, m_work;
		std::vector<std::uint8_t> m_row1;  // one scaled-up row

		static float Since(Clock::time_point a_from, Clock::time_point a_now) { return std::chrono::duration<float>(a_now - a_from).count(); }
		std::size_t  Pick(std::size_t a_n) { return std::uniform_int_distribution<std::size_t>(0, a_n - 1)(m_rng); }

		void Say(const Line& a_line, Clock::time_point a_now)
		{
			m_line = a_line.zh;
			m_face = a_line.face;
			m_lineAt = a_now;
			m_lineUntil = a_now + std::chrono::milliseconds(2600 + 90 * int(std::strlen(a_line.zh) / 3));
			m_nextChat = m_lineUntil + std::chrono::seconds(12 + int(Pick(10)));
			++m_seq;
		}

		long long Stake() const { return R::Stake(m_bets); }

		// timers: the round's steps, the bubble going away, small talk
		void Update(Clock::time_point a_now)
		{
			if (m_phase == Phase::kRound) {
				const float t = Since(m_throwAt, a_now);
				if (!m_sndLift && t >= kSettle) {
					m_sndLift = true;
					Sfx::Play(DiceSfx::Lift(), 0.7f);
				}
				if (!m_revealed && t >= kLift) Reveal(a_now);
				if (m_dismissed && Since(m_dismissAt, a_now) >= kLowerTime) {
					m_phase = Phase::kBet;
					m_lastBets = m_roundBets;
					m_bets = {};
					m_placed.clear();
					m_saidAllIn = m_saidSmall = false;
					++m_seq;  // the shown balance stays the worked-out one; the next credits feed confirms it
				}
			}
			if (m_line && a_now >= m_lineUntil) {
				m_line = nullptr;
				m_face = kWelcome;
				++m_seq;
			}
			if (!m_line && (m_phase == Phase::kBet || (m_revealed && !m_dismissed)) && a_now >= m_nextChat) Say(kChat[Pick(std::size(kChat))], a_now);
		}

		void Place(int a_zone, Clock::time_point a_now)
		{
			if (m_credits < 0) return Deny(kReading, a_now);
			const long long limit = std::min<long long>(R::kRoundCap, m_credits);
			const long long room = limit - Stake();
			if (room <= 0) return Deny(Stake() >= R::kRoundCap ? kCap : kBroke, a_now);
			const int add = int(std::min<long long>(R::kChips[m_chip], room));
			m_bets[std::size_t(a_zone)] += add;
			m_placed.emplace_back(a_zone, add);
			Sfx::Play(DiceSfx::Chip(m_chip), 0.8f);
			++m_seq;
			if (Stake() >= limit && !m_saidAllIn) {
				m_saidAllIn = true;
				Say(kAllIn, a_now);
			} else if (a_zone == R::kSmall && !m_saidSmall && !m_line) {
				m_saidSmall = true;
				if (Pick(2) == 0) Say(kSmallBet, a_now);
			}
		}

		void Button(int a_b, Clock::time_point a_now)
		{
			switch (a_b) {
			case 0:
				m_chip = (m_chip + 1) % int(std::size(R::kChips));
				Sfx::Play(DiceSfx::Select(), 0.6f);
				break;
			case 1:
				if (!m_placed.empty()) {
					m_bets[std::size_t(m_placed.back().first)] -= m_placed.back().second;
					m_placed.pop_back();
					Sfx::Play(DiceSfx::Undo(), 0.6f);
				} else {
					Sfx::Play(DiceSfx::Deny(), 0.5f);
				}
				break;
			case 2:
				Sfx::Play(Stake() > 0 ? DiceSfx::Clear() : DiceSfx::Deny(), 0.6f);
				m_bets = {};
				m_placed.clear();
				break;
			default: Throw(a_now); return;
			}
			++m_seq;
		}

		void Throw(Clock::time_point a_now)
		{
			if (m_credits < 0) return Deny(kReading, a_now);
			if (Stake() == 0) {  // an empty felt: the last round's bets again, when they still fit
				const long long last = R::Stake(m_lastBets);
				if (last <= 0) return Deny(kNoBet, a_now);
				if (last > std::min<long long>(R::kRoundCap, m_credits)) return Deny(kBroke, a_now);
				m_bets = m_lastBets;
				m_placed.clear();
				for (int z = 0; z < R::kZoneCount; ++z)
					if (m_bets[std::size_t(z)] > 0) m_placed.emplace_back(z, m_bets[std::size_t(z)]);
			}
			const long long stake = Stake();
			if (stake > m_credits) return Deny(kBroke, a_now);
			std::uniform_int_distribution<int> d6(1, 6);
			m_dice = { d6(m_rng), d6(m_rng), d6(m_rng) };
			if (R::Valid(m_forced)) m_dice = std::exchange(m_forced, R::Dice{});
			m_roundBets = m_bets;
			m_roundStake = stake;
			m_roundBack = R::Back(m_bets, m_dice);
			m_refused = false;
			m_revealed = false;
			std::string cmd = "dice:bet:" + std::to_string(m_dice[0]) + std::to_string(m_dice[1]) + std::to_string(m_dice[2]) + ":";
			for (int z = 0; z < R::kZoneCount; ++z) {
				if (m_bets[std::size_t(z)] > 0) cmd += std::to_string(z) + "=" + std::to_string(m_bets[std::size_t(z)]) + ",";
			}
			// sent at the reveal, so the game's own "credits removed / added" note shows no earlier than the result
			m_cmd = std::move(cmd);
			m_sent = m_dismissed = false;
			m_float = 0;
			m_shown = m_credits - stake;
			// how each die hops under the dome: its rhythm, height, and the faces it shows at each landing
			std::uniform_real_distribution<float> u(0.0f, 1.0f);
			for (auto& h : m_hops) {
				h = { 0.15f + u(m_rng) * 0.1f, 7.0f + u(m_rng) * 7.0f, u(m_rng), u(m_rng) * 6.0f, {} };
				for (auto& f : h.faces) f = d6(m_rng);
			}
			m_phase = Phase::kRound;
			m_throwAt = a_now;
			Say(kShake[Pick(std::size(kShake))], a_now);
			// the shaker's sound, made from the same hops the dice are drawn with
			DiceSfx::Hop hops[3];
			for (int i = 0; i < 3; ++i) hops[i] = { m_hops[std::size_t(i)].period, m_hops[std::size_t(i)].amp, m_hops[std::size_t(i)].phase };
			Sfx::Stop(m_shakeSnd);
			m_shakeSnd = Sfx::Play(DiceSfx::Shake(hops, kMotor, kSettle), 0.9f);
			m_sndLift = false;
		}

		void SendRound()
		{
			if (m_phase != Phase::kRound || m_sent) return;
			m_sent = true;
			OS::Send(m_cmd);
		}

		// how long a win floats, longer for more
		static int   Tier(long long a_net) { return a_net >= 10000 ? 3 : a_net >= 2000 ? 2 : a_net >= 500 ? 1 : 0; }
		static float FloatSeconds(long long a_net) { return a_net >= 10000 ? 3.4f : a_net >= 2000 ? 2.8f : a_net >= 500 ? 2.2f : 1.7f; }

		// a refusal: the dealer's line and the "no" buzz
		void Deny(const Line& a_line, Clock::time_point a_now)
		{
			Sfx::Play(DiceSfx::Deny(), 0.5f);
			Say(a_line, a_now);
		}

		void Reveal(Clock::time_point a_now)
		{
			SendRound();
			m_revealed = true;
			m_shownDice = m_dice;
			m_road.push_back(R::IsTriple(m_dice) ? 2 : R::Sum(m_dice) >= 11 ? 1 : 0);
			if (m_road.size() > 96) m_road.pop_front();
			Sfx::Play(DiceSfx::Ding(), 0.6f);
			if (m_refused) {
				m_shown = m_credits;
				Say(kRefused, a_now);
			} else {
				m_shown = std::max<long long>(0, m_shown) + m_roundBack;
				if (m_roundBack > m_roundStake) Sfx::Play(DiceSfx::Win(Tier(m_roundBack - m_roundStake)), 0.85f);
				else if (m_roundBack < m_roundStake) Sfx::Play(DiceSfx::Lose(), 0.6f);
				if (m_roundBack > m_roundStake) {
					m_float = m_roundBack - m_roundStake;
					m_floatAt = a_now;
				}
				if (R::IsTriple(m_dice) && m_roundBets[R::kTriple] > 0) Say(kTripleWin, a_now);
				else if (m_roundBack >= m_roundStake * 8 && m_roundBack > 0) Say(kBigWin, a_now);
				else if (R::IsTriple(m_dice)) Say(kTripleLine, a_now);
				else if (m_roundBack == m_roundStake) Say(kEven, a_now);
				else Say(m_roundBack > m_roundStake ? kWin[Pick(std::size(kWin))] : kLose[Pick(std::size(kLose))], a_now);
			}
			++m_seq;
		}

		// where a die is under the dome at t: x offset from its rest spot, height above the plate, face, mid-air
		struct DieAt
		{
			int  dx, lift, face;
			bool tumble;
		};
		DieAt Hopping(int a_i, float t) const
		{
			const auto& h = m_hops[std::size_t(a_i)];
			if (t >= kSettle) return { 0, 0, m_dice[std::size_t(a_i)], false };
			const float env = t < kMotor ? 1.0f : std::pow(1.0f - (t - kMotor) / (kSettle - kMotor), 2.0f);
			const float cyc = (t + h.phase * h.period) / h.period;
			const int   lift = int(std::round(h.amp * env * std::abs(std::sin(kPi * cyc))));
			const int   landing = int(cyc);
			const int   last = int((kSettle - 0.15f + h.phase * h.period) / h.period);  // from here on it shows the result
			const int   face = landing >= last ? m_dice[std::size_t(a_i)] : h.faces[std::size_t(landing % 24)];
			const int   dx = int(std::round(std::sin(t * 9.0f + h.xph) * 3.0f * env));
			return { dx, lift, face, lift > 3 && (int(t * 20.0f) + a_i) % 2 == 0 };
		}

		// ---- layout and the cached layer ----
		void Layout(const Canvas& c, int a_top, int a_bottom)
		{
			constexpr int kTableH = 5 + 40 + 37 + 13 + 4 + 14, kRailH = 14;
			constexpr int kWallMin = 84;  // the dealer (waist up) and the boards above the rail
			auto&         sc = m_sc;
			// the biggest whole-number scale that keeps the scene about 190 px wide AND fits the wall and the whole table
			// in the height (the in-game screen is wider than tall: there the height decides and the scene gets wider)
			const int avail = std::max(1, a_bottom - a_top);
			const int s = std::max(1, std::min(int(std::lround(c.w / 190.0f)), avail / (kWallMin + kRailH + kTableH)));
			const int W = c.w / s, H = std::max(1, avail / s);
			const int ox = (c.w - W * s) / 2;
			if (sc.s == s && sc.W == W && sc.H == H && sc.top == a_top && sc.ox == ox) return;
			sc.s = s, sc.W = W, sc.H = H, sc.top = a_top, sc.ox = ox;
			sc.railY = std::max(60, H - kTableH - kRailH);
			sc.tableY = sc.railY + kRailH;
			sc.plateY = sc.railY - 1;
			sc.domeX = int(W * 0.37f);
			sc.rackX = 5;
			sc.headX = int(W * 0.72f);
			sc.dealerY = sc.railY - DiceArt::kH + 6;
			sc.board = { 3, 3, int(W * 0.40f), std::min(50, sc.dealerY + 20) };
			sc.sign = { int(W * 0.47f), 3, W - int(W * 0.47f) - 3, 15 };
			const int fx0 = 9, fw = W - 18;
			int       y = sc.tableY + 5;
			{  // totals 4-10 and 11-17
				const int cw = (fw - 12) / 7, lo = fx0 + (fw - 7 * cw - 12) / 2;
				for (int i = 0; i < 14; ++i) sc.zone[R::kSum4 + i] = { lo + (i % 7) * (cw + 2), y + (i / 7) * 20, cw, 18 };
				y += 40;
			}
			{  // Small, Any Triple, Big
				const int zw = (fw - 6) / 3;
				sc.zone[R::kSmall] = { fx0, y, zw, 34 };
				sc.zone[R::kTriple] = { fx0 + zw + 3, y, fw - 2 * zw - 6, 34 };
				sc.zone[R::kBig] = { fx0 + fw - zw, y, zw, 34 };
				y += 37;
			}
			{  // singles
				const int sw = (fw - 12 - 15) / 6, lo = fx0 + (fw - 6 * sw - 15) / 2;
				for (int i = 0; i < 6; ++i) sc.zone[R::kSingle1 + i] = { lo + i * (sw + 3), y, sw, 13 };
				y += 13;
			}
			sc.feltB = y + 4;
			sc.tableB = sc.feltB + 14;
		}

		void BuildBase()
		{
			const auto& sc = m_sc;
			const int   key[6] = { sc.s, sc.W, sc.H, sc.top, Svc::Settings::Get().language, sc.ox };
			if (!m_base.px.empty() && std::equal(key, key + 6, m_baseKey)) return;
			std::copy(key, key + 6, m_baseKey);
			m_base.Resize(sc.W, sc.H);
			m_work.Resize(sc.W, sc.H);
			Canvas& c = m_base;
			const int W = sc.W;
			// the wall: stone between beams, a slatted wainscot, posts
			Fill(c, 0, 0, W, sc.railY, kWood);
			const int mid = sc.railY * 55 / 100;
			for (int y = 4; y < mid - 3; ++y)
				for (int x = 0; x < W; ++x) {
					const int row = (y - 4) / 5, off = (row & 1) * 5;
					const bool mortar = (y - 4) % 5 == 4 || (x + off) % 10 == 0;
					Put(c, x, y, mortar ? kWoodDark : ((x / 10 + row) % 3 ? kBrick : Mix(kBrick, kWood, 0.4f)));
				}
			for (int y = mid + 3; y < sc.railY - 2; ++y)
				for (int x = 0; x < W; ++x) Put(c, x, y, (x / 2) % 2 ? kSlat : kSlat2);
			for (const int y : { 0, mid - 3, sc.railY - 3 }) {
				Fill(c, 0, y, W, 3, kBeam);
				Fill(c, 0, y, W, 1, kBeamHi);
			}
			for (int x = 14; x < W; x += 44) {
				Fill(c, x, 0, 4, sc.railY, kBeam);
				Fill(c, x, 0, 1, sc.railY, kBeamHi);
				Fill(c, x + 3, 0, 1, sc.railY, kWoodDark);
			}
			// the chalkboard (路单) and the sign
			const IRect& b = sc.board;
			Fill(c, b.x, b.y, b.w, b.h, kFrameWood);
			Dither(c, b.x + 2, b.y + 2, b.w - 4, b.h - 4, kBoard, kBoard2);
			Text(c, b.x + 5, b.y + 3, Tr("路单"), 8.0f, kChalk);
			const IRect& g = sc.sign;
			Fill(c, g.x, g.y, g.w, g.h, { 120, 20, 26 });
			Outline(c, g.x, g.y, g.w, g.h, { 180, 44, 40 });
			Outline(c, g.x + 1, g.y + 1, g.w - 2, g.h - 2, { 84, 14, 18 });
			{
				const char* sign = Tr("押大小 · 赢信用币");
				float       px = 10.0f;
				while (px > 6.0f && TextWidth(sign, px) > g.w - 6) px -= 0.5f;
				TextCentered(c, g.x + g.w / 2, g.y + (g.h - int(px * 1.2f)) / 2, sign, px, { 250, 232, 196 });
			}
			// the floor below the rail
			for (int y = sc.railY; y < sc.H; ++y)
				for (int x = 0; x < W; ++x) Put(c, x, y, ((x * 7 + y * 13) % 23 == 0 || (x + y * 3) % 31 == 0) ? kFloor2 : kFloor);
			// the table: a red band round the felt, the bottom corners rounded, studs, then the lit skirt
			const int x0 = 3, x1 = W - 3, rad = 10;
			for (int y = sc.tableY; y < sc.tableB; ++y) {
				const int  dy = y - (sc.tableB - rad);
				const int  in = dy > 0 ? rad - int(std::sqrt(float(rad * rad - dy * dy))) : 0;
				for (int x = x0 + in; x < x1 - in; ++x) Put(c, x, y, ((x + y) & 1) ? kBand : kBand2);
			}
			Dither(c, 8, sc.tableY + 4, W - 16, sc.feltB - sc.tableY - 4, kFelt, kFelt2);
			for (int y = sc.tableY + 8; y < sc.feltB; y += 14) {
				Fill(c, x0 + 1, y, 2, 2, kStud);
				Fill(c, x1 - 3, y, 2, 2, kStud);
			}
			for (int x = x0 + 8; x < x1 - 8; x += 3) Put(c, x, sc.feltB + 2, kStud);  // the bulbs
			for (int x = x0 + 16; x < x1 - 16; x += 26) Fill(c, x, sc.feltB + 4, 3, 2, kStud);
			for (int y = sc.feltB + 7; y < sc.tableB; ++y) {
				const int dy = y - (sc.tableB - rad);
				const int in = dy > 0 ? rad - int(std::sqrt(float(rad * rad - dy * dy))) : 0;
				for (int x = x0 + in + 2; x < x1 - in - 2; ++x) Put(c, x, y, (x % 22 == 0 || y == sc.feltB + 7) ? Rgb{ 210, 140, 60 } : Rgb{ 150, 80, 36 });
			}
			// the rail with the chip tray, the gold pile
			Dither(c, 0, sc.railY, W, 9, kRail, kRail2);
			Fill(c, 0, sc.railY, W, 1, kRailHi);
			Dither(c, 0, sc.railY + 9, W, 5, kLip, kLip2);
			Fill(c, sc.rackX - 2, sc.railY + 1, 5 * 10 + 2, 3, { 92, 52, 26 });
			for (int i = 0; i < 6; ++i) Fill(c, W - 22 + i, sc.railY - 1 - (i < 3 ? i : 5 - i), 1, 2 + (i < 3 ? i : 5 - i), kStud);
			Fill(c, W - 24, sc.railY + 1, 10, 2, { 196, 146, 44 });
			// the printed zones
			char buf[16];
			for (int i = 0; i < 14; ++i) {
				const IRect& z = sc.zone[R::kSum4 + i];
				Dither(c, z.x, z.y, z.w, z.h, kCell, kCell2);
				Outline(c, z.x, z.y, z.w, z.h, kCream);
				std::snprintf(buf, sizeof(buf), "%d", i + 4);
				PixTextC(c, z.x + z.w / 2, z.y + 2, buf, kCream, 2);
				std::snprintf(buf, sizeof(buf), "x%d", R::kSumPay[i]);
				PixTextC(c, z.x + z.w / 2, z.y + 12, buf, kGoldPx);
			}
			const auto bigZone = [&](int a_zone, Rgb a, Rgb a2, const char* a_name, const char* a_range) {
				const IRect& z = sc.zone[a_zone];
				Dither(c, z.x, z.y, z.w, z.h, a, a2);
				Outline(c, z.x, z.y, z.w, z.h, kCream);
				PixTextC(c, z.x + z.w / 2, z.y + 3, "1:1", kGoldPx);
				TextCentered(c, z.x + z.w / 2, z.y + 9, Tr(a_name), 13.0f, kCream);
				PixTextC(c, z.x + z.w / 2, z.y + 26, a_range, kCream);
			};
			bigZone(R::kSmall, kBlue, kBlue2, "小", "4-10");
			bigZone(R::kBig, kRed, kRed2, "大", "11-17");
			{
				const IRect& z = sc.zone[R::kTriple];
				Dither(c, z.x, z.y, z.w, z.h, kGreen, kGreen2);
				Outline(c, z.x, z.y, z.w, z.h, kGoldPx);
				Outline(c, z.x + 1, z.y + 1, z.w - 2, z.h - 2, kGoldPx);
				TextCentered(c, z.x + z.w / 2, z.y + 2, Tr("豹子"), 9.0f, kGoldPx);
				for (int k = 0; k < 3; ++k) Die(c, z.x + z.w / 2 - 15 + k * 11, z.y + 13, 6);
				PixTextC(c, z.x + z.w / 2, z.y + 25, "30:1", kGoldPx);
			}
			for (int i = 0; i < 6; ++i) {
				const IRect& z = sc.zone[R::kSingle1 + i];
				Dither(c, z.x, z.y, z.w, z.h, kCell, kCell2);
				Outline(c, z.x, z.y, z.w, z.h, kCream);
				Die(c, z.x + z.w / 2 - 4, z.y + 2, i + 1);
			}
		}

		// ---- what moves ----
		void DrawRoad(Canvas& c) const
		{
			const IRect& b = m_sc.board;
			if (m_shownDice[0]) {  // the last throw, top right
				for (int k = 0; k < 3; ++k) Die(c, b.x + b.w - 33 + k * 10, b.y + 3, m_shownDice[std::size_t(k)]);
			}
			// the big road: a column per run of the same result, 5 rows deep
			const int rows = std::max(1, (b.h - 17) / 6), cols = std::max(1, (b.w - 8) / 6);
			int col = -1, row = rows, prev = -1;
			std::vector<std::array<int, 3>> at;  // column, row, kind
			for (const int r : m_road) {
				if (r != prev || row >= rows) ++col, row = 0;
				at.push_back({ col, row++, r });
				prev = r;
			}
			const int first = std::max(0, col - cols + 1);
			for (const auto& a : at) {
				if (a[0] < first) continue;
				const int x = b.x + 4 + (a[0] - first) * 6, y = b.y + 14 + a[1] * 6;
				const Rgb k = a[2] == 2 ? kRoadTriple : a[2] == 1 ? kRoadBig : kRoadSmall;
				Fill(c, x + 1, y, 3, 1, k), Fill(c, x + 1, y + 4, 3, 1, k), Fill(c, x, y + 1, 1, 3, k), Fill(c, x + 4, y + 1, 1, 3, k);
			}
		}

		void DrawDealer(Canvas& c) const
		{
			const auto& px = Expression(m_face);
			const int   x0 = m_sc.headX - DiceArt::kHeadX, y0 = m_sc.dealerY;
			for (int y = 0; y < DiceArt::kH; ++y) {
				const int ty = y0 + y;
				if (ty < 0 || ty >= m_sc.railY) continue;  // behind the rail
				for (int x = 0; x < DiceArt::kW; ++x) {
					const int i = px[std::size_t(y) * DiceArt::kW + x];
					if (i) Put(c, x0 + x, ty, { DiceArt::kPalette[i][0], DiceArt::kPalette[i][1], DiceArt::kPalette[i][2] });
				}
			}
		}

		void DrawRack(Canvas& c) const
		{
			for (int i = 0; i < int(std::size(R::kChips)); ++i) {
				const bool sel = i == m_chip;
				const int  x = m_sc.rackX + i * 10, y = m_sc.railY - 8 - (sel ? 3 : 0);
				Stack(c, x, y, kChipCol[i]);
				if (sel) Outline(c, x - 1, y - 1, 10, 11, kCursor);
			}
		}

		void DrawDome(Canvas& c, float t) const
		{
			const int cx = m_sc.domeX, py = m_sc.plateY;
			const bool motor = t < kMotor;
			const int bx = motor ? int(std::round(std::sin(t * 61.0f) * 0.8f)) : 0, by = motor ? -int(std::round(std::abs(std::sin(t * 47.0f)))) : 0;
			// the iron base and the brass plate (it buzzes while the motor runs)
			for (int y = 0; y < 6; ++y) {
				const int hw = 20 - (y > 3 ? (y - 3) * 2 : 0);
				Fill(c, cx - hw, py + y + 1, hw * 2, 1, y == 0 ? Rgb{ 92, 76, 66 } : Rgb{ 58, 46, 40 });
			}
			c.Blend(cx, py + 4, { 255, 60, 50 }, motor ? 0.6f + 0.4f * std::abs(std::sin(t * 40.0f)) : 0.25f);  // the LED
			Put(c, cx, py + 4, motor ? Rgb{ 255, 90, 70 } : Rgb{ 110, 40, 36 });
			Fill(c, cx - 18 + bx, py - 1 + by, 36, 2, { 214, 200, 70 });
			Fill(c, cx - 17 + bx, py - 2 + by, 34, 1, { 120, 170, 70 });
			// the dice
			for (int i = 0; i < 3; ++i) {
				const DieAt d = m_phase == Phase::kRound ? Hopping(i, t) : DieAt{ 0, 0, m_shownDice[0] ? m_shownDice[std::size_t(i)] : 4 + i, false };
				Die(c, cx - 15 + i * 11 + d.dx + bx, py - 11 - d.lift + by, d.face, d.tumble);
			}
			// the glass bell: up while the result shows
			float lift = 0;
			if (m_phase == Phase::kRound) {
				if (t >= kSettle && t < kLift) lift = (t - kSettle) / (kLift - kSettle);
				else if (t >= kLift) lift = m_dismissed ? std::max(0.0f, 1 - Since(m_dismissAt, Clock::now()) / kLowerTime) : 1.0f;
			}
			const int   up = int(lift * 30), rx = 19, ry = 26;
			const float a = 1.0f - 0.7f * lift;
			for (int y = py - ry; y <= py - 2; ++y) {
				const float fy = float(py - 1 - y) / ry;
				const int   hw = int(std::round(rx * std::sqrt(std::max(0.0f, 1 - fy * fy))));
				const int   yy = y - up + by;
				for (int x = cx - hw; x <= cx + hw; ++x) c.Blend(x + bx, yy, { 200, 226, 240 }, 0.10f * a);
				c.Blend(cx - hw + bx, yy, { 214, 236, 246 }, 0.65f * a);
				c.Blend(cx + hw + bx, yy, { 214, 236, 246 }, 0.65f * a);
				if (y < py - ry + 2) Tint(c, cx - hw + bx, yy, hw * 2 + 1, 1, { 214, 236, 246 }, 0.55f * a);
				if (y > py - ry + 5 && y < py - ry / 2) c.Blend(cx - hw + 3 + bx, yy, { 255, 255, 255 }, 0.7f * a);  // the shine
			}
			Fill(c, cx - 2 + bx, py - ry - 2 - up + by, 5, 2, { 120, 96, 60 });  // the knob
		}

		void DrawChips(Canvas& c, float t) const
		{
			const auto& bets = m_phase == Phase::kRound ? m_roundBets : m_bets;
			for (int z = 0; z < R::kZoneCount; ++z) {
				const int amount = bets[std::size_t(z)];
				const IRect& r = m_sc.zone[z];
				const bool won = m_phase == Phase::kRound && m_revealed && R::Returns(z, 1, m_dice) > 0;
				if (won && t < kFlash && int((t - kLift) / 0.15f) % 2 == 0) Tint(c, r.x, r.y, r.w, r.h, { 255, 255, 220 }, 0.45f);
				if (won && t >= kFlash) Outline(c, r.x - 1, r.y - 1, r.w + 2, r.h + 2, kGoldPx);
				if (amount <= 0) continue;
				if (m_phase == Phase::kRound && m_revealed && !won && t >= kFlash) continue;  // the dealer took them
				int chip = 0;
				for (int k = 0; k < int(std::size(R::kChips)); ++k)
					if (amount >= R::kChips[k]) chip = k;
				// small cells: along the bottom; the big zones: top left, beside their centred print
				const bool big = z == R::kSmall || z == R::kBig || z == R::kTriple;
				const int  ty = big ? r.y + 3 + 4 : r.y + r.h - 7;
				const int  n = std::min(3, amount / R::kChips[chip]);
				for (int k = 0; k < n; ++k) Token(c, r.x + 2, ty - k * 2, kChipCol[chip]);
				const auto label = Short(amount);
				PixText(c, big ? r.x + 2 : r.x + 10, big ? r.y + 2 + 14 : ty, label.c_str(), { 255, 250, 236 }, 1, true);
			}
		}

		void DrawCursor(Canvas& c) const
		{
			const int z = ZoneAt(m_row, m_col);
			if (z < 0) return;
			const IRect& r = m_sc.zone[z];
			Outline(c, r.x - 1, r.y - 1, r.w + 2, r.h + 2, kCursor);
			Outline(c, r.x - 2, r.y - 2, r.w + 4, r.h + 4, Mix(kCursor, { 120, 90, 20 }, 0.5f));
		}

		void DrawPopup(Canvas& c, float t) const
		{
			if (m_phase != Phase::kRound || !m_revealed || m_refused || m_dismissed) return;
			const float rise = std::min(1.0f, (t - kLift) / 0.4f);
			const int   y = m_sc.plateY - 46 - int(rise * 6);
			char        buf[8];
			std::snprintf(buf, sizeof(buf), "%d", R::Sum(m_dice));
			const char* kind = R::IsTriple(m_dice) ? "豹子" : R::Sum(m_dice) >= 11 ? "大" : "小";
			const Rgb   col = R::IsTriple(m_dice) ? kGoldPx : R::Sum(m_dice) >= 11 ? Rgb{ 255, 110, 100 } : Rgb{ 130, 170, 255 };
			const int   w = PixW(buf, 2) + 3 + TextWidth(Tr(kind), 10.0f);
			const int   x = m_sc.domeX - w / 2;
			Fill(c, x - 3, y - 2, w + 6, 15, { 24, 16, 20 });
			Outline(c, x - 3, y - 2, w + 6, 15, kGoldPx);
			PixText(c, x, y + 1, buf, kCream, 2);
			Text(c, x + PixW(buf, 2) + 3, y, Tr(kind), 10.0f, col);
		}

		// a win floats up over the felt: "+200" small and gold; the more credits, the bigger, the longer, the louder
		// (a flashing colour, a shaking number, coins bursting out, a banner)
		void DrawFloat(Canvas& c, Clock::time_point a_now) const
		{
			if (m_float <= 0 || m_refused) return;
			const float t = Since(m_floatAt, a_now), dur = FloatSeconds(m_float);
			if (t >= dur) return;
			const int         tier = Tier(m_float);
			const std::string text = "+" + Group(m_float);
			int               sc = 3 + tier;
			while (sc > 2 && PixW(text.c_str(), sc) > m_sc.W - 10) --sc;
			const float alpha = std::clamp((dur - t) / 0.45f, 0.0f, 1.0f) * std::min(1.0f, t / 0.12f);
			const int   baseY = m_sc.tableY + 26;
			const int   cx = m_sc.W / 2;
			// coins bursting from the number, falling back
			static constexpr int kCoins[] = { 0, 10, 24, 40 };
			for (int i = 0; i < kCoins[tier]; ++i) {
				const float a = i * 2.39996f, v = 38.0f + float((i * 37) % 30) + tier * 8.0f;
				const float x = cx + std::cos(a) * v * t, y = baseY - (std::abs(std::sin(a)) * v + 22.0f) * t + 70.0f * t * t;
				const bool  edgeOn = (int(t * 14.0f) + i) % 3 == 0;  // spinning: seen edge-on now and then
				Tint(c, int(x) - (edgeOn ? 0 : 1), int(y) - 1, edgeOn ? 1 : 3, 3, kStud, alpha);
				if (!edgeOn) c.Blend(int(x) - 1, int(y) - 1, { 255, 250, 210 }, alpha);
			}
			// where the number is: it pops up, rises, and (big wins) shakes
			int y = baseY - int(t * (10.0f + tier * 4.0f)) - (t < 0.3f ? int(std::sin(t / 0.3f * kPi) * (6 + tier * 3)) : 0);
			int x = cx - PixW(text.c_str(), sc) / 2;
			if (tier >= 2) {
				x += int(std::round(std::sin(t * 50.0f) * (tier - 1)));
				y += int(std::round(std::cos(t * 43.0f) * (tier - 1)));
			}
			Rgb col = kGoldPx;
			if (tier == 1) col = Mix(kGoldPx, { 255, 255, 255 }, 0.5f + 0.5f * std::sin(t * 18.0f));
			if (tier == 2) {
				static constexpr Rgb kCycle[] = { { 255, 214, 70 }, { 255, 150, 50 }, { 255, 255, 230 } };
				col = kCycle[int(t * 12.0f) % 3];
			}
			if (tier == 3) {
				static constexpr Rgb kRainbow[] = { { 255, 90, 90 }, { 255, 200, 60 }, { 120, 240, 110 }, { 90, 200, 255 }, { 220, 120, 255 } };
				col = kRainbow[int(t * 14.0f) % 5];
			}
			if (tier >= 2) {  // a banner over the number
				const char* label = Tr(tier == 3 ? "超级大赢家！" : "大赢！");
				const float px = tier == 3 ? 15.0f : 12.0f;
				TextCentered(c, cx + 1, y - int(px * 1.3f) + 1, label, px, { 40, 16, 10 }, alpha);
				TextCentered(c, cx, y - int(px * 1.3f), label, px, col, alpha);
			}
			const char* s = text.c_str();
			PixTextA(c, x + 2, y + 2, s, { 30, 12, 8 }, sc, alpha * 0.7f);  // the drop shadow
			for (const auto& d : { std::pair{ -1, 0 }, std::pair{ 1, 0 }, std::pair{ 0, -1 }, std::pair{ 0, 1 }, std::pair{ -1, -1 }, std::pair{ 1, -1 },
					 std::pair{ -1, 1 }, std::pair{ 1, 1 } })
				PixTextA(c, x + d.first, y + d.second, s, { 70, 28, 8 }, sc, alpha);  // the outline
			PixTextA(c, x, y, s, col, sc, alpha);
			for (int k = 0; k < int(text.size()); ++k) {  // a light top edge on each glyph block
				const char* at = std::strchr(kGlyphChars, text[std::size_t(k)]);
				if (!at) continue;
				const auto& g = kGlyph[at - kGlyphChars];
				for (int b = 0; b < 3; ++b)
					if (g[0] & (4 >> b)) Tint(c, x + k * 4 * sc + b * sc, y, sc, 1, { 255, 255, 255 }, alpha * 0.55f);
			}
		}

		// the small canvas scaled up onto the phone's
		void Blit(Canvas& c)
		{
			const auto& sc = m_sc;
			m_row1.resize(std::size_t(sc.W) * sc.s * 4);
			for (int y = 0; y < sc.H; ++y) {
				const auto* src = &m_work.px[std::size_t(y) * sc.W * 4];
				for (int x = 0; x < sc.W; ++x)
					for (int k = 0; k < sc.s; ++k) std::memcpy(&m_row1[(std::size_t(x) * sc.s + k) * 4], src + std::size_t(x) * 4, 4);
				for (int k = 0; k < sc.s; ++k) {
					const int ty = sc.top + y * sc.s + k;
					if (ty < 0 || ty >= c.h) continue;
					std::memcpy(&c.px[(std::size_t(ty) * c.w + sc.ox) * 4], m_row1.data(), m_row1.size());
				}
			}
		}

		void DrawBubble(Canvas& c, Clock::time_point a_now) const
		{
			if (!m_line) return;
			const auto& sc = m_sc;
			const float a = std::clamp(Since(m_lineAt, a_now) / 0.2f, 0.0f, 1.0f);
			const float bf = std::max(11.0f, c.h * 0.024f);
			const int   right = sc.ox + (sc.headX - 13) * sc.s;
			const int   maxW = std::min(int(c.w * 0.56f), right - Pad(c) / 2) - int(bf);
			const auto  lines = Wrap(Tr(m_line), bf, maxW);
			int         tw = 0;
			for (const auto& l : lines) tw = std::max(tw, TextWidth(l.c_str(), bf));
			const int lh = int(bf * 1.35f);
			const int bw = tw + int(bf), bh = int(lines.size()) * lh + int(bf * 0.7f);
			const int x0 = right - bw, y0 = sc.top + (sc.dealerY + 4) * sc.s + int((1 - a) * bf);
			RoundRect(c, x0, y0, bw, bh, int(bf * 0.45f), { 250, 244, 230 }, { 226, 216, 196 }, a);
			Disc(c, float(right + bf * 0.3f), y0 + bh * 0.45f, bf * 0.28f, { 250, 244, 230 }, a);
			Disc(c, float(right + bf * 0.8f), y0 + bh * 0.3f, bf * 0.16f, { 250, 244, 230 }, a);
			for (std::size_t i = 0; i < lines.size(); ++i) {
				Text(c, x0 + int(bf * 0.5f), y0 + int(bf * 0.35f) + int(i) * lh, lines[i].c_str(), bf, kSelText, a);
			}
		}

		void DrawInfo(Canvas& c, int a_y, float f, float t) const
		{
			const int         pad = Pad(c);
			const std::string bal = std::string(Tr("信用币")) + "  " + (m_shown < 0 ? std::string("…") : Group(m_shown));
			Text(c, pad, a_y, bal.c_str(), f, kText);
			std::string right;
			Rgb         col = kDim;
			if (m_phase == Phase::kBet) {
				right = std::string(Tr("本局")) + " " + Group(Stake()) + " / " + Group(R::kRoundCap);
			} else if (!m_revealed) {  // the faces under the glass, live
				char buf[32];
				std::snprintf(buf, sizeof(buf), "%d · %d · %d", Hopping(0, t).face, Hopping(1, t).face, Hopping(2, t).face);
				right = buf;
			} else if (m_refused) {
				right = Tr("未结算");
			} else {
				const long long net = m_roundBack - m_roundStake;
				right = (net > 0 ? "+" : "") + Group(net) + " " + Tr("信用币");
				col = net > 0 ? kGold : net < 0 ? kWarn : kText;
			}
			Text(c, c.w - pad - TextWidth(right.c_str(), f), a_y, right.c_str(), f, col);
		}

		void DrawButtons(Canvas& c, int a_y, int a_h, float f)
		{
			const int   pad = Pad(c), gap = int(c.w * 0.02f);
			const int   bw = (c.w - 2 * pad - 3 * gap) / kButtons;
			const bool  on = m_row == kRows - 1;
			const FRect box = on ? SelBox(SelId(), { pad + m_col * (bw + gap), a_y, bw, a_h }) : FRect{ -1000, 0, 0, 0 };
			const std::string chip = std::string(Tr("筹码")) + " " + std::to_string(R::kChips[m_chip]);
			const char*       labels[kButtons] = { chip.c_str(), Tr("撤回"), Tr("清空"), Tr("摇盅") };
			for (int i = 0; i < kButtons; ++i) Frame(c, pad + i * (bw + gap), a_y, bw, a_h, 1, i == 3 ? kGold : kLine);
			if (on) Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = 0; i < kButtons; ++i) {
				const int  x = pad + i * (bw + gap);
				const bool sel = on && Covered(box, x, a_y, bw, a_h);
				const bool idle = m_phase != Phase::kBet;
				TextCentered(c, x + bw / 2, a_y + a_h / 2 - int(f * 0.62f), labels[i], f, sel ? kSelText : idle ? kDim : i == 3 ? kGold : kText);
			}
		}
	};

	DiceApp& TheApp()
	{
		static DiceApp app;
		return app;
	}
}

namespace Apps
{
	OS::App& DiceApp() { return TheApp(); }

	void DiceSetCredits(long long a_credits)
	{
		std::lock_guard lk(OS::Lock());
		TheApp().SetCredits(a_credits);
	}

	void DiceRefused()
	{
		std::lock_guard lk(OS::Lock());
		TheApp().Refused();
	}

	void DiceForceNext(int a_d1, int a_d2, int a_d3) { TheApp().ForceNext({ a_d1, a_d2, a_d3 }); }

	void DiceSfxDump(const std::string& a_dir) { DiceSfx::Dump(a_dir); }

	void InstallHidden()
	{
		if (Svc::Settings::Get().casino && !OS::Find("dice") && !OS::Apps().empty()) OS::Register(TheApp());
	}

	bool OpenHidden(const std::string& a_id)
	{
		if (a_id != "dice") return false;
		if (!Svc::Settings::Get().casino) {
			auto v = Svc::Settings::Get();
			v.casino = true;
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			OS::Log("dice: installed from SolNet");
		}
		InstallHidden();
		if (auto* app = OS::Find("dice")) OS::Launch(*app);
		return true;
	}
}
