// HUD card (see hudcard.h).
//
// Verified in Starfield.exe 1.16.244 (Ghidra): UI::UpdateMenus (ID 99438) calls UI::AdvanceActiveMenus (ID 130455) at
// +0x228 and +0x2A1; the UI keeps its active menus at +0x430 (count) / +0x438 (array); a Scaleform movie's AS3 root
// is at Movie +0x18, and its vtable slot 0x2E is CreateObject (it logs "Exception in CreateObject"). IMenu +0x58 is
// the menu's root object (a GFx::Value), +0x88 its movie, +0xB0 its name.

#include "pch.h"
#include "hudcard.h"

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

	std::mutex                 g_lock;  // g_pending
	std::optional<HudCard::Card> g_pending;
	int                        g_pendingMs = 0;
	std::atomic_bool           g_work{ false };       // a card waits or is on screen
	std::atomic<long long>     g_hudSeen{ 0 };        // steady clock ticks when the HUD movie was last usable

	// the card on screen (UI update only)
	struct Shown
	{
		void*             movie = nullptr;  // the HUD movie it lives in
		GValue*           stage = nullptr;  // heap: dropped without release if the movie went away
		GValue*           box = nullptr;
		Clock::time_point start{}, end{};
		double            top = 0;
	} g_shown;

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

	// a text field in the game's fonts ("$MAIN_Font" maps to the language's own font); returns its text width
	double AddText(RE::Scaleform::GFx::ASMovieRootBase* a_root, GValue& a_box, const std::string& a_text, double a_size, std::uint32_t a_color,
		bool a_bold, double a_x, double a_y, double a_maxW, GValue* a_out = nullptr)
	{
		if (a_text.empty()) return 0;
		GValue tf, fmt;
		a_root->CreateObject(&tf, "flash.text.TextField");
		a_root->CreateObject(&fmt, "flash.text.TextFormat");
		if (!tf.IsObject() && !tf.IsDisplayObject()) return 0;
		fmt.SetMember("font", GValue(a_bold ? "$MAIN_Font_Bold" : "$MAIN_Font"));
		fmt.SetMember("size", GValue(a_size));
		fmt.SetMember("color", GValue(a_color));
		tf.SetMember("embedFonts", GValue(true));
		tf.SetMember("defaultTextFormat", fmt);
		tf.SetMember("selectable", GValue(false));
		tf.SetMember("mouseEnabled", GValue(false));
		tf.SetMember("multiline", GValue(false));
		tf.SetMember("wordWrap", GValue(false));
		tf.SetMember("autoSize", GValue("left"));
		tf.SetMember("text", GValue(a_text.c_str()));
		const double w = Number(tf, "textWidth", 0);
		if (a_maxW > 0 && w > a_maxW) {  // too long: cut at the card's edge
			tf.SetMember("autoSize", GValue("none"));
			tf.SetMember("width", GValue(a_maxW));
			tf.SetMember("height", GValue(a_size * 1.6));
		}
		tf.SetMember("x", GValue(a_x));
		tf.SetMember("y", GValue(a_y));
		Call(a_box, "addChild", { tf });
		if (a_out) *a_out = tf;
		return std::min(w, a_maxW > 0 ? a_maxW : w);
	}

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

	bool Build(RE::IMenu* a_hud, const HudCard::Card& a_card, int a_ms)
	{
		static int logs = 0;
		auto*      movie = a_hud->uiMovie.get();
		auto*      root = movie ? RootOf(movie) : nullptr;
		GValue     stage;
		if (!root || !a_hud->menuObj.GetMember("stage", &stage) || (!stage.IsObject() && !stage.IsDisplayObject())) {
			if (logs++ < 3) REX::WARN("hudcard: HUD movie not usable (root {}, menu object type {})", (void*)root, int(a_hud->menuObj.GetType()));
			return false;
		}
		const double sw = Number(stage, "stageWidth", 1920), sh = Number(stage, "stageHeight", 1080);
		const double k = std::max(0.5, sh / 1080.0);
		const double W = 560 * k, pad = 18 * k;
		const double fHead = 15 * k, fName = 26 * k, fScore = 18 * k, fQuote = 15 * k;
		const double yHead = pad, yName = yHead + fHead * 1.6, yScore = yName + fName * 1.45;
		const double yQuote = yScore + fScore * 1.6;
		const double H = (a_card.quote.empty() ? yQuote : yQuote + fQuote * 1.6) + pad * 0.6;

		auto* box = new GValue;
		root->CreateObject(box, "flash.display.Sprite");
		if (!box->IsObject() && !box->IsDisplayObject()) {
			delete box;
			if (logs++ < 3) REX::WARN("hudcard: could not create a Sprite");
			return false;
		}
		box->SetMember("mouseEnabled", GValue(false));
		box->SetMember("mouseChildren", GValue(false));
		GValue g;
		box->GetMember("graphics", &g);
		// panel, frame, the four-colour stripe
		Call(g, "lineStyle", { GValue(std::max(1.0, 1.5 * k)), GValue(std::uint32_t(0x4E5864)), GValue(1.0) });
		Call(g, "beginFill", { GValue(std::uint32_t(0x0B0E13)), GValue(0.9) });
		Call(g, "drawRect", { GValue(0.0), GValue(0.0), GValue(W), GValue(H) });
		Call(g, "endFill", {});
		Call(g, "lineStyle", {});
		constexpr std::uint32_t kStripe[4] = { 0xD6422C, 0xEA8B2C, 0xF3C63E, 0x3080C2 };
		for (int i = 0; i < 4; ++i) {
			Call(g, "beginFill", { GValue(kStripe[i]), GValue(1.0) });
			Call(g, "drawRect", { GValue(pad + i * 7 * k), GValue(yHead + fHead * 0.25), GValue(5 * k), GValue(fHead * 0.9) });
			Call(g, "endFill", {});
		}

		AddText(root, *box, a_card.head, fHead, 0xECECE6, false, pad + 32 * k, yHead - fHead * 0.15, 0);
		if (!a_card.tag.empty()) {
			GValue       tag;  // measured, then moved to the right edge
			const double tw = AddText(root, *box, a_card.tag, fHead, 0x969EA8, false, W - pad - 220 * k, yHead - fHead * 0.15, 220 * k, &tag);
			if (tw > 0) tag.SetMember("x", GValue(W - pad - tw - 4 * k));
		}
		AddText(root, *box, a_card.name, fName, 0xF2F2EC, true, pad, yName - fName * 0.15, W - 2 * pad);
		double sx = pad;
		if (a_card.stars > 0) {
			const double r = fScore * 0.5;
			const int    full = int(a_card.stars + 0.5f);
			for (int i = 0; i < 5; ++i) Star(g, sx + r + i * r * 2.3, yScore + fScore * 0.55, r, i < full ? 0xF3C63E : 0x4E5864);
			sx += 5 * r * 2.3 + 8 * k;
		}
		AddText(root, *box, a_card.score, fScore, 0xECECE6, false, sx, yScore - fScore * 0.1, 0);
		if (!a_card.quote.empty()) AddText(root, *box, a_card.quote, fQuote, 0x969EA8, false, pad, yQuote - fQuote * 0.1, W - 2 * pad);

		const double top = std::round(sh * 0.11);  // under the compass
		box->SetMember("x", GValue(std::round((sw - W) / 2)));
		box->SetMember("y", GValue(top - 24 * k));
		box->SetMember("alpha", GValue(0.0));
		Call(stage, "addChild", { *box });

		g_shown.movie = movie;
		g_shown.stage = new GValue(stage);
		g_shown.box = box;
		g_shown.start = Clock::now();
		g_shown.end = g_shown.start + std::chrono::milliseconds(a_ms);
		g_shown.top = top;
		if (logs++ < 3) REX::INFO("hudcard: card {}x{} on a {}x{} stage", int(W), int(H), int(sw), int(sh));
		return true;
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
		g_shown.box->SetMember("y", GValue(g_shown.top - 24.0 * (1.0 - e)));
		g_shown.box->SetMember("alpha", GValue(std::min(in, out)));
	}

	void Update(void* a_ui)
	{
		RE::IMenu* hud = FindHud(a_ui);
		void*      movie = hud ? hud->uiMovie.get() : nullptr;
		if (movie) g_hudSeen = Clock::now().time_since_epoch().count();
		if (!g_work.load()) return;

		if (g_shown.box && g_shown.movie != movie) Drop(false);  // the HUD was rebuilt (a load): its card is gone
		std::optional<HudCard::Card> card;
		int                          cardMs = 0;
		{
			std::lock_guard lk(g_lock);
			if (g_pending && movie) {
				card = std::move(g_pending);
				cardMs = g_pendingMs;
				g_pending.reset();
			}
		}
		if (card) {
			if (g_shown.box) Drop(true);
			Build(hud, *card, cardMs);
		}
		if (g_shown.box) Animate();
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
		std::lock_guard lk(g_lock);
		g_pending = std::move(a_card);
		g_pendingMs = std::max(a_ms, 1500);
		g_work = true;
		return true;
	}
}
