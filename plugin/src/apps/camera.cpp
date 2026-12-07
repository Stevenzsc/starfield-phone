// Camera app: the live viewfinder (frames from the Present hook, camera.cpp), digital zoom, colour filters and the
// shutter. Its button prompts sit in the status bar: in the photo pose the bottom of the screen is behind the hand.
// Enter sends "camera:shoot", Up "camera:photomode" (the game side saves the photo / opens the game's photo mode).
// The frame and the toast come from the render thread under their own lock (taken after the OS lock).

#include "apps/apps.h"
#include "camera.h"
#include "lang.h"
#include "os/app.h"
#include "os/events.h"
#include "os/kit.h"
#include "os/os.h"
#include "ui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
	using namespace Gfx;
	using namespace Kit;
	using Clock = std::chrono::steady_clock;

	constexpr float kZoomMin = 1.0f, kZoomMax = 3.0f, kZoomStep = 0.5f;  // Left / Right

	std::mutex                g_lock;  // the frame and the toast (render thread)
	std::vector<std::uint8_t> g_frame;  // RGBA8
	int                       g_frameW = 0, g_frameH = 0;
	std::string               g_status;
	Clock::time_point         g_statusUntil{}, g_flashUntil{};
	std::atomic_uint32_t      g_seq{ 0 };  // every new frame / toast
	std::atomic<float>        g_zoom{ 1.0f };
	std::atomic_int           g_filter{ 0 };  // Camera::kFilterNames index
	std::atomic_bool          g_open{ false };
	std::atomic_int           g_vw{ 0 }, g_vh{ 0 };  // viewfinder size of the last draw
	std::atomic<long long>    g_savedAt{ 0 };        // steady clock ms of the last saved photo (0 none since opened)
	OS::App*                  g_returnTo = nullptr;  // OS lock: the app that opened the camera, back to it after a photo

	long long NowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

	void Toast(std::string a_text, int a_ms)
	{
		{
			std::lock_guard lk(g_lock);
			g_status = std::move(a_text);
			g_statusUntil = Clock::now() + std::chrono::milliseconds(a_ms);
		}
		++g_seq;
	}

	class CameraApp final : public OS::App
	{
	public:
		CameraApp() : App({ "camera", "相机", "相", 0xE722, 1.00f }) {}  // Camera icon; the viewfinder renders the game twice

		void OnOpen() override
		{
			g_open = true;
			g_savedAt = 0;
		}
		void OnClose() override
		{
			g_open = false;
			g_returnTo = nullptr;  // left by hand: the next time it opens from the home screen it stays
		}
		// opened by an app ("open_camera"): back to that app a moment after the photo is saved (the toast shows first)
		void Tick() override
		{
			const long long at = g_savedAt.load();
			if (!at || NowMs() - at < 900) return;
			std::lock_guard lk(OS::Lock());
			g_savedAt = 0;
			if (!g_returnTo || OS::Shown() != this) return;
			OS::App* to = g_returnTo;
			g_returnTo = nullptr;
			OS::Launch(*to);
			OS::Transition(-1);  // back out, not deeper in
		}
		unsigned Seq() const override { return g_seq.load(); }

		void BarPrompts(std::vector<std::pair<const char*, const char*>>& a_out) const override
		{
			a_out.assign({ { "Enter", Tr("拍照") }, { "←→", Tr("变焦") }, { "↓", Tr("滤镜") }, { Tr("退格"), Tr("返回") } });
		}

		bool OnKey(OS::Key a_key) override
		{
			switch (a_key) {
			case OS::Key::kEnter:
				{
					std::lock_guard lk(g_lock);
					g_flashUntil = Clock::now() + std::chrono::milliseconds(150);
				}
				OS::Send("camera:shoot");
				return true;
			case OS::Key::kUp: OS::Send("camera:photomode"); return true;
			case OS::Key::kLeft:
			case OS::Key::kRight: {
				const float z = std::clamp(g_zoom.load() + (a_key == OS::Key::kRight ? kZoomStep : -kZoomStep), kZoomMin, kZoomMax);
				g_zoom = z;
				char buf[16];
				std::snprintf(buf, sizeof(buf), "%.1fx", z);
				Toast(buf, 1200);
				return true;
			}
			case OS::Key::kDown: {
				const int i = (g_filter.load() + 1) % Camera::kFilterCount;
				g_filter = i;
				Toast(Tr(Camera::kFilterNames[i]), 1200);
				return true;
			}
			default: return false;
			}
		}

		// live viewfinder, shutter, toast after a photo
		void Draw(Canvas& c, int a_y) override
		{
			const float H = float(c.h), W = float(c.w);
			const float f = std::max(12.0f, H * 0.034f);
			const int   bottom = c.h - int(H * 0.02f);
			const int   d = int(std::min(W * 0.16f, H * 0.1f));  // shutter size
			const int   vx = int(W * 0.03f), vy = a_y + int(H * 0.015f);
			const int   vw = c.w - 2 * vx, vh = bottom - vy - d - int(H * 0.04f);
			g_vw = vw;
			g_vh = vh;
			const auto now = Clock::now();
			{
				std::lock_guard lk(g_lock);
				if (g_frameW == vw && g_frameH == vh && !g_frame.empty()) {
					for (int y = 0; y < vh && vy + y < c.h; ++y) {
						std::memcpy(&c.px[(std::size_t(vy + y) * c.w + vx) * 4], &g_frame[std::size_t(y) * vw * 4], std::size_t(vw) * 4);
					}
				} else {
					Rect(c, vx, vy, vw, vh, { 0, 0, 0 });
					TextCentered(c, c.w / 2, vy + vh / 2 - int(f), Tr("取景中…"), f * 1.2f, kDim);
				}
				if (now < g_flashUntil) Rect(c, vx, vy, vw, vh, { 255, 255, 255 }, 0.7f);
				const int m = int(W * 0.02f);
				Brackets(c, vx + m, vy + m, vw - 2 * m, vh - 2 * m, int(std::min(vw, vh) * 0.09f), 3, kText);
				if (now < g_statusUntil && !g_status.empty()) {
					const int tw = TextWidth(g_status.c_str(), f) + int(f * 1.6f);
					const int ty = vy + vh - int(f * 3.0f);
					Rect(c, c.w / 2 - tw / 2, ty, tw, int(f * 1.8f), kBgTop, 0.8f);
					Rect(c, c.w / 2 - tw / 2, ty, 3, int(f * 1.8f), kStripe[1]);
					TextCentered(c, c.w / 2, ty + int(f * 0.3f), g_status.c_str(), f, kText);
				}
			}
			// shutter: white ring around a white disc
			const int sy = vy + vh + (bottom - vy - vh - d) / 2;
			RoundRect(c, c.w / 2 - d / 2, sy, d, d, d / 2, kText, kText);
			const int ring = std::max(3, d / 14);
			RoundRect(c, c.w / 2 - d / 2 + ring, sy + ring, d - 2 * ring, d - 2 * ring, d / 2 - ring, kBgBottom, kBgBottom);
			const int in = d - 4 * ring;
			RoundRect(c, c.w / 2 - in / 2, sy + (d - in) / 2, in, in, in / 2, kText, kText);
		}
	};
}

namespace Apps
{
	OS::App& CameraApp()
	{
		static ::CameraApp app;
		return app;
	}
}

namespace Ui
{
	bool CameraTarget(int& a_w, int& a_h)
	{
		a_w = g_vw.load();
		a_h = g_vh.load();
		return g_open.load() && a_w > 0 && a_h > 0;
	}

	void SetCameraFrame(std::vector<std::uint8_t> a_rgba, int a_w, int a_h)
	{
		{
			std::lock_guard lk(g_lock);
			g_frame = std::move(a_rgba);
			g_frameW = a_w;
			g_frameH = a_h;
		}
		++g_seq;
	}

	float CameraZoom() { return g_zoom.load(); }
	int   CameraFilter() { return g_filter.load(); }
	void  SetCameraStatus(std::string a_text) { Toast(std::move(a_text), 2500); }
	void  CameraPhotoSaved() { g_savedAt = NowMs(); }
	void  CameraReturnTo(OS::App* a_app) { g_returnTo = a_app; }
}
