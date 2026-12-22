// HUD card (see hudcard.h).
//
// Verified in Starfield.exe 1.16.244 (Ghidra): UI::UpdateMenus (ID 99438) calls UI::AdvanceActiveMenus (ID 130455) at
// +0x228 and +0x2A1; the UI keeps its active menus at +0x430 (count) / +0x438 (array); a Scaleform movie's AS3 root
// is at Movie +0x18, and its vtable slot 0x2E is CreateObject (it logs "Exception in CreateObject"). IMenu +0x58 is
// the menu's root object (a GFx::Value), +0x88 its movie, +0xB0 its name.
//
// The text is not a TextField: the game's font library follows the game's language (an English game has no CJK
// glyphs), while the phone's language can differ. Nor a BitmapData: pixels set from code never reached the screen
// (garbage texture). It is vector shapes: glyph outlines of the phone's own fonts (Gfx::TextOutline), made when the
// card is queued and drawn into the card's Graphics a slice per UI update. Panel, stripe and stars are shapes too.

#include "pch.h"
#include "hudcard.h"
#include "os/gfx.h"
#include "os/mosaic.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <vector>

namespace
{
	using Clock = std::chrono::steady_clock;
	using GValue = RE::Scaleform::GFx::Value;

	constexpr REL::ID        kUpdateMenus{ 99438 };
	constexpr std::ptrdiff_t kAdvanceCalls[] = { 0x228, 0x2A1 };

	using Advance_t = void (*)(void*, void*, void*);
	Advance_t g_advance = nullptr;

	// layout, in stage units of a 1080-line stage
	constexpr double kW = 560, kFace = 84, kPad = 18, kHead = 15, kName = 26, kScore = 18, kQuote = 15;
	constexpr int    kOpsPerUpdate = 1500;

	struct Op
	{
		Gfx::PathOp   path;
		std::uint32_t color;
	};

	struct Prepared
	{
		double          h = 0;  // card height
		std::vector<Op> ops;    // the text's glyph outlines
		double                     starX = 0, starY = 0, starR = 0;
		int                        stars = -1;  // filled stars, -1: none drawn
		double                     stripeY = 0;
		int                        ms = 0;
		double                     left = kPad;  // the text's left edge
		bool                       call = false;
	};

	std::mutex              g_lock;  // g_pending
	std::optional<Prepared> g_pending;
	std::atomic_bool        g_calling{ false };  // a call's card is queued or on screen (until Hide or its time)
	std::atomic_bool        g_hide{ false };
	std::atomic_bool        g_work{ false };  // a card waits or is on screen
	std::atomic<long long>  g_hudSeen{ 0 };   // steady clock ticks when the HUD movie was last seen

	// the card on screen (UI update only)
	struct Shown
	{
		void*             movie = nullptr;  // the HUD movie it lives in
		GValue*           stage = nullptr;  // heap: dropped without release if the movie went away
		GValue*           box = nullptr;
		Prepared          card;
		std::size_t       filled = 0;
		bool              inFill = false;
		bool              running = false;  // filled: sliding in / showing / fading
		Clock::time_point start{}, end{};
		double            top = 0;
	} g_shown;

	// ---- the text (game thread) ----

	float Width(const std::string& a_text, double a_px) { return Gfx::TextOutline(0, 0, a_text.c_str(), float(a_px), nullptr); }

	std::string Fit(const std::string& a_text, double a_px, double a_maxW)
	{
		if (Width(a_text, a_px) <= a_maxW) return a_text;
		std::string s = a_text;
		while (!s.empty()) {
			std::size_t cut = s.size() - 1;
			while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;  // a whole UTF-8 character
			s.erase(cut);
			if (Width(s + "…", a_px) <= a_maxW) return s + "…";
		}
		return s;
	}

	void AddText(Prepared& a_p, const std::string& a_text, double a_x, double a_y, double a_px, std::uint32_t a_rgb)
	{
		if (a_text.empty()) return;
		std::vector<Gfx::PathOp> path;
		Gfx::TextOutline(float(a_x), float(a_y), a_text.c_str(), float(a_px), &path);
		for (const auto& op : path) a_p.ops.push_back({ op, a_rgb });
	}

	Prepared Prepare(const HudCard::Card& a_card, int a_ms)
	{
		Prepared p;
		p.ms = a_ms;
		const double yHead = kPad, yName = yHead + kHead * 1.6, yScore = yName + kName * 1.45, yQuote = yScore + kScore * 1.6;
		p.h = (a_card.quote.empty() ? yQuote : yQuote + kQuote * 1.6) + kPad * 0.6;
		p.stripeY = yHead + kHead * 0.2;
		if (a_card.call) {
			// the avatar: patches of colour with outlines, as pixels set from code do not reach the screen
			p.call = true;
			p.left = kPad + kFace + 16;
			p.h = std::max(p.h, kFace + 2 * kPad);
			const double fy = (p.h - kFace) / 2;
			std::vector<Mosaic::Patch> patches;
			if (!a_card.face.empty()) patches = Mosaic::Disc(a_card.face.data(), a_card.faceW, a_card.faceH, float(kPad), float(fy), float(kFace));
			if (patches.empty()) {
				patches.push_back({ 0x3080C2, Mosaic::Circle(float(kPad + kFace / 2), float(fy + kFace / 2), float(kFace / 2)) });
				for (auto& patch : patches) {
					for (const auto& op : patch.path) p.ops.push_back({ op, patch.color });
				}
				patches.clear();
				const auto first = Gfx::FirstChar(a_card.name);
				AddText(p, first, kPad + (kFace - Width(first, kFace * 0.55)) / 2, fy + kFace * 0.2, kFace * 0.55, 0xF2F2EC);
			}
			patches.push_back({ 0xF3C63E, Mosaic::Circle(float(kPad + kFace / 2), float(fy + kFace / 2), float(kFace / 2 + 2)) });
			auto& ring = patches.back().path;  // two circles in one fill: a ring
			ring.pop_back();
			const auto inside = Mosaic::Circle(float(kPad + kFace / 2), float(fy + kFace / 2), float(kFace / 2 - 1));
			ring.insert(ring.end(), inside.begin(), inside.end());
			for (const auto& patch : patches) {
				for (const auto& op : patch.path) p.ops.push_back({ op, patch.color });
			}
		}
		const double left = p.left, inner = kW - kPad - left;

		AddText(p, a_card.head, left + 32, yHead, kHead, 0xECECE6);
		if (!a_card.tag.empty()) {
			const auto tag = Fit(a_card.tag, kHead, 260);
			AddText(p, tag, kW - kPad - Width(tag, kHead), yHead, kHead, 0x969EA8);
		}
		AddText(p, Fit(a_card.name, kName, inner), left, yName, kName, 0xF2F2EC);
		double sx = left;
		if (a_card.stars > 0) {
			p.starR = kScore * 0.5;
			p.starX = left;
			p.starY = yScore + kScore * 0.55;
			p.stars = int(a_card.stars + 0.5f);
			sx += 5 * p.starR * 2.3 + 8;
		}
		AddText(p, a_card.score, sx, yScore, kScore, 0xECECE6);
		if (!a_card.quote.empty()) AddText(p, Fit(a_card.quote, kQuote, inner), left, yQuote, kQuote, 0x969EA8);
		return p;
	}

	// ---- the HUD movie (UI update) ----

	RE::IMenu* FindHud(void* a_ui)
	{
		const auto  base = reinterpret_cast<std::uintptr_t>(a_ui);
		const auto  count = *reinterpret_cast<std::uint32_t*>(base + 0x430);
		auto* const menus = *reinterpret_cast<RE::IMenu***>(base + 0x438);
		if (!menus || count > 512) return nullptr;
		for (std::uint32_t i = 0; i < count; ++i) {
			RE::IMenu* m = menus[i];
			if (m && m->menuName.c_str() && std::strcmp(m->menuName.c_str(), "HUDMenu") == 0) return m;
		}
		return nullptr;
	}

	RE::Scaleform::GFx::ASMovieRootBase* RootOf(void* a_movie)
	{
		return *reinterpret_cast<RE::Scaleform::GFx::ASMovieRootBase**>(reinterpret_cast<std::uintptr_t>(a_movie) + 0x18);
	}

	void Call(GValue& a_obj, const char* a_fn, std::initializer_list<GValue> a_args)
	{
		std::vector<GValue> args(a_args);
		a_obj.Invoke(a_fn, nullptr, args.data(), args.size());
	}

	double Number(const GValue& a_obj, const char* a_name, double a_default)
	{
		GValue v;
		if (!a_obj.GetMember(a_name, &v)) return a_default;
		if (v.IsNumber()) return v.GetNumber();
		if (v.IsInt()) return v.GetInt();
		if (v.IsUInt()) return v.GetUInt();
		return a_default;
	}

	bool Usable(const GValue& a_v) { return a_v.IsObject() || a_v.IsDisplayObject(); }

	void Star(GValue& a_g, double a_cx, double a_cy, double a_r, std::uint32_t a_color)
	{
		Call(a_g, "beginFill", { GValue(a_color), GValue(1.0) });
		for (int i = 0; i <= 10; ++i) {
			const double a = -1.5707963 + i * 0.6283185;
			const double r = (i % 2) ? a_r * 0.45 : a_r;
			Call(a_g, i == 0 ? "moveTo" : "lineTo", { GValue(a_cx + std::cos(a) * r), GValue(a_cy + std::sin(a) * r) });
		}
		Call(a_g, "endFill", {});
	}

	void Drop(bool a_movieAlive)
	{
		if (a_movieAlive && g_shown.stage && g_shown.box) {
			Call(*g_shown.stage, "removeChild", { *g_shown.box });
			delete g_shown.box;
			delete g_shown.stage;
		}
		// a movie that went away took its objects with it: the values are left alone (releasing them would touch it)
		g_shown = {};
	}

	bool Build(RE::IMenu* a_hud, Prepared&& a_card)
	{
		static int logs = 0;
		auto*      movie = a_hud->uiMovie.get();
		auto*      root = movie ? RootOf(movie) : nullptr;
		GValue     stage;
		if (!root || !a_hud->menuObj.GetMember("stage", &stage) || !Usable(stage)) {
			if (logs++ < 3) REX::WARN("hudcard: HUD movie not usable (root {}, menu object type {})", (void*)root, int(a_hud->menuObj.GetType()));
			return false;
		}
		const double sw = Number(stage, "stageWidth", 1920), sh = Number(stage, "stageHeight", 1080);
		const double k = std::max(0.5, sh / 1080.0);

		auto* box = new GValue;
		root->CreateObject(box, "flash.display.Sprite");
		if (!Usable(*box)) {
			delete box;
			REX::WARN("hudcard: could not create the card's Sprite");
			return false;
		}
		box->SetMember("mouseEnabled", GValue(false));
		box->SetMember("mouseChildren", GValue(false));
		GValue g;
		box->GetMember("graphics", &g);
		// panel, frame, the four-colour stripe, stars
		const double W = kW, H = a_card.h;
		Call(g, "lineStyle", { GValue(1.5), GValue(std::uint32_t(0x4E5864)), GValue(1.0) });
		Call(g, "beginFill", { GValue(std::uint32_t(0x0B0E13)), GValue(0.9) });
		Call(g, "drawRect", { GValue(0.0), GValue(0.0), GValue(W), GValue(H) });
		Call(g, "endFill", {});
		Call(g, "lineStyle", {});
		constexpr std::uint32_t kStripe[4] = { 0xD6422C, 0xEA8B2C, 0xF3C63E, 0x3080C2 };
		for (int i = 0; i < 4; ++i) {
			Call(g, "beginFill", { GValue(kStripe[i]), GValue(1.0) });
			Call(g, "drawRect", { GValue(a_card.left + i * 7.0), GValue(a_card.stripeY), GValue(5.0), GValue(kHead * 0.9) });
			Call(g, "endFill", {});
		}
		for (int i = 0; a_card.stars >= 0 && i < 5; ++i) {
			Star(g, a_card.starX + a_card.starR + i * a_card.starR * 2.3, a_card.starY, a_card.starR,
				i < a_card.stars ? 0xF3C63E : 0x4E5864);
		}

		const double top = std::round(sh * 0.11);  // under the compass
		box->SetMember("scaleX", GValue(k));
		box->SetMember("scaleY", GValue(k));
		box->SetMember("x", GValue(std::round((sw - W * k) / 2)));
		box->SetMember("y", GValue(top - 24 * k));
		box->SetMember("alpha", GValue(0.0));
		Call(stage, "addChild", { *box });

		REX::INFO("hudcard: card {}x{} ({} outline points) on a {}x{} stage", int(W * k), int(H * k), a_card.ops.size(), int(sw), int(sh));
		g_shown.movie = movie;
		g_shown.stage = new GValue(stage);
		g_shown.box = box;
		g_shown.card = std::move(a_card);
		g_shown.filled = 0;
		g_shown.inFill = false;
		g_shown.running = false;
		g_shown.top = top;
		return true;
	}

	// draw the next slice of the text's outlines; true once all are drawn
	bool Fill()
	{
		const auto&       ops = g_shown.card.ops;
		const std::size_t end = std::min(ops.size(), g_shown.filled + kOpsPerUpdate);
		GValue            g;
		if (!g_shown.box->GetMember("graphics", &g)) return true;
		GValue a[4];
		for (std::size_t i = g_shown.filled; i < end; ++i) {
			const auto& op = ops[i].path;
			switch (op.kind) {
			case 0:
				if (!g_shown.inFill) {
					a[0] = GValue(ops[i].color), a[1] = GValue(1.0);
					g.Invoke("beginFill", nullptr, a, 2);
					g_shown.inFill = true;
				}
				a[0] = GValue(double(op.x)), a[1] = GValue(double(op.y));
				g.Invoke("moveTo", nullptr, a, 2);
				break;
			case 1:
				a[0] = GValue(double(op.x)), a[1] = GValue(double(op.y));
				g.Invoke("lineTo", nullptr, a, 2);
				break;
			case 2:
				a[0] = GValue(double(op.cx)), a[1] = GValue(double(op.cy)), a[2] = GValue(double(op.x)), a[3] = GValue(double(op.y));
				g.Invoke("curveTo", nullptr, a, 4);
				break;
			default:
				g.Invoke("endFill", nullptr, nullptr, 0);
				g_shown.inFill = false;
				break;
			}
		}
		g_shown.filled = end;
		return end >= ops.size();
	}

	void Animate()
	{
		const auto now = Clock::now();
		if (now >= g_shown.end) {
			Drop(true);
			return;
		}
		using ms = std::chrono::duration<double, std::milli>;
		const double in = std::min(1.0, ms(now - g_shown.start).count() / 300.0);
		const double out = std::min(1.0, ms(g_shown.end - now).count() / 450.0);
		const double e = 1.0 - (1.0 - in) * (1.0 - in) * (1.0 - in);
		const double k = std::max(0.5, Number(*g_shown.box, "scaleY", 1.0));
		g_shown.box->SetMember("y", GValue(g_shown.top - 24.0 * k * (1.0 - e)));
		g_shown.box->SetMember("alpha", GValue(std::min(in, out)));
	}

	void Update(void* a_ui)
	{
		RE::IMenu* hud = FindHud(a_ui);
		void*      movie = hud ? hud->uiMovie.get() : nullptr;
		if (movie) g_hudSeen = Clock::now().time_since_epoch().count();
		if (!g_work.load()) return;

		if (g_hide.exchange(false) && g_shown.box && g_shown.card.call) {
			if (g_shown.running) g_shown.end = std::min(g_shown.end, Clock::now() + std::chrono::milliseconds(450));
			else Drop(true);
		}
		if (g_shown.box && g_shown.movie != movie) Drop(false);  // the HUD was rebuilt (a load): its card is gone
		std::optional<Prepared> card;
		{
			std::lock_guard lk(g_lock);
			if (g_pending && movie) {
				card = std::move(g_pending);
				g_pending.reset();
			}
		}
		if (card) {
			if (g_shown.box) Drop(true);
			Build(hud, std::move(*card));
		}
		if (g_shown.box && !g_shown.running && Fill()) {
			g_shown.running = true;
			g_shown.start = Clock::now();
			g_shown.end = g_shown.start + std::chrono::milliseconds(g_shown.card.ms);
		}
		if (g_shown.box && g_shown.running) Animate();
		if (!g_shown.box) {
			std::lock_guard lk(g_lock);
			if (!g_pending) g_work = g_calling = false;
		}
	}

	void Advance_Hook(void* a_ui, void* a_arg2, void* a_arg3)
	{
		g_advance(a_ui, a_arg2, a_arg3);
		Update(a_ui);
	}
}

namespace HudCard
{
	void Install()
	{
		const auto base = kUpdateMenus.address();
		for (const auto off : kAdvanceCalls) {
			if (*reinterpret_cast<const std::uint8_t*>(base + off) != 0xE8) {
				REX::ERROR("hudcard: expected a call at ID 99438 +0x{:X}; HUD card disabled", off);
				return;
			}
		}
		for (const auto off : kAdvanceCalls) {
			const auto orig = reinterpret_cast<Advance_t>(REL::GetTrampoline().write_call<5>(base + off, Advance_Hook));
			if (!g_advance) g_advance = orig;
		}
		REX::INFO("hudcard: hooked UI::AdvanceActiveMenus at UpdateMenus +0x228 / +0x2A1");
	}

	bool Show(Card a_card, int a_ms)
	{
		if (!g_advance) return false;
		const long long seen = g_hudSeen.load();
		if (!seen || Clock::now().time_since_epoch().count() - seen > std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(2)).count()) {
			REX::INFO("hudcard: no HUD seen lately; the HUD note instead");
			return false;
		}
		if (g_calling.load() && !a_card.call) return true;  // the call stays
		auto p = Prepare(a_card, std::max(a_ms, 1500));  // drawn here, on the caller's thread
		std::lock_guard lk(g_lock);
		if (a_card.call) g_calling = true, g_hide = false;
		g_pending = std::move(p);
		g_work = true;
		return true;
	}

	void Hide()
	{
		std::lock_guard lk(g_lock);
		if (!g_calling.load()) return;
		if (g_pending && g_pending->call) g_pending.reset();
		g_calling = false;
		g_hide = true;
	}
}
