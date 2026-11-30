// The dice app's sounds (see apps/dice_sfx.h): a tiny synthesizer and the recipes.

#include "apps/dice_sfx.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace
{
	constexpr float kR = float(Sfx::kRate);
	constexpr float kTau = 6.28318531f;

	// pitch of a note: semitones from A4 (440 Hz)
	float Hz(int a_semis) { return 440.0f * std::pow(2.0f, a_semis / 12.0f); }
	// note names used here
	constexpr int G2 = -26, C3 = -21, D3 = -19, G3 = -14, A3 = -12, C4 = -9, D4 = -7, F4 = -4, Fs4 = -3, G4 = -2, A4 = 0, B4 = 2;
	constexpr int D5 = 5, E5 = 7, Fs5 = 9, G5 = 10, A5 = 12, B5 = 14, C6 = 15, D6 = 17, E6 = 19, Fs6 = 21, G6 = 22, A6 = 24;
	constexpr int C7 = 27, D7 = 29, E7 = 31, Fs7 = 33, A7 = 36, D8 = 41;

	struct Rng  // xorshift32: the same sound every time for the cached ones
	{
		std::uint32_t s;
		explicit Rng(std::uint32_t a_seed) : s(a_seed | 1u) {}  // xorshift stays at 0 from 0
		float         Next() { return (s ^= s << 13, s ^= s >> 17, s ^= s << 5, float(s & 0xFFFFFF) / float(0x1000000)); }
		float         Signed() { return Next() * 2.0f - 1.0f; }
	};

	struct Track
	{
		std::vector<float> s;
		explicit Track(float a_seconds) : s(std::size_t(a_seconds * kR) + 1, 0.0f) {}
		void Add(int a_i, float a_v)
		{
			if (a_i >= 0 && a_i < int(s.size())) s[std::size_t(a_i)] += a_v;
		}
	};

	// PolyBLEP: takes the alias-making corner off a jump in the wave
	float Blep(float t, float dt)
	{
		if (t < dt) {
			t /= dt;
			return t + t - t * t - 1.0f;
		}
		if (t > 1.0f - dt) {
			t = (t - 1.0f) / dt;
			return t * t + t + t + 1.0f;
		}
		return 0.0f;
	}

	enum class Wave
	{
		kSquare,
		kTriangle,
		kSaw,
		kSine
	};
	struct Voice
	{
		Wave  wave = Wave::kSquare;
		float duty = 0.5f;
		float vol = 0.25f;
		float attack = 0.002f;  // s
		float decay = 0.0f;     // exponential decay time (s), 0 = held
		float release = 0.01f;  // fade at the end (s)
		float vib = 0.0f;       // vibrato depth (fraction of the pitch), starting after 80 ms
		float vibHz = 6.0f;
	};

	// a note from a_f0 gliding (exponentially) to a_f1
	void Tone(Track& a_tr, float a_t0, float a_dur, float a_f0, float a_f1, const Voice& v)
	{
		const int i0 = int(a_t0 * kR), n = int(a_dur * kR);
		float     ph = 0.0f;
		for (int i = 0; i < n; ++i) {
			const float t = i / kR;
			float       f = a_f0 * std::pow(a_f1 / a_f0, t / a_dur);
			if (v.vib > 0) f *= 1.0f + v.vib * std::min(1.0f, std::max(0.0f, t - 0.08f) / 0.1f) * std::sin(kTau * v.vibHz * t);
			const float dt = f / kR;
			ph += dt;
			if (ph >= 1.0f) ph -= 1.0f;
			float x = 0;
			switch (v.wave) {
			case Wave::kSquare: {
				x = ph < v.duty ? 1.0f : -1.0f;
				x += Blep(ph, dt);
				float p2 = ph + 1.0f - v.duty;
				if (p2 >= 1.0f) p2 -= 1.0f;
				x -= Blep(p2, dt);
				break;
			}
			case Wave::kTriangle: x = 4.0f * std::abs(ph - 0.5f) - 1.0f; break;
			case Wave::kSaw: x = 2.0f * ph - 1.0f - Blep(ph, dt); break;
			case Wave::kSine: x = std::sin(kTau * ph); break;
			}
			const float a = v.attack > 0 ? std::min(1.0f, t / v.attack) : 1.0f;
			const float d = v.decay > 0 ? std::exp(-t / v.decay) : 1.0f;
			const float r = v.release > 0 ? std::clamp((a_dur - t) / v.release, 0.0f, 1.0f) : 1.0f;
			a_tr.Add(i0 + i, x * v.vol * a * d * r);
		}
	}
	void Tone(Track& a_tr, float a_t0, float a_dur, float a_f, const Voice& v) { Tone(a_tr, a_t0, a_dur, a_f, a_f, v); }

	// filtered white noise: a_lp (0..1) one-pole low-pass amount (1 = none), a_hp removes the low part (0..1)
	void Noise(Track& a_tr, float a_t0, float a_dur, float a_vol, float a_decay, float a_lp, float a_hp, Rng& a_rng)
	{
		const int i0 = int(a_t0 * kR), n = int(a_dur * kR);
		float     lo = 0, hp = 0;
		for (int i = 0; i < n; ++i) {
			const float t = i / kR;
			lo += a_lp * (a_rng.Signed() - lo);
			hp += 0.05f * (lo - hp);
			const float x = lo - a_hp * hp;
			const float d = a_decay > 0 ? std::exp(-t / a_decay) : 1.0f;
			const float r = std::clamp((a_dur - t) / 0.004f, 0.0f, 1.0f);
			a_tr.Add(i0 + i, x * a_vol * d * r);
		}
	}

	// a die hitting the brass plate: a short noise tick and two damped partials (a wooden-plastic "tock")
	void Click(Track& a_tr, float a_t0, float a_vel, Rng& a_rng)
	{
		const float f = 1700.0f + a_rng.Next() * 1300.0f;
		Noise(a_tr, a_t0, 0.004f, 0.45f * a_vel, 0.0012f, 0.7f, 0.6f, a_rng);
		Tone(a_tr, a_t0, 0.06f, f, f * 0.97f, { Wave::kSine, 0.5f, 0.30f * a_vel, 0.0005f, 0.016f, 0.005f });
		Tone(a_tr, a_t0, 0.04f, f * 2.37f, { Wave::kSine, 0.5f, 0.12f * a_vel, 0.0005f, 0.008f, 0.005f });
	}

	// a die touching the glass dome: a high, short ring
	void Glass(Track& a_tr, float a_t0, float a_vol, Rng& a_rng)
	{
		const float f = 5200.0f + a_rng.Next() * 900.0f;
		Tone(a_tr, a_t0, 0.22f, f, { Wave::kSine, 0.5f, a_vol, 0.0005f, 0.07f, 0.02f });
		Tone(a_tr, a_t0, 0.12f, f * 1.51f, { Wave::kSine, 0.5f, a_vol * 0.4f, 0.0005f, 0.035f, 0.02f });
	}

	// a coin: two bright partials and a chip-tune blip
	void Coin(Track& a_tr, float a_t0, float a_vol, Rng& a_rng)
	{
		const float k = 1.0f + a_rng.Signed() * 0.03f;
		Tone(a_tr, a_t0, 0.16f, Hz(E7) * k, { Wave::kSine, 0.5f, a_vol, 0.0008f, 0.05f, 0.02f });
		Tone(a_tr, a_t0 + 0.004f, 0.12f, Hz(B5 + 24) * k, { Wave::kSine, 0.5f, a_vol * 0.6f, 0.0008f, 0.04f, 0.02f });
		Tone(a_tr, a_t0, 0.02f, Hz(C7 + 12) * k, { Wave::kSquare, 0.25f, a_vol * 0.25f, 0.0005f, 0.01f, 0.004f });
	}
	void Coins(Track& a_tr, float a_from, float a_to, int a_count, float a_vol, Rng& a_rng)
	{
		for (int i = 0; i < a_count; ++i) Coin(a_tr, a_from + a_rng.Next() * (a_to - a_from), a_vol * (0.6f + 0.4f * a_rng.Next()), a_rng);
	}

	void Kick(Track& a_tr, float a_t0) { Tone(a_tr, a_t0, 0.14f, 160.0f, 45.0f, { Wave::kSine, 0.5f, 0.5f, 0.001f, 0.06f, 0.02f }); }
	void Snare(Track& a_tr, float a_t0, Rng& a_rng)
	{
		Noise(a_tr, a_t0, 0.12f, 0.28f, 0.04f, 0.8f, 0.8f, a_rng);
		Tone(a_tr, a_t0, 0.05f, 220.0f, 180.0f, { Wave::kTriangle, 0.5f, 0.15f, 0.001f, 0.02f, 0.01f });
	}

	// a light room: one feedback delay
	void Echo(Track& a_tr, float a_delay, float a_feedback, float a_mix)
	{
		const int d = int(a_delay * kR);
		std::vector<float> wet(a_tr.s.size(), 0.0f);
		for (std::size_t i = std::size_t(d); i < wet.size(); ++i) wet[i] = (a_tr.s[i - std::size_t(d)] + wet[i - std::size_t(d)] * a_feedback);
		for (std::size_t i = 0; i < wet.size(); ++i) a_tr.s[i] += wet[i] * a_mix;
	}

	// pixel grit: fewer amplitude steps (a_levels per unit), like an 8-bit sound chip
	void Crush(Track& a_tr, float a_levels)
	{
		for (auto& v : a_tr.s) v = std::round(v * a_levels) / a_levels;
	}

	Sfx::Pcm Finish(Track& a_tr, float a_peak = 0.9f)
	{
		float peak = 0.0001f;
		for (const float v : a_tr.s) peak = std::max(peak, std::abs(v));
		const float k = std::min(1.0f, a_peak / peak);  // only turned down, never up
		for (auto& v : a_tr.s) v *= k;
		// no click at the very end
		for (int i = 0; i < 64 && i < int(a_tr.s.size()); ++i) a_tr.s[a_tr.s.size() - 1 - std::size_t(i)] *= i / 64.0f;
		return Sfx::Make(a_tr.s);
	}

	Sfx::Pcm MakeTick()
	{
		Track tr(0.04f);
		Tone(tr, 0.0f, 0.028f, 1760.0f, { Wave::kSquare, 0.25f, 0.30f, 0.001f, 0.01f, 0.006f });
		Crush(tr, 32.0f);
		return Finish(tr, 0.5f);
	}

	Sfx::Pcm MakeChip(int a_chip)
	{
		Rng         rng{ 0x51C0u + unsigned(a_chip) * 977u };
		const float k = 1.0f - a_chip * 0.07f;  // bigger chips sound a little heavier
		Track       tr(0.2f);
		Noise(tr, 0.0f, 0.008f, 0.55f, 0.004f, 0.35f, 0.3f, rng);
		Tone(tr, 0.0f, 0.06f, 1300.0f * k, 820.0f * k, { Wave::kSquare, 0.5f, 0.22f, 0.001f, 0.03f, 0.01f });
		Noise(tr, 0.032f, 0.005f, 0.28f, 0.003f, 0.5f, 0.3f, rng);  // it lands on the stack
		Tone(tr, 0.032f, 0.06f, 3300.0f * k, { Wave::kSine, 0.5f, 0.13f, 0.0005f, 0.02f, 0.01f });
		if (a_chip >= 3) {
			Noise(tr, 0.058f, 0.004f, 0.2f, 0.003f, 0.5f, 0.3f, rng);
			Tone(tr, 0.058f, 0.05f, 3600.0f * k, { Wave::kSine, 0.5f, 0.09f, 0.0005f, 0.018f, 0.01f });
		}
		Echo(tr, 0.045f, 0.15f, 0.2f);
		Crush(tr, 48.0f);
		return Finish(tr, 0.75f);
	}

	Sfx::Pcm MakeTwoNotes(int a_first, int a_second)
	{
		Track tr(0.22f);
		Tone(tr, 0.0f, 0.045f, Hz(a_first), { Wave::kSquare, 0.5f, 0.26f, 0.001f, 0.05f, 0.006f });
		Tone(tr, 0.045f, 0.075f, Hz(a_second), { Wave::kSquare, 0.5f, 0.26f, 0.001f, 0.06f, 0.01f });
		Echo(tr, 0.06f, 0.2f, 0.25f);
		Crush(tr, 32.0f);
		return Finish(tr, 0.55f);
	}

	Sfx::Pcm MakeClear()
	{
		Rng   rng{ 0xC1EAu };
		Track tr(0.3f);
		Tone(tr, 0.0f, 0.18f, 880.0f, 196.0f, { Wave::kSquare, 0.5f, 0.22f, 0.002f, 0.2f, 0.03f });
		Noise(tr, 0.0f, 0.12f, 0.12f, 0.05f, 0.5f, 0.5f, rng);  // the chips swept off
		Echo(tr, 0.06f, 0.2f, 0.25f);
		Crush(tr, 32.0f);
		return Finish(tr, 0.6f);
	}

	Sfx::Pcm MakeDeny()
	{
		Track tr(0.3f);
		for (const float t0 : { 0.0f, 0.12f }) {
			Tone(tr, t0, 0.09f, Hz(D3), { Wave::kSquare, 0.5f, 0.28f, 0.002f, 0.0f, 0.015f });
			Tone(tr, t0, 0.09f, Hz(D3) * 1.006f, { Wave::kSaw, 0.5f, 0.10f, 0.002f, 0.0f, 0.015f });
		}
		Crush(tr, 32.0f);
		return Finish(tr, 0.6f);
	}

	Sfx::Pcm MakeLift()
	{
		Rng   rng{ 0x11F7u };
		Track tr(0.6f);
		Tone(tr, 0.0f, 0.30f, 330.0f, 990.0f, { Wave::kTriangle, 0.5f, 0.32f, 0.02f, 0.0f, 0.06f });
		Tone(tr, 0.0f, 0.30f, 660.0f, 1980.0f, { Wave::kSquare, 0.125f, 0.06f, 0.02f, 0.0f, 0.06f });
		Noise(tr, 0.0f, 0.32f, 0.07f, 0.0f, 0.9f, 0.95f, rng);  // air
		Tone(tr, 0.27f, 0.08f, Hz(G6), { Wave::kSine, 0.5f, 0.10f, 0.001f, 0.03f, 0.02f });  // the glass leaves the plate
		Echo(tr, 0.07f, 0.25f, 0.3f);
		return Finish(tr, 0.6f);
	}

	Sfx::Pcm MakeLower()
	{
		Rng   rng{ 0x10E5u };
		Track tr(0.45f);
		Tone(tr, 0.0f, 0.22f, 880.0f, 294.0f, { Wave::kTriangle, 0.5f, 0.28f, 0.01f, 0.0f, 0.04f });
		Noise(tr, 0.2f, 0.012f, 0.4f, 0.006f, 0.2f, 0.2f, rng);  // it sits down on the plate
		Tone(tr, 0.2f, 0.09f, 180.0f, 120.0f, { Wave::kSine, 0.5f, 0.35f, 0.001f, 0.04f, 0.02f });
		Echo(tr, 0.07f, 0.2f, 0.25f);
		return Finish(tr, 0.6f);
	}

	Sfx::Pcm MakeDing()
	{
		Track tr(1.3f);
		Tone(tr, 0.0f, 0.95f, Hz(C7), { Wave::kSine, 0.5f, 0.30f, 0.001f, 0.35f, 0.1f });
		Tone(tr, 0.0f, 0.65f, Hz(G6 + 12), { Wave::kSine, 0.5f, 0.14f, 0.001f, 0.2f, 0.1f });
		Tone(tr, 0.0f, 0.4f, Hz(C7 + 12), { Wave::kSine, 0.5f, 0.07f, 0.001f, 0.12f, 0.05f });
		Tone(tr, 0.0f, 0.05f, Hz(C6), { Wave::kSquare, 0.5f, 0.07f, 0.001f, 0.03f, 0.01f });
		Echo(tr, 0.11f, 0.3f, 0.35f);
		return Finish(tr, 0.65f);
	}

	Sfx::Pcm MakeLose()
	{
		Track tr(1.2f);
		const Voice lead{ Wave::kTriangle, 0.5f, 0.30f, 0.005f, 0.0f, 0.03f };
		const Voice low{ Wave::kSquare, 0.5f, 0.05f, 0.005f, 0.0f, 0.03f };
		Tone(tr, 0.0f, 0.18f, Hz(G4), lead);
		Tone(tr, 0.0f, 0.18f, Hz(G4 - 12), low);
		Tone(tr, 0.2f, 0.18f, Hz(Fs4), lead);
		Tone(tr, 0.2f, 0.18f, Hz(Fs4 - 12), low);
		Voice last = lead;
		last.vib = 0.02f;
		last.release = 0.15f;
		Tone(tr, 0.4f, 0.55f, Hz(F4), Hz(F4) * 0.95f, last);  // wah-wah
		Tone(tr, 0.4f, 0.55f, Hz(F4 - 12), Hz(F4 - 12) * 0.95f, low);
		Echo(tr, 0.12f, 0.25f, 0.3f);
		Crush(tr, 48.0f);
		return Finish(tr, 0.6f);
	}

	Sfx::Pcm MakeWin(int a_tier)
	{
		Rng rng{ 0x3170u + unsigned(a_tier) };
		Voice lead{ Wave::kSquare, 0.5f, 0.22f, 0.002f, 0.0f, 0.015f };
		Voice held = lead;
		held.vib = 0.012f;
		held.release = 0.08f;
		const Voice bass{ Wave::kTriangle, 0.5f, 0.22f, 0.003f, 0.0f, 0.02f };
		const Voice harm{ Wave::kSquare, 0.5f, 0.07f, 0.003f, 0.0f, 0.02f };
		if (a_tier <= 0) {
			Track tr(1.0f);
			int   i = 0;
			for (const int n : { C6, E6, G6 }) Tone(tr, 0.07f * i++, 0.07f, Hz(n), lead);
			Tone(tr, 0.21f, 0.32f, Hz(C7), held);
			Tone(tr, 0.0f, 0.5f, Hz(C4), bass);
			Coins(tr, 0.22f, 0.55f, 3, 0.14f, rng);
			Echo(tr, 0.09f, 0.25f, 0.3f);
			Crush(tr, 64.0f);
			return Finish(tr, 0.8f);
		}
		if (a_tier == 1) {
			Track tr(1.5f);
			lead.duty = 0.25f;
			int i = 0;
			for (const int n : { C6, E6, G6, C7, G6, C7 }) Tone(tr, 0.065f * i++, 0.065f, Hz(n), lead);
			held.duty = 0.25f;
			Tone(tr, 0.39f, 0.45f, Hz(E7), held);
			Tone(tr, 0.39f, 0.45f, Hz(C7 - 12), harm);
			Tone(tr, 0.0f, 0.26f, Hz(C4), bass);
			Tone(tr, 0.26f, 0.26f, Hz(G3), bass);
			Tone(tr, 0.52f, 0.4f, Hz(C4), bass);
			Coins(tr, 0.25f, 1.0f, 10, 0.13f, rng);
			Echo(tr, 0.09f, 0.28f, 0.3f);
			Crush(tr, 64.0f);
			return Finish(tr, 0.85f);
		}
		// fanfares: a beat of 0.12 s, drums, bass, a harmony line, a long held top note, coins raining
		const float b = 0.12f;
		lead.duty = held.duty = 0.25f;
		struct N
		{
			int   note;
			float beats;
		};
		const auto phrase = [&](Track& tr, float t0, int key, bool last) {
			const N mel[] = { { G5, 1 }, { C6, 1 }, { E6, 1 }, { G6, 2 }, { E6, 1 }, { G6, 4 }, { C7, last ? 6.0f : 2.0f } };
			float t = t0;
			for (const auto& m : mel) {
				const bool hold = m.beats >= 2.0f;
				Tone(tr, t, m.beats * b, Hz(m.note + key), hold ? held : lead);
				t += m.beats * b;
			}
			const N bs[] = { { C3, 4 }, { G2, 4 }, { C3, 4 }, { C3 + 12, last ? 6.0f : 2.0f } };
			t = t0;
			for (const auto& m : bs) {
				Tone(tr, t, m.beats * b, Hz(m.note + key), bass);
				t += m.beats * b;
			}
			Tone(tr, t0, 4 * b, Hz(E5 + key), harm);
			Tone(tr, t0 + 4 * b, 4 * b, Hz(D5 + key), harm);
			Tone(tr, t0 + 8 * b, (last ? 10 : 6) * b, Hz(E5 + key), harm);
			const int beats = last ? 18 : 14;
			for (int k = 0; k < beats; k += 2) {
				Kick(tr, t0 + k * b);
				Snare(tr, t0 + (k + 1) * b, rng);
			}
			return t0 + beats * b;
		};
		if (a_tier == 2) {
			Track tr(2.6f);
			const float end = phrase(tr, 0.0f, 0, true);
			Coins(tr, 0.3f, end, 24, 0.12f, rng);
			Echo(tr, 0.12f, 0.3f, 0.3f);
			Crush(tr, 64.0f);
			return Finish(tr, 0.9f);
		}
		Track       tr(4.2f);
		const float mid = phrase(tr, 0.0f, 0, false);
		const float end = phrase(tr, mid, 2, true);  // up a whole tone: D major
		for (int k = 0; k < 12; ++k) {  // a sparkle run over the last note
			const int n[] = { D7, Fs7, A7, D8 };
			Tone(tr, end - 6 * b + k * 0.045f, 0.045f, Hz(n[k % 4]), { Wave::kSquare, 0.125f, 0.07f, 0.001f, 0.03f, 0.008f });
		}
		Coins(tr, 0.3f, end + 0.2f, 48, 0.12f, rng);
		Echo(tr, 0.12f, 0.32f, 0.32f);
		Crush(tr, 64.0f);
		return Finish(tr, 0.92f);
	}

	template <class F>
	const Sfx::Pcm& Cached(Sfx::Pcm& a_slot, F a_make)
	{
		if (!a_slot) a_slot = a_make();
		return a_slot;
	}
}

namespace DiceSfx
{
	// the sounds are made on first use (the app's calls come with the OS lock held, one at a time)
	Sfx::Pcm Tick()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeTick);
	}
	Sfx::Pcm Chip(int a_chip)
	{
		static std::array<Sfx::Pcm, 5> p;
		const int                      i = std::clamp(a_chip, 0, 4);
		return Cached(p[std::size_t(i)], [&] { return MakeChip(i); });
	}
	Sfx::Pcm Select()
	{
		static Sfx::Pcm p;
		return Cached(p, [] { return MakeTwoNotes(B5, E6); });
	}
	Sfx::Pcm Undo()
	{
		static Sfx::Pcm p;
		return Cached(p, [] { return MakeTwoNotes(E6, B5); });
	}
	Sfx::Pcm Clear()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeClear);
	}
	Sfx::Pcm Deny()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeDeny);
	}
	Sfx::Pcm Lift()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeLift);
	}
	Sfx::Pcm Lower()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeLower);
	}
	Sfx::Pcm Ding()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeDing);
	}
	Sfx::Pcm Lose()
	{
		static Sfx::Pcm p;
		return Cached(p, MakeLose);
	}
	Sfx::Pcm Win(int a_tier)
	{
		static std::array<Sfx::Pcm, 4> p;
		const int                      i = std::clamp(a_tier, 0, 3);
		return Cached(p[std::size_t(i)], [&] { return MakeWin(i); });
	}

	Sfx::Pcm Shake(const Hop (&a_hops)[3], float a_motor, float a_settle)
	{
		Rng   rng{ 0x5AAEu ^ std::uint32_t(a_hops[0].phase * 1e6f) ^ (std::uint32_t(a_hops[1].period * 1e6f) << 3) };
		Track tr(a_settle + 0.4f);
		// the motor: a low saw and square through a soft low-pass, a fluttering gear whine, the plate rattling
		{
			float sawPh = 0, sqPh = 0, lp = 0;
			float r1 = 0, r2 = 0;  // a resonator for the rattle (about 1.8 kHz)
			const float w = kTau * 1800.0f / kR, rr = 0.985f, c1 = 2.0f * rr * std::cos(w), c2 = -rr * rr;
			const int n = int((a_motor + 0.16f) * kR);
			for (int i = 0; i < n; ++i) {
				const float t = i / kR;
				const float env = t < a_motor ? std::min(1.0f, t / 0.06f) : std::max(0.0f, 1.0f - (t - a_motor) / 0.15f);
				const float flutter = 1.0f + 0.25f * std::sin(kTau * 31.0f * t);
				const float dSaw = 49.0f / kR, dSq = 98.0f / kR;
				sawPh += dSaw;
				if (sawPh >= 1) sawPh -= 1;
				sqPh += dSq;
				if (sqPh >= 1) sqPh -= 1;
				const float saw = 2.0f * sawPh - 1.0f - Blep(sawPh, dSaw);
				float       sq = (sqPh < 0.5f ? 1.0f : -1.0f) + Blep(sqPh, dSq);
				float       p2 = sqPh + 0.5f;
				if (p2 >= 1) p2 -= 1;
				sq -= Blep(p2, dSq);
				const float whine = std::sin(kTau * (490.0f * t + 2.0f * std::sin(kTau * 3.0f * t)));
				lp += 0.12f * ((0.20f * saw + 0.07f * sq) * flutter - lp);
				const float x = rng.Signed() * 0.05f;
				const float y = c1 * r1 + c2 * r2 + x;
				r2 = r1, r1 = y;
				const float rattle = y * 0.5f * (0.5f + 0.5f * std::abs(std::sin(kTau * 23.0f * t)));
				tr.Add(i, env * (lp + 0.03f * whine + rattle));
			}
		}
		// the dice: one tock per landing, as strong as the hop was high; now and then one rings the glass
		for (const auto& h : a_hops) {
			for (int k = 0;; ++k) {
				const float t = (k - h.phase) * h.period;
				if (t < 0) continue;
				if (t > a_settle) break;
				const float env = t < a_motor ? 1.0f : std::pow(std::max(0.0f, 1.0f - (t - a_motor) / (a_settle - a_motor)), 2.0f);
				const float vel = std::clamp(env * h.amp / 14.0f, 0.08f, 1.0f);
				Click(tr, t, vel, rng);
				if (env > 0.6f && rng.Next() < 0.3f) Glass(tr, t + 0.002f, 0.10f * vel, rng);
			}
		}
		Echo(tr, 0.05f, 0.18f, 0.2f);
		return Finish(tr, 0.85f);
	}

	void Dump(const std::string& a_dir)
	{
		const auto put = [&](const char* a_name, const Sfx::Pcm& a_pcm) { Sfx::WriteWav(a_dir + "/sfx-" + a_name + ".wav", a_pcm); };
		put("tick", Tick());
		for (int i = 0; i < 5; ++i) put(("chip" + std::to_string(i)).c_str(), Chip(i));
		put("select", Select());
		put("undo", Undo());
		put("clear", Clear());
		put("deny", Deny());
		const Hop hops[3] = { { 0.19f, 11.0f, 0.3f }, { 0.22f, 9.0f, 0.7f }, { 0.17f, 13.0f, 0.1f } };
		put("shake", Shake(hops, 1.6f, 2.1f));
		put("lift", Lift());
		put("lower", Lower());
		put("ding", Ding());
		put("lose", Lose());
		for (int i = 0; i < 4; ++i) put(("win" + std::to_string(i)).c_str(), Win(i));
	}
}
