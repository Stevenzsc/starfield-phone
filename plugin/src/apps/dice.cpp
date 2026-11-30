// Dice app (星河骰宝): a simplified Sic Bo table with a dealer. The player picks Big, Small or Any Triple and a stake
// in credits; Enter throws three dice that tumble and bounce over the felt (a small physics run worked out at the
// throw, then played back), faces changing live while they roll, then settle on the result. The dealer stands behind
// the table and says a line now and then (her art: tools/make_dice_dealer.py -> apps/dice_dealer.h).
//
// Hidden until the player follows the casino link in a SolNet forum thread (Apps::OpenHidden("dice")); Settings keeps
// it installed (ini casino=1).
//
// Credits never change here: the game side reads them ("dice:credits" feed -> Apps::DiceSetCredits) and settles a
// round once, at the throw ("dice:bet:<stake>:<payout>" -> Stats::DiceBet). The result is drawn when the throw is,
// so putting the phone away mid-roll changes nothing. A stake above the balance is refused here and again there.
//
// Performance: the UI is drawn on the CPU. The room, the dealer and the felt are drawn once into a cached strip
// (again only when her expression or the layout changes); Seq() only changes while something moves (dice, a speech
// bubble appearing, the result popping in), so an idle table costs nothing.
// This file does not use CommonLibSF.

#include "apps/apps.h"
#include "apps/dice_dealer.h"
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
#include <vector>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using Clock = std::chrono::steady_clock;

	constexpr float kPi = 3.14159265f;

	// ---- rules ----
	enum Bet
	{
		kBig,
		kSmall,
		kTriple,
		kBetCount
	};
	constexpr const char* kBetName[kBetCount] = { "大", "小", "豹子" };
	constexpr const char* kBetSub[kBetCount] = { "11-17 · 1:1", "4-10 · 1:1", "30:1" };
	constexpr int         kTriplePay = 30;
	constexpr int         kStakes[] = { 10, 50, 100, 500, 1000, 5000, 10000 };
	constexpr int         kStakeCount = int(std::size(kStakes));

	using Dice = std::array<int, 3>;

	bool IsTriple(const Dice& d) { return d[0] == d[1] && d[1] == d[2]; }
	int  Sum(const Dice& d) { return d[0] + d[1] + d[2]; }

	// what the stake brings back (stake + winnings), 0 when lost; Big / Small lose on any triple
	long long Payout(Bet a_bet, long long a_stake, const Dice& d)
	{
		if (a_bet == kTriple) return IsTriple(d) ? a_stake * (kTriplePay + 1) : 0;
		if (IsTriple(d)) return 0;
		return (a_bet == kBig) == (Sum(d) >= 11) ? a_stake * 2 : 0;
	}

	// ---- the dealer's lines (Chinese source text; English in lang.cpp) ----
	enum Face
	{
		kNeutral,
		kHappy,
		kWorried
	};
	struct Line
	{
		const char* zh;
		Face        face;
	};
	constexpr Line kHello[] = { { "哟，又来找我了？是想我，还是想赢钱？", kHappy }, { "坐近点，我又不咬人……除非你押错。", kHappy },
		{ "今晚手气好不好，先让姐姐看看你的眼睛。", kNeutral } };
	constexpr Line kChat[] = { { "你盯着骰子看，还是盯着我看？", kHappy }, { "筹码放稳点，手别抖，我看着呢。", kNeutral },
		{ "这三颗骰子跟了我十年，比男人靠谱。", kNeutral }, { "押大还是押小？别让我等太久。", kNeutral },
		{ "从新亚特兰蒂斯到阿基拉城，没人比我摇得更稳。", kHappy }, { "在星海里漂久了，总要赌一把运气。", kNeutral } };
	constexpr Line kShake[] = { { "屏住呼吸……我摇得可温柔了。", kHappy }, { "开了哦，别眨眼。", kNeutral }, { "想看点数？求我呀。", kHappy } };
	constexpr Line kWin[] = { { "赢了？今天的你，有点迷人。", kHappy }, { "运气这么好，是不是偷偷许愿了？", kNeutral },
		{ "拿去吧，别说我没疼你。", kHappy } };
	constexpr Line kLose[] = { { "输了也别哭，姐姐替你保管着。", kHappy }, { "信用币我收下了，心意也收下了。", kHappy },
		{ "再来一把？我知道你舍不得走。", kNeutral } };
	constexpr Line kTripleLine{ "豹子！连骰子都为我神魂颠倒。", kHappy };
	constexpr Line kTripleWin{ "押中豹子……算你狠，我心跳都乱了。", kWorried };
	constexpr Line kBroke{ "信用币不够哦，先去接几单活吧。", kWorried };
	constexpr Line kReading{ "稍等，我先看看你的账户。", kNeutral };
	constexpr Line kRefused{ "账上的信用币对不上，这把不算。", kWorried };

	// ---- the dice run: worked out at the throw, played back by time ----
	constexpr float kDt = 1.0f / 60.0f;
	constexpr int   kMaxSteps = 300;    // 5 s at most
	constexpr float kDepth = 0.62f;     // felt depth in felt widths
	constexpr float kHalf = 0.055f;     // half a die side in felt widths (at the back row)
	constexpr float kReveal = 0.35f;    // s from the dice stopping to the result
	constexpr float kRim = kHalf * 1.2f;  // closest a die's centre gets to the felt's edge

	struct Pose
	{
		float         x, y, z, yaw, roll;  // felt units; roll: 0..pi/2 into the next quarter turn
		std::uint8_t  flip;                // quarter turns made so far (index into the face sequence)
	};

	std::string Group(long long a_v)
	{
		std::string s = std::to_string(a_v < 0 ? -a_v : a_v);
		for (int i = int(s.size()) - 3; i > 0; i -= 3) s.insert(std::size_t(i), ",");
		return a_v < 0 ? "-" + s : s;
	}

	class DiceApp final : public OS::App
	{
	public:
		DiceApp() : App({ "dice", "星河骰宝", "骰", 0xE7FC, 0.15f }) {}  // Game icon

		void Wants(std::vector<std::string>& a_out) const override { a_out.emplace_back("dice:credits"); }

		void OnOpen() override
		{
			const auto now = Clock::now();
			m_rng.seed(std::uint32_t(now.time_since_epoch().count()));
			if (m_state == State::kIdle) Say(kHello[Pick(std::size(kHello))], now);
			m_nextChat = now + std::chrono::seconds(16);
		}

		bool OnKey(OS::Key a_key) override
		{
			const auto now = Clock::now();
			switch (a_key) {
			case OS::Key::kLeft:
			case OS::Key::kRight:
				m_bet = Bet((m_bet + (a_key == OS::Key::kRight ? 1 : kBetCount - 1)) % kBetCount);
				return true;
			case OS::Key::kUp:
			case OS::Key::kDown:
				m_stake = std::clamp(m_stake + (a_key == OS::Key::kUp ? 1 : -1), 0, kStakeCount - 1);
				return true;
			case OS::Key::kEnter: Throw(now); return true;
			default: return false;  // Back: the system closes the app (a round in flight is settled already)
			}
		}

		unsigned Seq() const override
		{
			const auto now = Clock::now();
			m_self->Update(now);
			return m_seq + (Moving(now) ? unsigned(std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() / 16) : 0u);
		}

		void Draw(Canvas& c, int a_top) override
		{
			const auto  now = Clock::now();
			Update(now);
			const float H = float(c.h);
			const int   pad = Pad(c);
			const float f = std::max(12.0f, H * 0.032f);
			const int   bottom = Prompts(c, { { "←→", Tr("押注") }, { "↑↓", Tr("金额") }, { "Enter", Tr("摇骰子") }, { Tr("退格"), Tr("返回") } });
			// rows from the bottom up: stake, bets, history, result; the room and the felt share what is left
			const int amountY = bottom - int(H * 0.062f);
			const int betsY = amountY - int(H * 0.105f);
			const int histY = betsY - int(H * 0.048f);
			const int resY = histY - int(H * 0.058f);
			const int feltB = resY - int(H * 0.008f);
			const int tableY = a_top + int((feltB - a_top) * 0.53f);
			BuildStage(c, a_top, tableY, feltB);
			for (int y = std::max(0, a_top); y < feltB && y < c.h; ++y) {
				std::memcpy(&c.px[std::size_t(y) * c.w * 4], &m_stage[std::size_t(y - a_top) * c.w * 4], std::size_t(c.w) * 4);
			}
			// title and balance on the wall
			Text(c, pad, a_top + int(H * 0.012f), Tr("星河骰宝"), f * 0.95f, kGold);
			const std::string bal = m_shown < 0 ? std::string("…") : Group(m_shown) + " " + Tr("信用币");
			Text(c, c.w - pad - TextWidth(bal.c_str(), f * 0.85f), a_top + int(H * 0.014f), bal.c_str(), f * 0.85f, kText);
			DrawBubble(c, now, a_top, tableY);
			DrawDice(c, now, tableY, feltB);
			DrawResult(c, now, resY, histY, f);
			DrawHistory(c, histY, f);
			DrawBets(c, betsY, amountY, f);
			DrawStake(c, amountY, bottom, f);
		}

		// game side (Apps::DiceSetCredits), OS lock held
		void SetCredits(long long a_v)
		{
			m_credits = a_v;
			if (m_state != State::kIdle) return;  // the shown balance waits for the result
			if (m_shown != a_v) {
				m_shown = a_v;
				++m_seq;
				OS::Invalidate();
			}
		}
		void Refused() { m_refused = true; }

	private:
		enum class State
		{
			kIdle,
			kRolling
		};

		DiceApp* const m_self = this;  // Seq() is const but runs the timers (OS lock held)
		std::mt19937   m_rng{ 1 };
		unsigned       m_seq = 0;
		State          m_state = State::kIdle;
		Bet            m_bet = kBig;
		int            m_stake = 2;  // index into kStakes
		long long      m_credits = -1, m_shown = -1;
		bool           m_refused = false;
		// the round
		Dice                           m_dice{ 4, 5, 6 };
		std::array<std::vector<int>, 3> m_faces;  // face sequence per die (one entry per quarter turn, then the result)
		std::vector<std::array<Pose, 3>> m_path;
		Clock::time_point              m_throwAt{}, m_resultAt{};
		long long                      m_roundStake = 0, m_roundPayout = 0;
		Bet                            m_roundBet = kBig;
		bool                           m_hasResult = false;
		std::deque<int>                m_history;  // sums, newest first (triples as -sum)
		// the dealer
		const char*       m_line = nullptr;
		Face              m_face = kNeutral;
		Clock::time_point m_lineAt{}, m_lineUntil{}, m_nextChat{};
		// cached room + dealer + felt
		std::vector<std::uint8_t> m_stage;
		int                       m_stageKey[6]{};
		std::vector<std::uint8_t> m_sprite;  // the dealer at the stage's scale: RGBA, alpha 0 / 255
		int                       m_spriteW = 0, m_spriteH = 0, m_spriteFace = -1;
		float                     m_spriteScale = 0;

		std::size_t Pick(std::size_t a_n) { return std::uniform_int_distribution<std::size_t>(0, a_n - 1)(m_rng); }

		void Say(const Line& a_line, Clock::time_point a_now)
		{
			m_line = a_line.zh;
			m_face = a_line.face;
			m_lineAt = a_now;
			m_lineUntil = a_now + std::chrono::milliseconds(2600 + 90 * int(std::strlen(a_line.zh) / 3));
			m_nextChat = m_lineUntil + std::chrono::seconds(12 + int(Pick(10)));
			++m_seq;
		}

		float RunSeconds() const { return float(m_path.size()) * kDt; }

		bool Moving(Clock::time_point a_now) const
		{
			const float sinceLine = std::chrono::duration<float>(a_now - m_lineAt).count();
			const float sinceResult = std::chrono::duration<float>(a_now - m_resultAt).count();
			return m_state == State::kRolling || (m_line && sinceLine < 0.25f) || (m_hasResult && sinceResult < 0.5f);
		}

		// timers: the end of a round, the bubble going away, small talk
		void Update(Clock::time_point a_now)
		{
			if (m_state == State::kRolling && std::chrono::duration<float>(a_now - m_throwAt).count() >= RunSeconds() + kReveal) {
				m_state = State::kIdle;
				m_hasResult = true;
				m_resultAt = a_now;
				const int s = Sum(m_dice);
				m_history.push_front(IsTriple(m_dice) ? -s : s);
				if (m_history.size() > 12) m_history.pop_back();
				if (m_refused) {
					m_roundPayout = 0;
					m_shown = m_credits;
					Say(kRefused, a_now);
				} else {
					m_shown = std::max<long long>(0, m_shown) + m_roundPayout;
					if (m_roundBet == kTriple && m_roundPayout > 0) Say(kTripleWin, a_now);
					else if (IsTriple(m_dice)) Say(kTripleLine, a_now);
					else Say(m_roundPayout > 0 ? kWin[Pick(std::size(kWin))] : kLose[Pick(std::size(kLose))], a_now);
				}
				++m_seq;
			}
			if (m_line && a_now >= m_lineUntil) {
				m_line = nullptr;
				m_face = kNeutral;
				++m_seq;
			}
			if (!m_line && m_state == State::kIdle && a_now >= m_nextChat) Say(kChat[Pick(std::size(kChat))], a_now);
		}

		void Throw(Clock::time_point a_now)
		{
			if (m_state == State::kRolling) return;
			if (m_credits < 0) return Say(kReading, a_now);
			const long long stake = kStakes[m_stake];
			if (stake > m_credits) return Say(kBroke, a_now);
			std::uniform_int_distribution<int> d6(1, 6);
			m_dice = { d6(m_rng), d6(m_rng), d6(m_rng) };
			m_roundStake = stake;
			m_roundBet = m_bet;
			m_roundPayout = Payout(m_bet, stake, m_dice);
			m_refused = false;
			char cmd[64];
			std::snprintf(cmd, sizeof(cmd), "dice:bet:%lld:%lld", stake, m_roundPayout);
			OS::Send(cmd);
			m_shown = m_credits - stake;
			Simulate();
			m_state = State::kRolling;
			m_hasResult = false;
			m_throwAt = a_now;
			Say(kShake[Pick(std::size(kShake))], a_now);
		}

		// the throw: three dice leave the dealer's hand, bounce on the felt and off its rim and each other, and roll
		// to a stop. Each quarter turn shows the next face; the sequence is built backwards from the result, every
		// step to a neighbouring face (never the opposite one), so the last face is the drawn number.
		void Simulate()
		{
			std::uniform_real_distribution<float> u(0.0f, 1.0f);
			struct Body
			{
				float x, y, z, vx, vy, vz, yaw, roll;
				int   flips;
				bool  still;
			};
			std::array<Body, 3> b{};
			for (int i = 0; i < 3; ++i) {
				const float a = (-0.35f + 0.35f * i) + (u(m_rng) - 0.5f) * 0.25f;  // spread of directions
				const float sp = 0.85f + u(m_rng) * 0.35f;
				b[i] = { 0.38f + 0.12f * i + (u(m_rng) - 0.5f) * 0.05f, 0.09f + u(m_rng) * 0.03f, 0.28f + u(m_rng) * 0.08f,
					std::sin(a) * sp, std::cos(a) * sp * 0.75f, 0.25f + u(m_rng) * 0.2f, a, u(m_rng) * 1.2f, 0, false };
			}
			m_path.clear();
			int settled = 0;
			for (int step = 0; step < kMaxSteps && settled < 12; ++step) {
				for (auto& d : b) {
					if (d.still) continue;
					d.vz -= 3.2f * kDt;
					d.x += d.vx * kDt;
					d.y += d.vy * kDt;
					d.z += d.vz * kDt;
					if (d.z <= 0) {  // bounce: loses height and some speed
						d.z = 0;
						if (d.vz < -0.08f) {
							d.vz = -d.vz * 0.42f;
							d.vx *= 0.82f;
							d.vy *= 0.82f;
						} else {
							d.vz = 0;
						}
					}
					// the rim: bounce only when moving into it
					if ((d.x < kRim && d.vx < 0) || (d.x > 1 - kRim && d.vx > 0)) d.vx = -d.vx * 0.6f;
					if ((d.y < kRim && d.vy < 0) || (d.y > kDepth - kRim && d.vy > 0)) d.vy = -d.vy * 0.6f;
					d.x = std::clamp(d.x, kRim, 1 - kRim);
					d.y = std::clamp(d.y, kRim, kDepth - kRim);
					float sp = std::hypot(d.vx, d.vy);
					if (d.z == 0 && sp > 0) {  // rolling friction
						const float k = std::max(0.0f, sp - 0.9f * kDt) / sp;
						d.vx *= k, d.vy *= k, sp *= k;
					}
					if (sp > 0.02f) {
						d.yaw += std::remainder(std::atan2(d.vx, d.vy) - d.yaw, 2 * kPi) * std::min(1.0f, 10 * kDt);
						d.roll += sp / kHalf * 0.5f * kDt;  // a rolling cube turns ~ speed / half side
					} else if (d.z == 0) {
						d.vx = d.vy = 0;
						const float target = d.roll > kPi / 4 ? kPi / 2 : 0.0f;  // tip over or fall back
						d.roll += (target - d.roll) * std::min(1.0f, 14 * kDt);
						if (std::abs(target - d.roll) < 0.01f) {
							d.roll = 0;
							if (target > 0) ++d.flips;
							d.still = true;
						}
					}
					while (d.roll >= kPi / 2) d.roll -= kPi / 2, ++d.flips;
				}
				for (int i = 0; i < 3; ++i) {  // dice knock each other apart
					for (int j = i + 1; j < 3; ++j) {
						auto&       p = b[i];
						auto&       q = b[j];
						const float dx = q.x - p.x, dy = q.y - p.y, dist = std::hypot(dx, dy), min = kHalf * 2.3f;
						if (dist >= min || dist <= 1e-5f || std::abs(p.z - q.z) > kHalf * 2) continue;
						const float nx = dx / dist, ny = dy / dist, push = (min - dist) * 0.5f;
						p.x -= nx * push, p.y -= ny * push, q.x += nx * push, q.y += ny * push;
						const float rel = (q.vx - p.vx) * nx + (q.vy - p.vy) * ny;
						if (rel < 0) {
							const float j2 = -rel * 0.85f;
							p.vx -= nx * j2, p.vy -= ny * j2, q.vx += nx * j2, q.vy += ny * j2;
							p.still = q.still = false;
						}
						for (auto* e : { &p, &q }) e->x = std::clamp(e->x, kRim, 1 - kRim), e->y = std::clamp(e->y, kRim, kDepth - kRim);
					}
				}
				std::array<Pose, 3> pose{};
				for (int i = 0; i < 3; ++i) pose[i] = { b[i].x, b[i].y, b[i].z, b[i].yaw, b[i].roll, std::uint8_t(std::min(b[i].flips, 255)) };
				m_path.push_back(pose);
				settled = (b[0].still && b[1].still && b[2].still) ? settled + 1 : 0;
			}
			// faces: backwards from the result, each quarter turn to a neighbour
			for (int i = 0; i < 3; ++i) {
				const int n = std::min(b[i].flips, 255);
				auto&     seq = m_faces[std::size_t(i)];
				seq.assign(std::size_t(n) + 1, m_dice[std::size_t(i)]);
				for (int k = n; k > 0; --k) {
					int prev;
					do prev = int(Pick(6)) + 1;
					while (prev == seq[std::size_t(k)] || prev == 7 - seq[std::size_t(k)]);
					seq[std::size_t(k - 1)] = prev;
				}
				// the last pose shows the result with no turn left, on the felt (also when the run hit kMaxSteps)
				m_path.back()[std::size_t(i)].roll = 0;
				m_path.back()[std::size_t(i)].z = 0;
				m_path.back()[std::size_t(i)].flip = std::uint8_t(n);
			}
		}

		// the pose of each die now (the last one once the run is over)
		const std::array<Pose, 3>* PoseAt(Clock::time_point a_now) const
		{
			if (m_path.empty()) return nullptr;
			const int i = int(std::chrono::duration<float>(a_now - m_throwAt).count() / kDt);
			return &m_path[std::size_t(std::clamp(i, 0, int(m_path.size()) - 1))];
		}

		int FaceOf(int a_die, int a_flip, int a_ahead = 0) const
		{
			const auto& seq = m_faces[std::size_t(a_die)];
			if (seq.empty()) return m_dice[std::size_t(a_die)];
			return seq[std::size_t(std::clamp(a_flip + a_ahead, 0, int(seq.size()) - 1))];
		}

		// ---- the cached stage: the room, the dealer, the felt ----
		void BuildSprite(float a_scale)
		{
			if (m_spriteFace == int(m_face) && m_spriteScale == a_scale) return;
			m_spriteFace = int(m_face);
			m_spriteScale = a_scale;
			std::vector<std::uint8_t> src(std::size_t(DiceArt::kW) * DiceArt::kH);
			const auto* rle = DiceArt::kRle[int(m_face)];
			for (std::size_t i = 0, o = 0; i + 1 < DiceArt::kRleSize[int(m_face)] && o < src.size(); i += 2) {
				const std::size_t n = std::min<std::size_t>(rle[i], src.size() - o);
				std::memset(&src[o], rle[i + 1], n);
				o += n;
			}
			m_spriteW = std::max(1, int(DiceArt::kW * a_scale));
			m_spriteH = std::max(1, int(DiceArt::kH * a_scale));
			m_sprite.assign(std::size_t(m_spriteW) * m_spriteH * 4, 0);
			for (int y = 0; y < m_spriteH; ++y) {
				const int sy = std::min(DiceArt::kH - 1, int(y / a_scale));
				for (int x = 0; x < m_spriteW; ++x) {
					const int i = src[std::size_t(sy) * DiceArt::kW + std::min(DiceArt::kW - 1, int(x / a_scale))];
					if (!i) continue;
					auto* p = &m_sprite[(std::size_t(y) * m_spriteW + x) * 4];
					p[0] = DiceArt::kPalette[i][0], p[1] = DiceArt::kPalette[i][1], p[2] = DiceArt::kPalette[i][2], p[3] = 255;
				}
			}
		}

		void BuildStage(const Canvas& a_c, int a_top, int a_table, int a_felt)
		{
			const int key[6] = { a_c.w, a_top, a_table, a_felt, int(m_face), Svc::Settings::Get().language };  // the felt has text
			if (!m_stage.empty() && std::equal(key, key + 6, m_stageKey)) return;
			std::copy(key, key + 6, m_stageKey);
			Canvas s;
			s.Resize(a_c.w, std::max(1, a_felt - a_top));
			const int W = s.w, tableY = a_table - a_top;
			// the room: a dark wall with a warm lamp behind the dealer
			for (int y = 0; y < s.h; ++y) {
				const Rgb row = Mix({ 18, 13, 24 }, { 40, 24, 38 }, float(y) / std::max(1, tableY));
				for (int x = 0; x < W; ++x) {
					auto* p = &s.px[(std::size_t(y) * W + x) * 4];
					p[0] = row.r, p[1] = row.g, p[2] = row.b, p[3] = 255;
				}
			}
			const float cx = W * 0.3f;
			Disc(s, cx, tableY * 0.45f, tableY * 0.62f, { 120, 70, 50 }, 0.16f);
			Disc(s, cx, tableY * 0.45f, tableY * 0.38f, { 170, 110, 70 }, 0.12f);
			Rect(s, 0, tableY - int(s.h * 0.02f), W, 1, kGold, 0.25f);  // wainscot
			// the dealer behind the table: head near the top, waist at the table
			const float scale = std::max(0.5f, tableY * 0.98f / 118.0f);
			BuildSprite(scale);
			const int dx = int(cx) - m_spriteW / 2, dy = tableY - int(118 * scale) + std::max(2, int(s.h * 0.02f));
			for (int y = 0; y < m_spriteH; ++y) {
				const int ty = dy + y;
				if (ty < 0 || ty >= tableY) continue;
				for (int x = 0; x < m_spriteW; ++x) {
					const auto* p = &m_sprite[(std::size_t(y) * m_spriteW + x) * 4];
					const int   tx = dx + x;
					if (!p[3] || tx < 0 || tx >= W) continue;
					std::memcpy(&s.px[(std::size_t(ty) * W + tx) * 4], p, 4);
				}
			}
			// the felt: a trapezoid seen from the player's side, a dark rim, a gold edge
			const int feltH = s.h - tableY;
			for (int y = tableY; y < s.h; ++y) {
				const float t = float(y - tableY) / std::max(1, feltH);
				const int   half = int(W * (0.40f + 0.08f * t));
				const Rgb   col = Mix({ 18, 82, 68 }, { 10, 52, 44 }, t);
				for (int x = std::max(0, W / 2 - half); x < std::min(W, W / 2 + half); ++x) {
					const float e = std::abs(x - W / 2.0f) / half;  // darker towards the sides
					const Rgb   c = Mix(col, { 6, 30, 26 }, std::max(0.0f, e - 0.6f) * 1.5f);
					auto*       p = &s.px[(std::size_t(y) * W + x) * 4];
					p[0] = c.r, p[1] = c.g, p[2] = c.b, p[3] = 255;
				}
			}
			const int rim = std::max(3, int(s.h * 0.018f));
			Rect(s, W / 2 - int(W * 0.40f), tableY, int(W * 0.80f), rim, { 52, 30, 22 });
			Rect(s, W / 2 - int(W * 0.40f), tableY + rim, int(W * 0.80f), 1, kGold, 0.8f);
			const float lf = std::max(10.0f, feltH * 0.16f);
			TextCentered(s, W / 2, tableY + int(feltH * 0.5f) - int(lf * 0.6f), Tr("大 · 小 · 豹子"), lf, { 140, 200, 170 }, 0.13f);
			m_stage = std::move(s.px);
		}

		// felt units -> screen
		void Project(int a_w, int a_table, int a_felt, float a_x, float a_y, float a_z, float& a_sx, float& a_sy, float& a_scale) const
		{
			const float t = std::clamp(a_y / kDepth, 0.0f, 1.0f);
			const float half = a_w * (0.40f + 0.08f * t) * 0.92f;
			a_scale = 0.82f + 0.3f * t;
			const float top = a_table + (a_felt - a_table) * 0.08f, bottom = a_felt - (a_felt - a_table) * 0.06f;
			a_sx = a_w / 2.0f + (a_x - 0.5f) * 2 * half;
			a_sy = top + t * (bottom - top) - a_z * a_w * 0.9f;
		}

		// one die seen from above, rolling along its yaw: the top face shrinks as the next one comes up from behind
		static void DrawDie(Canvas& c, float a_cx, float a_cy, float a_side, float a_yaw, float a_roll, int a_top, int a_next)
		{
			static constexpr float kPips[7][6][2] = {
				{}, { { 0, 0 } }, { { -0.25f, -0.25f }, { 0.25f, 0.25f } }, { { -0.25f, -0.25f }, { 0, 0 }, { 0.25f, 0.25f } },
				{ { -0.25f, -0.25f }, { 0.25f, -0.25f }, { -0.25f, 0.25f }, { 0.25f, 0.25f } },
				{ { -0.25f, -0.25f }, { 0.25f, -0.25f }, { 0, 0 }, { -0.25f, 0.25f }, { 0.25f, 0.25f } },
				{ { -0.25f, -0.27f }, { 0.25f, -0.27f }, { -0.25f, 0 }, { 0.25f, 0 }, { -0.25f, 0.27f }, { 0.25f, 0.27f } },
			};
			const float sn = std::sin(a_roll), cs = std::cos(a_roll);
			const float wTop = a_side * cs, wNext = a_side * sn, w = wTop + wNext;  // projected widths along the roll
			const float ca = std::cos(a_yaw), sa = std::sin(a_yaw);
			const float rad = a_side * 0.17f;
			const int   reach = int(std::ceil(std::max(w, a_side) * 0.75f)) + 2;
			for (int py = int(a_cy) - reach; py <= int(a_cy) + reach; ++py) {
				if (py < c.clipY0 || py >= c.h || py >= c.clipY1) continue;
				for (int px = int(a_cx) - reach; px <= int(a_cx) + reach; ++px) {
					if (px < 0 || px >= c.w) continue;
					const float dx = px + 0.5f - a_cx, dy = py + 0.5f - a_cy;
					const float u = dx * sa + dy * ca;   // along the roll (forward = +u)
					const float v = dx * ca - dy * sa;   // across
					// rounded box w x side
					const float qx = std::abs(u) - (w / 2 - rad), qy = std::abs(v) - (a_side / 2 - rad);
					const float d = std::hypot(std::max(qx, 0.0f), std::max(qy, 0.0f)) + std::min(std::max(qx, qy), 0.0f) - rad;
					const float cover = std::clamp(0.5f - d, 0.0f, 1.0f);
					if (cover <= 0) continue;
					// which face: the next one comes up at the back (-u side)
					const float back = -w / 2;
					const bool  onNext = u < back + wNext;
					const float fw = onNext ? std::max(wNext, 0.001f) : std::max(wTop, 0.001f);
					const float fu = onNext ? (u - back) / fw - 0.5f : (u - back - wNext) / fw - 0.5f;
					const float fv = v / a_side;
					const int   face = onNext ? a_next : a_top;
					const float light = onNext ? 0.55f + 0.45f * sn : 0.6f + 0.4f * cs;
					Rgb col = Mix({ 70, 64, 58 }, { 246, 242, 232 }, light);
					if (d > -std::max(1.5f, a_side * 0.06f)) col = Mix(col, { 150, 144, 134 }, 0.5f);  // bevel
					// pips (1 and 4 red, as on Chinese dice)
					float best = 1e9f;
					for (int k = 0; k < face; ++k) {
						const float ex = (fu - kPips[face][k][0]) * fw, ey = (fv - kPips[face][k][1]) * a_side;  // in pixels
						best = std::min(best, std::hypot(ex, ey));
					}
					const float pr = a_side * (face == 1 ? 0.15f : 0.085f);
					const float pip = std::clamp(pr - best + 0.5f, 0.0f, 1.0f);
					if (pip > 0) col = Mix(col, face == 1 || face == 4 ? Rgb{ 196, 32, 40 } : Rgb{ 28, 28, 34 }, pip * light);
					c.Blend(px, py, col, cover);
				}
			}
		}

		void DrawDice(Canvas& c, Clock::time_point a_now, int a_table, int a_felt)
		{
			const auto* poses = PoseAt(a_now);
			if (!poses) return;
			// back to front
			std::array<int, 3> order{ 0, 1, 2 };
			std::sort(order.begin(), order.end(), [&](int a, int b) { return (*poses)[std::size_t(a)].y < (*poses)[std::size_t(b)].y; });
			for (const int i : order) {
				const Pose& p = (*poses)[std::size_t(i)];
				float       sx, sy, k, gx, gy, gk;
				Project(c.w, a_table, a_felt, p.x, p.y, p.z, sx, sy, k);
				Project(c.w, a_table, a_felt, p.x, p.y, 0, gx, gy, gk);
				const float side = kHalf * 2 * c.w * 0.8f * k;
				const float lift = std::clamp(p.z * 4, 0.0f, 1.0f);
				Disc(c, gx + side * 0.08f, gy + side * 0.12f, side * (0.62f - 0.12f * lift), { 0, 0, 0 }, 0.35f * (1 - 0.6f * lift));
				DrawDie(c, sx, sy, side, p.yaw, p.roll, FaceOf(i, p.flip), FaceOf(i, p.flip, 1));
			}
		}

		void DrawBubble(Canvas& c, Clock::time_point a_now, int a_top, int a_table)
		{
			if (!m_line) return;
			const float H = float(c.h);
			const float t = std::clamp(std::chrono::duration<float>(a_now - m_lineAt).count() / 0.2f, 0.0f, 1.0f);
			const float bf = std::max(11.0f, H * 0.026f);
			const int   x0 = int(c.w * 0.52f), maxW = c.w - x0 - Pad(c) - int(bf);
			const auto  lines = Wrap(Tr(m_line), bf, maxW);
			const int   lh = int(bf * 1.35f);
			const int   bw = maxW + int(bf), bh = int(lines.size()) * lh + int(bf * 0.8f);
			const int   y0 = a_top + int((a_table - a_top) * 0.16f) + int((1 - t) * bf);
			RoundRect(c, x0, y0, bw, bh, int(bf * 0.5f), kText, { 214, 210, 200 }, t);
			Disc(c, x0 - bf * 0.35f, y0 + bh * 0.62f, bf * 0.32f, kText, t);  // tail towards her
			Disc(c, x0 - bf * 0.95f, y0 + bh * 0.78f, bf * 0.18f, kText, t);
			for (std::size_t i = 0; i < lines.size(); ++i) {
				Text(c, x0 + int(bf * 0.5f), y0 + int(bf * 0.4f) + int(i) * lh, lines[i].c_str(), bf, kSelText, t);
			}
		}

		void DrawResult(Canvas& c, Clock::time_point a_now, int a_y, int a_bottom, float f)
		{
			const int pad = Pad(c);
			const int ty = a_y + (a_bottom - a_y) / 2 - int(f * 0.62f);
			const auto* poses = PoseAt(a_now);
			if (!poses) {
				TextCentered(c, c.w / 2, ty, Tr("押大小，赢信用币"), f * 0.9f, kDim);
				return;
			}
			// the faces up right now: live while the dice roll
			Dice up{};
			for (int i = 0; i < 3; ++i) {
				const Pose& p = (*poses)[std::size_t(i)];
				up[std::size_t(i)] = FaceOf(i, p.flip, p.roll > kPi / 4 ? 1 : 0);
			}
			char buf[64];
			std::snprintf(buf, sizeof(buf), "%d · %d · %d  =  %d", up[0], up[1], up[2], Sum(up));
			const bool done = m_state == State::kIdle && m_hasResult;
			std::string left = buf;
			if (done) left += std::string("  ") + Tr(IsTriple(m_dice) ? "豹子" : Sum(m_dice) >= 11 ? "大" : "小");
			Text(c, pad, ty, left.c_str(), f, done ? kText : kDim);
			if (!done) return;
			// the payout pops in
			const float pop = Spring(std::chrono::duration<float>(a_now - m_resultAt).count() / 0.4f);
			const long long net = m_roundPayout - m_roundStake;
			std::string pay = m_refused ? std::string(Tr("未结算")) : (net >= 0 ? "+" : "") + Group(net) + " " + Tr("信用币");
			const float pf = f * (1.0f + 0.25f * (1 - pop));
			Text(c, c.w - pad - TextWidth(pay.c_str(), pf), ty - int((pf - f) * 0.5f), pay.c_str(), pf, m_refused ? kDim : net > 0 ? kGold : kWarn, std::max(0.2f, pop));
		}

		void DrawHistory(Canvas& c, int a_y, float f)
		{
			if (m_history.empty()) return;
			const int   pad = Pad(c);
			const float hf = f * 0.72f;
			const int   cell = int(hf * 1.9f);
			Text(c, pad, a_y + int(hf * 0.1f), Tr("路单"), hf, kDim);
			int x = pad + TextWidth(Tr("路单"), hf) + int(hf * 0.8f);
			for (const int h : m_history) {
				if (x + cell > c.w - pad) break;
				const bool triple = h < 0;
				const int  s = triple ? -h : h;
				const Rgb  col = triple ? kGold : s >= 11 ? kStripe[0] : kStripe[3];
				Rect(c, x, a_y, cell - 4, int(hf * 1.5f), col, 0.85f);
				char n[4];
				std::snprintf(n, sizeof(n), "%d", s);
				TextCentered(c, x + (cell - 4) / 2, a_y + int(hf * 0.18f), n, hf, triple ? kSelText : kText);
				x += cell;
			}
		}

		void DrawBets(Canvas& c, int a_y, int a_bottom, float f)
		{
			const int pad = Pad(c);
			const int gap = int(c.w * 0.025f);
			const int bw = (c.w - 2 * pad - 2 * gap) / 3, bh = a_bottom - a_y - int(c.h * 0.012f);
			const FRect box = SelBox(SelId(), { pad + m_bet * (bw + gap), a_y, bw, bh });
			for (int i = 0; i < kBetCount; ++i) {
				const int x = pad + i * (bw + gap);
				Frame(c, x, a_y, bw, bh, 1, kLine);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			for (int i = 0; i < kBetCount; ++i) {
				const int  x = pad + i * (bw + gap);
				const bool sel = Covered(box, x, a_y, bw, bh);
				TextCentered(c, x + bw / 2, a_y + int(bh * 0.14f), Tr(kBetName[i]), f * 1.15f, sel ? kSelText : kText);
				TextCentered(c, x + bw / 2, a_y + int(bh * 0.6f), kBetSub[i], f * 0.66f, sel ? kSelText : kDim);
			}
		}

		void DrawStake(Canvas& c, int a_y, int a_bottom, float f)
		{
			const long long stake = kStakes[m_stake];
			const bool      afford = m_credits >= stake;
			const std::string s = "‹  " + Group(stake) + " " + Tr("信用币") + "  ›";
			const int ty = a_y + (a_bottom - a_y) / 2 - int(f * 0.7f);
			TextCentered(c, c.w / 2, ty, s.c_str(), f * 1.05f, afford ? kText : kDim);
			if (!afford && m_credits >= 0) {
				const std::string note = Tr("余额不足");
				Text(c, c.w - Pad(c) - TextWidth(note.c_str(), f * 0.7f), ty + int(f * 0.25f), note.c_str(), f * 0.7f, kWarn);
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
