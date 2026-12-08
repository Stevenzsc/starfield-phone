// Music app, two sources (Settings::musicSource, the first row of the list):
//   own files: the track list (music.cpp plays Documents\My Games\Starfield\PhoneMusic), shuffle, the player with
//              progress, transport and volume; playback goes on with the phone put away
//   system media: the Windows media sessions (media.cpp, SMTC: Spotify, NetEase Cloud Music, a browser, ...) with
//              their title, artist and cover; play / pause, next, previous and shuffle go to the app playing
// List rows: source, shuffle, then the tracks (own files) or the sessions (system media).

#include "apps/apps.h"
#include "lang.h"
#include "media.h"
#include "music.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/svc/settings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	enum Screen
	{
		kList = 0,
		kPlayer,
	};

	enum Row  // list rows before the tracks / sessions
	{
		kRowSource,
		kRowShuffle,
		kRowCount,
	};

	constexpr int kIconMusic = 0xE8D6, kIconPlay = 0xE768, kIconPause = 0xE769, kIconPrev = 0xE892, kIconNext = 0xE893,
	              kIconShuffle = 0xE8B1;

	std::string MinSec(int a_ms)
	{
		char      buf[16];
		const int s = std::max(0, a_ms) / 1000;
		std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
		return buf;
	}

	bool SystemSource() { return Svc::Settings::Get().musicSource == 1; }

	// the cover area: a picture (cover fit) or the note icon on a panel, with the stripe badge
	void DrawCover(Canvas& c, int x, int y, int side, const std::uint8_t* a_px, int a_w, int a_h, bool a_lit)
	{
		Rect(c, x, y, side, side, kPanel, 0.95f);
		if (a_px) {
			Cover(c, x, y, side, side, a_px, a_w, a_h);
		} else if (HasIcon(kIconMusic)) {
			Icon(c, x + side / 2, y + side / 2, kIconMusic, side * 0.38f, a_lit ? kText : kDim);
		} else {
			TextCentered(c, x + side / 2, y + side / 2 - int(side * 0.2f), Tr("乐"), side * 0.36f, a_lit ? kText : kDim);
		}
		Frame(c, x, y, side, side, 1, kLine);
		const int bw = std::max(3, side / 40), gap = std::max(2, bw / 2);
		Stripes(c, x + side / 14, y + side - side / 14 - side / 5, bw, side / 5, gap);
	}

	// progress bar with the times under it; returns the row after it
	int DrawProgress(Canvas& c, int y, int a_pos, int a_len, float sf, int barH)
	{
		const int pad = Pad(c);
		Rect(c, pad, y, c.w - 2 * pad, barH, kPanel);
		if (a_len > 0) Rect(c, pad, y, int((c.w - 2 * pad) * std::clamp(float(a_pos) / float(a_len), 0.0f, 1.0f)), barH, kText);
		y += barH + int(sf * 0.4f);
		const auto pos = MinSec(a_pos), len = a_len > 0 ? MinSec(a_len) : std::string("--:--");
		Text(c, pad, y, pos.c_str(), sf, kDim);
		Text(c, c.w - pad - TextWidth(len.c_str(), sf), y, len.c_str(), sf, kDim);
		return y + int(sf * 1.6f);
	}

	// previous, play / pause (white block like a selection), next; a shuffle mark on the right; returns the row after
	int DrawTransport(Canvas& c, int y, float H, float W, bool a_playing, bool a_canPrev, bool a_canNext, bool a_shuffle)
	{
		const int bs = int(std::min(W * 0.18f, H * 0.075f));
		const int mid = c.w / 2;
		Rect(c, mid - bs / 2, y, bs, bs, kSelBg);
		const int playIcon = a_playing ? kIconPause : kIconPlay;
		if (HasIcon(playIcon)) Icon(c, mid, y + bs / 2, playIcon, bs * 0.5f, kSelText);
		else TextCentered(c, mid, y + int(bs * 0.2f), a_playing ? Tr("停") : Tr("播"), bs * 0.5f, kSelText);
		const int side2 = int(bs * 1.6f);
		for (int k = 0; k < 2; ++k) {
			const int  ccx = k == 0 ? mid - side2 : mid + side2;
			const bool can = k == 0 ? a_canPrev : a_canNext;
			Frame(c, ccx - bs / 2, y, bs, bs, 1, kLine);
			const int ic = k == 0 ? kIconPrev : kIconNext;
			if (HasIcon(ic)) Icon(c, ccx, y + bs / 2, ic, bs * 0.42f, can ? kText : kLine);
			else TextCentered(c, ccx, y + int(bs * 0.2f), k == 0 ? "‹" : "›", bs * 0.5f, can ? kText : kLine);
		}
		if (a_shuffle && HasIcon(kIconShuffle)) Icon(c, mid + side2 * 2 - bs / 3, y + bs / 2, kIconShuffle, bs * 0.34f, kStripe[1]);
		return y + bs + int(H * 0.025f);
	}

	// the empty own-files player / list: where to put music
	void DrawNoMusic(Canvas& c, int y, float H, float sf, const std::string& a_folder)
	{
		const int pad = Pad(c);
		TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有音乐"), std::max(16.0f, H * 0.05f), kText);
		int ty = y + int(H * 0.1f) + int(H * 0.08f);
		for (const auto& l : Wrap(Tr("把 mp3 / m4a / flac / wav / wma 文件放进这个文件夹，再打开音乐："), sf, c.w - 2 * pad)) {
			TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
			ty += int(sf * 1.4f);
		}
		ty += int(sf * 0.4f);
		for (const auto& l : Wrap(a_folder.empty() ? Tr("文档\\My Games\\Starfield\\PhoneMusic") : a_folder, sf * 0.9f, c.w - 2 * pad)) {
			TextCentered(c, c.w / 2, ty, l.c_str(), sf * 0.9f, kStripe[1]);
			ty += int(sf * 1.3f);
		}
	}

	// the empty system player / list: why there is nothing
	void DrawNoSession(Canvas& c, int y, float H, float sf, const Media::Status& a_m)
	{
		const int  pad = Pad(c);
		const bool failed = a_m.started && !a_m.available && !a_m.error.empty();
		TextCentered(c, c.w / 2, y + int(H * 0.1f), failed ? Tr("无法读取系统媒体") : Tr("没有正在播放的媒体"), std::max(16.0f, H * 0.05f), kText);
		int        ty = y + int(H * 0.1f) + int(H * 0.08f);
		const auto hint = failed ? a_m.error : std::string(Tr("在 Spotify、网易云音乐、浏览器等应用里播放后，会显示在这里。"));
		for (const auto& l : Wrap(hint, sf, c.w - 2 * pad)) {
			TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
			ty += int(sf * 1.4f);
		}
	}

	class MusicApp final : public OS::App
	{
	public:
		MusicApp() : App({ "music", "音乐", "乐", kIconMusic, 0.10f }) {}  // Audio icon (playback: Battery::kMusicDrain)

		void OnOpen() override
		{
			if (SystemSource()) {
				Media::Start();
				const auto m = Media::Get();
				m_sel = kRowCount + std::max(0, SessionIndex(m));
			} else {
				Music::Rescan();
				m_sel = kRowCount + std::max(0, Music::Get().index);  // the loaded track
			}
		}

		unsigned Seq() const override { return SystemSource() ? Media::Seq() : Music::Seq(); }  // progress, changes: redraw

		// home widget: the track, playing or paused, its progress
		bool HasCard() const override { return true; }
		bool GetCard(OS::Card& a_card) const override
		{
			std::string title, who;
			bool        playing = false;
			int         pos = 0, len = 0;
			if (SystemSource()) {
				const auto m = Media::Get();
				title = m.title, who = !m.artist.empty() ? m.artist : m.app;
				playing = m.playing, pos = m.posMs, len = m.lenMs;
			} else {
				const auto m = Music::Get();
				if (m.index >= 0 && m.index < int(m.titles.size())) title = m.titles[std::size_t(m.index)];
				playing = m.playing, pos = m.posMs, len = m.lenMs;
			}
			if (title.empty()) {
				a_card.text = Tr("未在播放");
				return true;
			}
			a_card.text = title;
			a_card.sub = std::string(playing ? Tr("播放中") : Tr("已暂停")) + (who.empty() ? "" : " · " + who);
			if (len > 0) a_card.bar = std::clamp(float(pos) / float(len), 0.0f, 1.0f);
			return true;
		}

		bool OnPoint(int a_id) override
		{
			if (Screen() != kList || a_id < 0) return false;
			m_sel = a_id;
			return true;
		}

		bool OnKey(OS::Key a_key) override
		{
			if (Screen() == kPlayer) return SystemSource() ? SystemPlayerKey(a_key) : PlayerKey(a_key);
			return ListKey(a_key);
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kPlayer) {
				if (SystemSource()) DrawSystemPlayer(c, a_y);
				else DrawPlayer(c, a_y);
			} else {
				DrawList(c, a_y);
			}
		}

	private:
		int m_sel = kRowCount;  // selected list row (kRowSource, kRowShuffle, then the items)
		int m_first = 0;        // first list row shown

		static int SessionIndex(const Media::Status& a_m)
		{
			for (int i = 0; i < int(a_m.sessions.size()); ++i) {
				if (a_m.sessions[std::size_t(i)].id == a_m.id) return i;
			}
			return -1;
		}

		int ItemCount() const { return SystemSource() ? int(Media::Get().sessions.size()) : int(Music::Get().titles.size()); }

		void SetSource(bool a_system)
		{
			auto v = Svc::Settings::Get();
			v.musicSource = a_system ? 1 : 0;
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			if (a_system) {
				if (Music::Get().playing) Music::Toggle();  // one player at a time: pause the own files
				Media::Start();
			} else {
				Music::Rescan();
			}
		}

		bool ListKey(OS::Key a_key)
		{
			const int rows = kRowCount + ItemCount();
			switch (a_key) {
			case OS::Key::kUp: m_sel = (std::clamp(m_sel, 0, rows - 1) + rows - 1) % rows; return true;
			case OS::Key::kDown: m_sel = (std::clamp(m_sel, 0, rows - 1) + 1) % rows; return true;
			case OS::Key::kEnter:
				if (m_sel == kRowSource) {
					SetSource(!SystemSource());
					return true;
				}
				if (m_sel == kRowShuffle) {
					if (SystemSource()) {
						const auto m = Media::Get();
						if (!m.canShuffle) return false;
						Media::SetShuffle(!m.shuffle);
					} else {
						auto v = Svc::Settings::Get();
						v.musicShuffle = !v.musicShuffle;
						Svc::Settings::Set(v);  // applies Music::SetShuffle
						Svc::Settings::Changed();
					}
					return true;
				}
				if (m_sel - kRowCount >= ItemCount()) return false;
				if (SystemSource()) {
					const auto m = Media::Get();
					Media::Select(m.sessions[std::size_t(m_sel - kRowCount)].id);
				} else {
					Music::Play(m_sel - kRowCount);  // the loaded one plays on
				}
				Push(kPlayer);
				return true;
			case OS::Key::kRight:  // the player, for what is loaded
				if (SystemSource() ? Media::Get().id.empty() : Music::Get().index < 0) return false;
				Push(kPlayer);
				return true;
			default: return false;
			}
		}

		bool PlayerKey(OS::Key a_key)
		{
			switch (a_key) {
			case OS::Key::kLeft: Music::Prev(); return true;
			case OS::Key::kRight: Music::Next(); return true;
			case OS::Key::kEnter: Music::Toggle(); return true;
			case OS::Key::kUp:
			case OS::Key::kDown: {
				auto v = Svc::Settings::Get();
				v.musicVolume += a_key == OS::Key::kUp ? 10 : -10;
				Svc::Settings::Set(v);
				Svc::Settings::Changed();
				return true;
			}
			case OS::Key::kBack:  // the list, on the loaded track
				m_sel = kRowCount + std::max(0, Music::Get().index);
				Pop();
				return true;
			default: return false;
			}
		}

		bool SystemPlayerKey(OS::Key a_key)
		{
			const auto m = Media::Get();
			switch (a_key) {
			case OS::Key::kLeft:
				if (!m.canPrev) return false;
				Media::Prev();
				return true;
			case OS::Key::kRight:
				if (!m.canNext) return false;
				Media::Next();
				return true;
			case OS::Key::kEnter:
				if (!m.canToggle) return false;
				Media::Toggle();
				return true;
			case OS::Key::kBack:
				m_sel = kRowCount + std::max(0, SessionIndex(m));
				Pop();
				return true;
			default: return false;
			}
		}

		// own files: cover, title, progress, transport controls, volume, the next tracks (play order)
		void DrawPlayer(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  m = Music::Get();
			const int   n = int(m.titles.size());
			const bool  playing = m.playing && m.index >= 0;
			const int   bottom = n ? Prompts(c, { { "←→", Tr("切歌") }, { "Enter", playing ? Tr("暂停") : Tr("播放") }, { "↑↓", Tr("音量") }, { Tr("退格"), Tr("返回") } }) :
			                         Prompts(c, { { Tr("退格"), Tr("返回") } });
			char        note[32] = "";
			if (n) std::snprintf(note, sizeof(note), "%d / %d", std::max(0, m.index) + 1, n);
			int         y = Header(c, a_y, Tr("音乐"), n ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.8f;
			if (!n) {
				DrawNoMusic(c, y, H, sf, m.folder);
				return;
			}
			const int side = int(std::min(W * 0.56f, (bottom - y) * 0.42f));
			DrawCover(c, (c.w - side) / 2, y + int(H * 0.005f), side, nullptr, 0, 0, playing);
			y += int(H * 0.005f) + side + int(H * 0.025f);
			const std::string title = m.index >= 0 ? m.titles[std::size_t(m.index)] : m.titles[0];
			TextCentered(c, c.w / 2, y, Fit(title, f * 1.1f, c.w - 2 * pad).c_str(), f * 1.1f, kText);
			y += int(f * 1.55f);
			const std::string state = !m.error.empty() ? m.error : m.index < 0 ? Tr("未播放") : playing ? Tr("正在播放") : Tr("已暂停");
			TextCentered(c, c.w / 2, y, Fit(state, sf, c.w - 2 * pad).c_str(), sf, !m.error.empty() ? kWarn : playing ? kStripe[1] : kDim);
			y += int(sf * 1.8f);
			const int barH = std::max(3, int(H * 0.007f));
			y = DrawProgress(c, y, m.posMs, m.lenMs, sf, barH);
			y = DrawTransport(c, y, H, W, playing, true, true, m.shuffle);
			// volume
			char vol[16];
			std::snprintf(vol, sizeof(vol), Tr("音量 %d%%"), m.volume);
			Text(c, pad, y, vol, sf, kDim);
			const int vx = pad + TextWidth(Tr("音量 100%"), sf) + int(sf);
			const int vy = y + int(sf * 0.55f);
			Rect(c, vx, vy, c.w - pad - vx, barH, kPanel);
			Rect(c, vx, vy, int((c.w - pad - vx) * m.volume / 100.0f), barH, kText);
			y += int(sf * 1.9f);
			// up next, in play order
			const int limit = bottom - int(H * 0.01f);
			const int on = int(m.order.size());
			if (on > 1 && y + int(sf * 1.6f) * 2 <= limit) {
				Text(c, pad, y, Tr("接下来"), sf * 0.92f, kStripe[1]);
				const int gw = TextWidth(Tr("接下来"), sf * 0.92f) + int(sf * 0.6f);
				Rect(c, pad + gw, y + int(sf * 0.6f), c.w - 2 * pad - gw, 1, kLine);
				y += int(sf * 1.6f);
				const auto cur = std::find(m.order.begin(), m.order.end(), m.index);
				const int  at = cur == m.order.end() ? -1 : int(cur - m.order.begin());
				for (int k = 1; k < on && y + int(sf * 1.45f) <= limit; ++k) {
					const int i = m.order[std::size_t((at + k + on) % on)];
					if (i < 0 || i >= n) continue;
					Text(c, pad, y, Fit(m.titles[std::size_t(i)], sf, c.w - 2 * pad).c_str(), sf, kDim);
					y += int(sf * 1.45f);
				}
			}
		}

		// system media: the session's cover, title, artist and app, position, transport; the volume is the app's own
		void DrawSystemPlayer(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  m = Media::Get();
			const bool  has = !m.id.empty();
			const int   bottom = has ? Prompts(c, { { "←→", Tr("切歌") }, { "Enter", m.playing ? Tr("暂停") : Tr("播放") }, { Tr("退格"), Tr("返回") } }) :
			                           Prompts(c, { { Tr("退格"), Tr("返回") } });
			int         y = Header(c, a_y, Tr("音乐"), has ? Tr(m.app.c_str()) : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.8f;
			if (!has) {
				DrawNoSession(c, y, H, sf, m);
				return;
			}
			const int side = int(std::min(W * 0.62f, (bottom - y) * 0.46f));
			DrawCover(c, (c.w - side) / 2, y + int(H * 0.005f), side, m.cover ? m.cover->data() : nullptr, m.coverW, m.coverH, m.playing);
			y += int(H * 0.005f) + side + int(H * 0.025f);
			TextCentered(c, c.w / 2, y, Fit(m.title.empty() ? std::string(Tr("未知")) : m.title, f * 1.1f, c.w - 2 * pad).c_str(), f * 1.1f, kText);
			y += int(f * 1.55f);
			std::string by = m.artist;
			if (!m.album.empty() && m.album != m.title) by += (by.empty() ? "" : " · ") + m.album;
			TextCentered(c, c.w / 2, y, Fit(by.empty() ? std::string(m.playing ? Tr("正在播放") : Tr("已暂停")) : by, sf, c.w - 2 * pad).c_str(), sf,
				m.playing ? kStripe[1] : kDim);
			y += int(sf * 1.8f);
			if (m.lenMs > 0) y = DrawProgress(c, y, m.posMs, m.lenMs, sf, std::max(3, int(H * 0.007f)));
			y = DrawTransport(c, y, H, W, m.playing, m.canPrev, m.canNext, m.shuffle);
			char vol[96];
			std::snprintf(vol, sizeof(vol), Tr("音量在 %s 里调节"), Tr(m.app.c_str()));
			TextCentered(c, c.w / 2, y, Fit(vol, sf * 0.9f, c.w - 2 * pad).c_str(), sf * 0.9f, kDim);
		}

		// source and shuffle rows, then the tracks or the sessions
		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const bool  system = SystemSource();
			const auto  mm = Music::Get();
			const auto  ms = system ? Media::Get() : Media::Status{};
			const int   n = system ? int(ms.sessions.size()) : int(mm.titles.size());
			const int   rows = kRowCount + n;
			const int   sel = std::clamp(m_sel, 0, rows - 1);
			const bool  loaded = system ? !ms.id.empty() : mm.index >= 0;
			const char* enter = sel < kRowCount ? Tr("切换") : Tr("播放");
			const int   bottom = loaded ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", enter }, { "→", Tr("正在播放") }, { Tr("退格"), Tr("返回") } }) :
			                              Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", enter }, { Tr("退格"), Tr("返回") } });
			char        note[32] = "";
			if (!system && n) std::snprintf(note, sizeof(note), Tr("%d 首"), n);
			int         y = Header(c, a_y, Tr("音乐"), *note ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			const int   limit = bottom - int(H * 0.01f);
			const int   inner = int(W * 0.03f);
			const int   rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int   visible = std::max(1, (limit - y) / rowH);
			// scroll only as far as the selection needs (a list that kept it centred moved under the mouse cursor)
			const int   first = std::clamp(std::clamp(m_first, sel - visible + 1, sel), 0, std::max(0, rows - visible));
			m_first = first;
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
			for (int i = first, yy = y; i < rows && yy + rowH <= limit + 2; ++i, yy += rowH) {
				if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, i == kRowCount - 1 ? 1.0f : 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			const int numW = TextWidth("000", sf) + inner;
			for (int i = first; i < rows && y + rowH <= limit + 2; ++i, y += rowH) {
				const bool on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				RowMark(i, y);
				Hit(i, { pad, y, c.w - 2 * pad, rowH - 4 });
				const Rgb fg = on ? kSelText : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int ty = y + int(H * 0.008f), nx = pad + inner;
				if (i < kRowCount) {  // a setting: label, value right
					const bool  shuffle = system ? ms.shuffle : Svc::Settings::Get().musicShuffle;
					const char* label = i == kRowSource ? Tr("音源") : Tr("随机播放");
					const char* value = i == kRowSource ? (system ? Tr("系统媒体") : Tr("本地音乐")) :
					                    system && !ms.canShuffle ? "—" : shuffle ? Tr("开") : Tr("关");
					const int   my = y + (rowH - 4 - int(f * 1.25f)) / 2;
					Text(c, nx, my, label, f, fg);
					Text(c, c.w - pad - inner - TextWidth(value, f), my, value, f, on ? kSelText : kStripe[1]);
					continue;
				}
				const int  k = i - kRowCount;
				const int  tx = nx + numW;
				const bool cur = system ? ms.sessions[std::size_t(k)].id == ms.id : k == mm.index;
				if (cur && HasIcon(kIconMusic)) {
					Icon(c, nx + int(sf * 0.5f), ty + int(f * 0.6f), kIconMusic, sf, on ? kSelText : kStripe[1]);
				} else {
					const auto num = std::to_string(k + 1);
					Text(c, nx, ty + int(f * 0.12f), num.c_str(), sf, dim);
				}
				const std::string name = system ? std::string(Tr(ms.sessions[std::size_t(k)].app.c_str())) : mm.titles[std::size_t(k)];
				Text(c, tx, ty, Fit(name, f, c.w - pad - inner - tx).c_str(), f, on ? kSelText : cur ? kStripe[1] : kText);
				std::string sub;
				if (cur && system) sub = ms.title.empty() ? std::string(ms.playing ? Tr("正在播放") : Tr("已暂停")) : ms.title + (ms.artist.empty() ? "" : " · " + ms.artist);
				else if (cur) sub = (mm.playing ? Tr("正在播放") : Tr("已暂停")) + (mm.lenMs > 0 ? " · " + MinSec(mm.posMs) + " / " + MinSec(mm.lenMs) : std::string{});
				if (!sub.empty()) Text(c, tx, ty + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, on ? dim : kStripe[1]);
			}
			// nothing to list: say why under the two rows
			if (!n && y + int(H * 0.2f) < limit) {
				if (system) DrawNoSession(c, y - int(H * 0.08f), H, sf, ms);
				else DrawNoMusic(c, y - int(H * 0.08f), H, sf, mm.folder);
			} else if (!system && !mm.error.empty()) {
				TextCentered(c, c.w / 2, limit - int(sf * 1.4f), Fit(mm.error, sf, c.w - 2 * pad).c_str(), sf, kWarn);
			}
		}
	};
}

namespace Apps
{
	OS::App& MusicApp()
	{
		static ::MusicApp app;
		return app;
	}
}
