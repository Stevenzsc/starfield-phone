// HUD card (see hudcard.h).
//
// Verified in Starfield.exe 1.16.244 (Ghidra): UI::UpdateMenus (ID 99438) calls UI::AdvanceActiveMenus (ID 130455) at
// +0x228 and +0x2A1; the UI keeps its active menus at +0x430 (count) / +0x438 (array); a Scaleform movie's AS3 root
// is at Movie +0x18, and its vtable slot 0x2E is CreateObject (it logs "Exception in CreateObject"). IMenu +0x58 is
// the menu's root object (a GFx::Value), +0x88 its movie, +0xB0 its name.
//
// The text is not a TextField: the game's font library follows the game's language (an English game has no CJK
// glyphs), while the phone's language can differ. It is drawn with the phone's own fonts (os/gfx.h) into an ARGB
// layer when the card is queued, and copied into a BitmapData a few thousand pixels per UI update (only the pixels
// text covers). Panel, stripe and stars are vector shapes.

#include "pch.h"
#include "hudcard.h"
#include "os/gfx.h"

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

	// layout, in stage units of a 1080-line stage; the text layer is drawn kRes times larger
	constexpr double kRes = 2.0;
	constexpr double kW = 560, kPad = 18, kHead = 15, kName = 26, kScore = 18, kQuote = 15;
	constexpr int    kPixelsPerUpdate = 6000;

	struct Prepared
	{
		double                     h = 0;      // card height
		int                        lw = 0, lh = 0;  // text layer size (pixels)
		std::vector<std::uint32_t> at;         // covered pixels: y * lw + x
		std::vector<std::uint32_t> argb;       // their colours
		double                     starX = 0, starY = 0, starR = 0;
		int                        stars = -1;  // filled stars, -1: none drawn
		double                     stripeY = 0;
		int                        ms = 0;
	};

	std::mutex              g_lock;  // g_pending
	std::optional<Prepared> g_pending;
	std::atomic_bool        g_work{ false };  // a card waits or is on screen
	std::atomic<long long>  g_hudSeen{ 0 };   // steady clock ticks when the HUD movie was last seen

	// the card on screen (UI update only)
	struct Shown
	{
		void*             movie = nullptr;  // the HUD movie it lives in
		GValue*           stage = nullptr;  // heap: dropped without release if the movie went away
		GValue*           box = nullptr;
		GValue*           bitmap = nullptr;  // BitmapData being filled
		Prepared          card;
		std::size_t       filled = 0;
		bool              running = false;  // filled: sliding in / showing / fading
		Clock::time_point start{}, end{};
		double            top = 0;
	} g_shown;

	// ---- the text layer (game thread) ----

	std::string Fit(const std::string& a_text, float a_px, int a_maxW)
	{
		if (Gfx::TextWidth(a_text.c_str(), a_px) <= a_maxW) return a_text;
		std::string s = a_text;
		while (!s.empty()) {
			std::size_t cut = s.size() - 1;
			while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;  // a whole UTF-8 character
			s.erase(cut);
			if (Gfx::TextWidth((s + "…").c_str(), a_px) <= a_maxW) return s + "…";
		}
		return s;
	}

	void Layer(Gfx::Canvas& a_mask, std::vector<std::uint32_t>& a_out, const std::string& a_text, double a_x, double a_y, double a_px,
		std::uint32_t a_rgb)
	{
		if (a_text.empty()) return;
		std::fill(a_mask.px.begin(), a_mask.px.end(), std::uint8_t(0));
		Gfx::Text(a_mask, int(a_x * kRes), int(a_y * kRes), a_text.c_str(), float(a_px * kRes), { 255, 255, 255 });
		for (std::size_t i = 0, n = a_out.size(); i < n; ++i) {
			const std::uint8_t c = a_mask.px[i * 4];
			if (c) a_out[i] = (std::uint32_t(c) << 24) | a_rgb;
		}
	}

	Prepared Prepare(const HudCard::Card& a_card, int a_ms)
	{
		Prepared p;
		p.ms = a_ms;
		const double yHead = kPad, yName = yHead + kHead * 1.6, yScore = yName + kName * 1.45, yQuote = yScore + kScore * 1.6;
		p.h = (a_card.quote.empty() ? yQuote : yQuote + kQuote * 1.6) + kPad * 0.6;
		p.lw = int(kW * kRes);
		p.lh = int(p.h * kRes);
		p.stripeY = yHead + kHead * 0.2;

		Gfx::Canvas mask;
		mask.Resize(p.lw, p.lh);
		std::vector<std::uint32_t> layer(std::size_t(p.lw) * std::size_t(p.lh), 0);
		const auto px = [](double a_size) { return float(a_size * kRes); };
		const int  inner = int((kW - 2 * kPad) * kRes);

		Layer(mask, layer, a_card.head, kPad + 32, yHead, kHead, 0xECECE6);
		if (!a_card.tag.empty()) {
			const auto tag = Fit(a_card.tag, px(kHead), int(260 * kRes));
			const double tw = Gfx::TextWidth(tag.c_str(), px(kHead)) / kRes;
			Layer(mask, layer, tag, kW - kPad - tw, yHead, kHead, 0x969EA8);
		}
		Layer(mask, layer, Fit(a_card.name, px(kName), inner), kPad, yName, kName, 0xF2F2EC);
		double sx = kPad;
		if (a_card.stars > 0) {
			p.starR = kScore * 0.5;
			p.starX = kPad;
			p.starY = yScore + kScore * 0.55;
			p.stars = int(a_card.stars + 0.5f);
			sx += 5 * p.starR * 2.3 + 8;
		}
		Layer(mask, layer, a_card.score, sx, yScore, kScore, 0xECECE6);
		if (!a_card.quote.empty()) Layer(mask, layer, Fit(a_card.quote, px(kQuote), inner), kPad, yQuote, kQuote, 0x969EA8);

		for (std::size_t i = 0; i < layer.size(); ++i) {
			if (layer[i]) p.at.push_back(std::uint32_t(i)), p.argb.push_back(layer[i]);
		}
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
			delete g_shown.bitmap;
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
		GValue bdArgs[4] = { GValue(a_card.lw), GValue(a_card.lh), GValue(true), GValue(std::uint32_t(0)) };
		auto*  bd = new GValue;
		root->CreateObject(bd, "flash.display.BitmapData", bdArgs, 4);
		GValue bmp;
		root->CreateObject(&bmp, "flash.display.Bitmap", bd, 1);
		if (!Usable(*box) || !Usable(*bd) || !Usable(bmp)) {
			delete box;
			delete bd;
			if (logs++ < 3) REX::WARN("hudcard: could not create the card's display objects");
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
			Call(g, "drawRect", { GValue(kPad + i * 7.0), GValue(a_card.stripeY), GValue(5.0), GValue(kHead * 0.9) });
			Call(g, "endFill", {});
		}
		for (int i = 0; a_card.stars >= 0 && i < 5; ++i) {
			Star(g, a_card.starX + a_card.starR + i * a_card.starR * 2.3, a_card.starY, a_card.starR,
				i < a_card.stars ? 0xF3C63E : 0x4E5864);
		}
		bmp.SetMember("smoothing", GValue(true));
		bmp.SetMember("scaleX", GValue(1.0 / kRes));
		bmp.SetMember("scaleY", GValue(1.0 / kRes));
		Call(*box, "addChild", { bmp });

		const double top = std::round(sh * 0.11);  // under the compass
		box->SetMember("scaleX", GValue(k));
		box->SetMember("scaleY", GValue(k));
		box->SetMember("x", GValue(std::round((sw - W * k) / 2)));
		box->SetMember("y", GValue(top - 24 * k));
		box->SetMember("alpha", GValue(0.0));
		Call(stage, "addChild", { *box });

		if (logs++ < 3) REX::INFO("hudcard: card {}x{} ({} text pixels) on a {}x{} stage", int(W * k), int(H * k), a_card.at.size(), int(sw), int(sh));
		g_shown.movie = movie;
		g_shown.stage = new GValue(stage);
		g_shown.box = box;
		g_shown.bitmap = bd;
		g_shown.card = std::move(a_card);
		g_shown.filled = 0;
		g_shown.running = false;
		g_shown.top = top;
		return true;
	}

	// copy the next text pixels into the bitmap; true once all are in
	bool Fill()
	{
		auto&             c = g_shown.card;
		const std::size_t end = std::min(c.at.size(), g_shown.filled + kPixelsPerUpdate);
		GValue            args[3];
		for (std::size_t i = g_shown.filled; i < end; ++i) {
			args[0] = GValue(double(c.at[i] % std::uint32_t(c.lw)));
			args[1] = GValue(double(c.at[i] / std::uint32_t(c.lw)));
			args[2] = GValue(c.argb[i]);
			g_shown.bitmap->Invoke("setPixel32", nullptr, args, 3);
		}
		g_shown.filled = end;
		return end >= c.at.size();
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
			if (!g_pending) g_work = false;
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
		if (!seen || Clock::now().time_since_epoch().count() - seen > std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(2)).count())
			return false;
		auto p = Prepare(a_card, std::max(a_ms, 1500));  // drawn here, on the caller's thread
		std::lock_guard lk(g_lock);
		g_pending = std::move(p);
		g_work = true;
		return true;
	}
}
