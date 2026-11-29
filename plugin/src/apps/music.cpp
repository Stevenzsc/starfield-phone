// Music app: the track list (music.cpp plays Data\SFSE\Plugins\PhoneTest\music\*), and the player with the cover,
// progress, transport controls and volume. Playback goes on with the phone put away.

#include "apps/apps.h"
#include "lang.h"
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

	std::string MinSec(int a_ms)
	{
		char      buf[16];
		const int s = std::max(0, a_ms) / 1000;
		std::snprintf(buf, sizeof(buf), "%d:%02d", s / 60, s % 60);
		return buf;
	}

	class MusicApp final : public OS::App
	{
	public:
		MusicApp() : App({ "music", "音乐", "乐", 0xE8D6, 0.10f }) {}  // Audio icon (playback: Battery::kMusicDrain)

		void OnOpen() override
		{
			Music::Rescan();
			m_sel = std::max(0, Music::Get().index);  // the loaded track
		}

		unsigned Seq() const override { return Music::Seq(); }  // progress, track changes: redraw

		bool OnKey(OS::Key a_key) override
		{
			const auto m = Music::Get();
			const int  n = int(m.titles.size());
			if (Screen() == kPlayer) {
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
					m_sel = std::max(0, m.index);
					Pop();
					return true;
				default: return false;
				}
			}
			switch (a_key) {
			case OS::Key::kUp:
				if (!n) return false;
				m_sel = (std::clamp(m_sel, 0, n - 1) + n - 1) % n;
				return true;
			case OS::Key::kDown:
				if (!n) return false;
				m_sel = (std::clamp(m_sel, 0, n - 1) + 1) % n;
				return true;
			case OS::Key::kEnter:  // play the selected track (the loaded one plays on) and show the player
				if (!n) return false;
				m_sel = std::clamp(m_sel, 0, n - 1);
				Music::Play(m_sel);
				Push(kPlayer);
				return true;
			case OS::Key::kRight:  // the player, for the loaded track
				if (m.index < 0) return false;
				Push(kPlayer);
				return true;
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			if (Screen() == kPlayer) DrawPlayer(c, a_y);
			else DrawList(c, a_y);
		}

	private:
		int m_sel = 0;  // selected track on the list

		// cover, title, progress, transport controls, volume, the next tracks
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
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有音乐"), std::max(16.0f, H * 0.05f), kText);
				int ty = y + int(H * 0.1f) + int(H * 0.08f);
				for (const auto& l : Wrap(Tr("把 mp3 / wav / wma 文件放进这个文件夹，再打开音乐："), sf, c.w - 2 * pad)) {
					TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
					ty += int(sf * 1.4f);
				}
				ty += int(sf * 0.4f);
				for (const auto& l : Wrap(m.folder.empty() ? Tr("文档\\My Games\\Starfield\\PhoneMusic") : m.folder, sf * 0.9f, c.w - 2 * pad)) {
					TextCentered(c, c.w / 2, ty, l.c_str(), sf * 0.9f, kStripe[1]);
					ty += int(sf * 1.3f);
				}
				return;
			}
			// cover: dark panel, frame, big note, the stripe badge in a corner
			const int side = int(std::min(W * 0.56f, (bottom - y) * 0.42f));
			const int cx0 = (c.w - side) / 2, cy0 = y + int(H * 0.005f);
			Rect(c, cx0, cy0, side, side, kPanel, 0.95f);
			Frame(c, cx0, cy0, side, side, 1, kLine);
			if (HasIcon(0xE8D6)) Icon(c, cx0 + side / 2, cy0 + side / 2, 0xE8D6, side * 0.38f, playing ? kText : kDim);
			else TextCentered(c, cx0 + side / 2, cy0 + side / 2 - int(side * 0.2f), Tr("乐"), side * 0.36f, playing ? kText : kDim);
			const int bw = std::max(3, side / 40), gap = std::max(2, bw / 2);
			Stripes(c, cx0 + side / 14, cy0 + side - side / 14 - side / 5, bw, side / 5, gap);
			y = cy0 + side + int(H * 0.025f);
			// title and state
			const std::string title = m.index >= 0 ? m.titles[m.index] : m.titles[0];
			TextCentered(c, c.w / 2, y, Fit(title, f * 1.1f, c.w - 2 * pad).c_str(), f * 1.1f, kText);
			y += int(f * 1.55f);
			const std::string state = !m.error.empty() ? m.error : m.index < 0 ? Tr("未播放") : playing ? Tr("正在播放") : Tr("已暂停");
			TextCentered(c, c.w / 2, y, Fit(state, sf, c.w - 2 * pad).c_str(), sf, !m.error.empty() ? kWarn : playing ? kStripe[1] : kDim);
			y += int(sf * 1.8f);
			// progress
			const int barH = std::max(3, int(H * 0.007f));
			Rect(c, pad, y, c.w - 2 * pad, barH, kPanel);
			if (m.lenMs > 0) {
				Rect(c, pad, y, int((c.w - 2 * pad) * std::clamp(float(m.posMs) / float(m.lenMs), 0.0f, 1.0f)), barH, kText);
			}
			y += barH + int(sf * 0.4f);
			const auto pos = MinSec(m.posMs), len = MinSec(m.lenMs);
			Text(c, pad, y, pos.c_str(), sf, kDim);
			Text(c, c.w - pad - TextWidth(len.c_str(), sf), y, len.c_str(), sf, kDim);
			y += int(sf * 1.6f);
			// transport: previous, play / pause (white block like a selection), next
			const int bs = int(std::min(W * 0.18f, H * 0.075f));
			const int mid = c.w / 2;
			const int by = y;
			Rect(c, mid - bs / 2, by, bs, bs, kSelBg);
			const int playIcon = playing ? 0xE769 : 0xE768;
			if (HasIcon(playIcon)) Icon(c, mid, by + bs / 2, playIcon, bs * 0.5f, kSelText);
			else TextCentered(c, mid, by + int(bs * 0.2f), playing ? Tr("停") : Tr("播"), bs * 0.5f, kSelText);
			const int side2 = int(bs * 1.6f);
			for (int k = 0; k < 2; ++k) {
				const int ccx = k == 0 ? mid - side2 : mid + side2;
				Frame(c, ccx - bs / 2, by, bs, bs, 1, kLine);
				const int ic = k == 0 ? 0xE892 : 0xE893;
				if (HasIcon(ic)) Icon(c, ccx, by + bs / 2, ic, bs * 0.42f, kText);
				else TextCentered(c, ccx, by + int(bs * 0.2f), k == 0 ? "‹" : "›", bs * 0.5f, kText);
			}
			y = by + bs + int(H * 0.025f);
			// volume
			char vol[16];
			std::snprintf(vol, sizeof(vol), Tr("音量 %d%%"), m.volume);
			Text(c, pad, y, vol, sf, kDim);
			const int vx = pad + TextWidth(Tr("音量 100%"), sf) + int(sf);
			const int vy = y + int(sf * 0.55f);
			Rect(c, vx, vy, c.w - pad - vx, barH, kPanel);
			Rect(c, vx, vy, int((c.w - pad - vx) * m.volume / 100.0f), barH, kText);
			y += int(sf * 1.9f);
			// up next
			const int limit = bottom - int(H * 0.01f);
			if (n > 1 && y + int(sf * 1.6f) * 2 <= limit) {
				Text(c, pad, y, Tr("接下来"), sf * 0.92f, kStripe[1]);
				const int gw = TextWidth(Tr("接下来"), sf * 0.92f) + int(sf * 0.6f);
				Rect(c, pad + gw, y + int(sf * 0.6f), c.w - 2 * pad - gw, 1, kLine);
				y += int(sf * 1.6f);
				for (int k = 1; k < n && y + int(sf * 1.45f) <= limit; ++k) {
					const auto& t = m.titles[(std::max(0, m.index) + k) % n];
					Text(c, pad, y, Fit(t, sf, c.w - 2 * pad).c_str(), sf, kDim);
					y += int(sf * 1.45f);
				}
			}
			(void)s;
		}

		void DrawList(Canvas& c, int a_y)
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const auto  m = Music::Get();
			const int   n = int(m.titles.size());
			const bool  loaded = m.index >= 0 && m.index < n;
			const int   bottom = !n     ? Prompts(c, { { Tr("退格"), Tr("返回") } }) :
			                     loaded ? Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("播放") }, { "→", Tr("正在播放") }, { Tr("退格"), Tr("返回") } }) :
			                              Prompts(c, { { "↑↓", Tr("选择") }, { "Enter", Tr("播放") }, { Tr("退格"), Tr("返回") } });
			char        note[32] = "";
			if (n) std::snprintf(note, sizeof(note), Tr("%d 首"), n);
			int         y = Header(c, a_y, Tr("音乐"), n ? note : nullptr);
			const float f = std::max(13.0f, H * 0.042f), sf = f * 0.78f;
			if (!n) {
				TextCentered(c, c.w / 2, y + int(H * 0.1f), Tr("没有音乐"), std::max(16.0f, H * 0.05f), kText);
				int ty = y + int(H * 0.1f) + int(H * 0.08f);
				for (const auto& l : Wrap(Tr("把 mp3 / m4a / flac / wav / wma 文件放进这个文件夹，再打开音乐："), sf, c.w - 2 * pad)) {
					TextCentered(c, c.w / 2, ty, l.c_str(), sf, kDim);
					ty += int(sf * 1.4f);
				}
				ty += int(sf * 0.4f);
				for (const auto& l : Wrap(m.folder.empty() ? Tr("文档\\My Games\\Starfield\\PhoneMusic") : m.folder, sf * 0.9f, c.w - 2 * pad)) {
					TextCentered(c, c.w / 2, ty, l.c_str(), sf * 0.9f, kStripe[1]);
					ty += int(sf * 1.3f);
				}
				return;
			}
			if (!m.error.empty()) {
				TextCentered(c, c.w / 2, y, Fit(m.error, sf, c.w - 2 * pad).c_str(), sf, kWarn);
				y += int(sf * 1.6f);
			}
			const int limit = bottom - int(H * 0.01f);
			const int inner = int(W * 0.03f);
			const int rowH = int(f * 1.35f + sf * 1.35f + H * 0.02f);
			const int sel = std::clamp(m_sel, 0, n - 1);
			const int visible = std::max(1, (limit - y) / rowH);
			const int first = std::clamp(sel - visible / 2, 0, std::max(0, n - visible));
			ListArea(y, limit + 2);
			const FRect box = SelBox(SelId(), { pad, y + (sel - first) * rowH, c.w - 2 * pad, rowH - 4 });
			for (int i = first, yy = y; i < n && yy + rowH <= limit + 2; ++i, yy += rowH) {
				if (!Covered(box, pad, yy, c.w - 2 * pad, rowH - 4)) Rect(c, pad, yy + rowH - 3, c.w - 2 * pad, 1, kLine, 0.7f);
			}
			Rect(c, int(std::lround(box.x)), int(std::lround(box.y)), int(std::lround(box.w)), int(std::lround(box.h)), kSelBg);
			const int numW = TextWidth("000", sf) + inner;
			for (int i = first; i < n && y + rowH <= limit + 2; ++i) {
				const bool on = Covered(box, pad, y, c.w - 2 * pad, rowH - 4);
				const bool cur = i == m.index;
				RowMark(i, y);
				const Rgb fg = on ? kSelText : cur ? kStripe[1] : kText, dim = on ? Rgb{ 70, 76, 84 } : kDim;
				const int nx = pad + inner, ty = y + int(H * 0.008f);
				// number, or a note for the loaded track
				if (cur && HasIcon(0xE8D6)) {
					Icon(c, nx + int(sf * 0.5f), ty + int(f * 0.6f), 0xE8D6, sf, fg);
				} else {
					const auto num = std::to_string(i + 1);
					Text(c, nx, ty + int(f * 0.12f), num.c_str(), sf, dim);
				}
				const int tx = nx + numW;
				Text(c, tx, ty, Fit(m.titles[std::size_t(i)], f, c.w - pad - inner - tx).c_str(), f, fg);
				const std::string sub = cur ? (m.playing ? Tr("正在播放") : Tr("已暂停")) + (m.lenMs > 0 ? " · " + MinSec(m.posMs) + " / " + MinSec(m.lenMs) : std::string{}) :
				                              std::string{};
				if (!sub.empty()) Text(c, tx, ty + int(f * 1.35f), Fit(sub, sf, c.w - pad - inner - tx).c_str(), sf, on ? dim : kStripe[1]);
				y += rowH;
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
