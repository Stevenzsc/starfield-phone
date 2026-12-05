// Scanner app: a radar of the actors around the player (hostile, crew, dead, others) and the nearest ones as a list.

#include "apps/apps.h"
#include "lang.h"
#include "os/app.h"
#include "os/kit.h"
#include "os/os.h"
#include "os/svc/settings.h"
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>

namespace
{
	using namespace Gfx;
	using namespace Kit;

	constexpr const auto& kRanges = Svc::Settings::kScanRanges;  // metres, Left / Right (remembered: the app's option)

	const char* Direction(float a_right, float a_forward)
	{
		constexpr const char* dirs[] = { "前方", "右前", "右侧", "右后", "后方", "左后", "左侧", "左前" };
		float deg = std::atan2(a_right, a_forward) * 57.2957795f;  // 0 = ahead, clockwise
		if (deg < 0) deg += 360.0f;
		return Tr(dirs[int((deg + 22.5f) / 45.0f) % 8]);
	}

	class Scanner final : public OS::App
	{
	public:
		Scanner() : App({ "scanner", "扫描仪", "扫", 0xE721, 0.50f }) {}  // Search icon

		void OnOpen() override
		{
			m_loaded = false;
			m_range = Svc::Settings::Get().scanRange;
		}

		void Options(std::vector<std::pair<std::string, std::string>>& a_rows) const override
		{
			const auto& v = Svc::Settings::Get();
			char        range[16];
			std::snprintf(range, sizeof(range), "%.0f m", kRanges[std::size_t(v.scanRange)]);
			a_rows.emplace_back(Tr("扫描范围"), range);
			a_rows.emplace_back(Tr("显示尸体"), v.scanDead ? Tr("开") : Tr("关"));
			a_rows.emplace_back(Tr("显示其他人"), v.scanOthers ? Tr("开") : Tr("关"));
		}

		void ChangeOption(int a_row, int a_dir) override
		{
			auto v = Svc::Settings::Get();
			const int n = int(std::size(kRanges));
			switch (a_row) {
			case 0: v.scanRange = (v.scanRange + a_dir + n) % n; break;
			case 1: v.scanDead = !v.scanDead; break;
			case 2: v.scanOthers = !v.scanOthers; break;
			default: return;
			}
			Svc::Settings::Set(v);
			Svc::Settings::Changed();
			m_range = v.scanRange;
			OS::Invalidate();
		}

		void Wants(std::vector<std::string>& a_topics) const override
		{
			a_topics.push_back("radar:" + std::to_string(int(kRanges[m_range])));
		}

		bool OnKey(OS::Key a_key) override
		{
			switch (a_key) {
			case OS::Key::kLeft:
			case OS::Key::kRight: {
				const int r = std::clamp(m_range + (a_key == OS::Key::kRight ? 1 : -1), 0, int(std::size(kRanges)) - 1);
				if (r == m_range) return true;
				m_range = r;
				auto v = Svc::Settings::Get();  // remembered for the next time
				v.scanRange = r;
				Svc::Settings::Set(v);
				Svc::Settings::Changed();
				return true;
			}
			default: return false;
			}
		}

		void Draw(Canvas& c, int a_y) override
		{
			const float H = float(c.h), W = float(c.w);
			const int   pad = Pad(c);
			const float range = kRanges[m_range];
			char        rangeLabel[32];
			std::snprintf(rangeLabel, sizeof(rangeLabel), Tr("范围 %.0f m"), range);
			const int bottom = Prompts(c, { { "←→", rangeLabel }, { Tr("退格"), Tr("返回") } });
			int       hostile = 0;
			for (const auto& b : m_blips) hostile += b.kind == 1;
			char note[32] = "";
			if (hostile) std::snprintf(note, sizeof(note), Tr("敌对 %d"), hostile);
			int         y = Header(c, a_y, Tr("扫描仪"), hostile ? note : nullptr);
			const float f = std::max(12.0f, H * 0.036f);
			// radar disc
			const float R = std::min((c.w - 2 * pad) * 0.48f, (bottom - y) * 0.3f);
			const float cx = c.w / 2.0f, cy = y + R + H * 0.01f;
			Disc(c, cx, cy, R, kPanel, 0.85f);
			for (int k = 1; k <= 3; ++k) Ring(c, cx, cy, R * k / 3.0f, 1.2f, kLine);
			Rect(c, int(cx - R), int(cy), int(2 * R), 1, kLine, 0.7f);
			Rect(c, int(cx), int(cy - R), 1, int(2 * R), kLine, 0.7f);
			auto colorOf = [](int a_kind) { return a_kind == 1 ? kWarn : a_kind == 2 ? kStripe[3] : a_kind == 3 ? kDim : kText; };
			for (auto it = m_blips.rbegin(); it != m_blips.rend(); ++it) {  // nearest drawn last (on top)
				const float bx = cx + std::clamp(it->right / range, -1.0f, 1.0f) * R;
				const float by = cy - std::clamp(it->forward / range, -1.0f, 1.0f) * R;
				Disc(c, bx, by, std::max(3.0f, R * 0.035f), colorOf(it->kind));
			}
			// the player: a small arrow pointing up (forward)
			const float a = std::max(5.0f, R * 0.06f);
			for (int yy = 0; yy < int(a * 1.6f); ++yy) {
				const float half = a * 0.6f * yy / (a * 1.6f);
				Rect(c, int(cx - half), int(cy - a + yy), std::max(1, int(2 * half)), 1, kGold);
			}
			char rl[16];
			std::snprintf(rl, sizeof(rl), "%.0f m", range);
			Text(c, int(cx + R * 0.72f), int(cy - R), rl, f * 0.75f, kDim);
			y = int(cy + R + H * 0.02f);
			if (!m_loaded) {
				TextCentered(c, c.w / 2, y, Tr("扫描中…"), f, kDim);
				return;
			}
			if (m_blips.empty()) {
				TextCentered(c, c.w / 2, y, Tr("附近没有发现生命体"), f, kDim);
				return;
			}
			// nearest contacts
			const int limit = bottom - int(H * 0.01f);
			const int rowH = int(f * 1.55f);
			for (const auto& b : m_blips) {
				if (y + rowH > limit) break;
				Disc(c, pad + f * 0.4f, y + f * 0.65f, f * 0.3f, colorOf(b.kind));
				char dist[48];
				std::snprintf(dist, sizeof(dist), "%s %.0f m", Direction(b.right, b.forward), b.distance);
				const int dw = TextWidth(dist, f);
				Text(c, pad + int(f * 1.2f), y, Fit(b.name, f, c.w - 2 * pad - int(f * 1.6f) - dw).c_str(), f, b.kind == 3 ? kDim : kText);
				Text(c, c.w - pad - dw, y, dist, f, b.kind == 1 ? kWarn : kDim);
				y += rowH;
			}
		}

		// kind: 1 hostile, 2 crew, 3 dead, 0 others; the options hide the dead and the others
		void Set(std::vector<Ui::Blip> a_blips)
		{
			const auto& v = Svc::Settings::Get();
			std::erase_if(a_blips, [&](const Ui::Blip& b) { return (b.kind == 3 && !v.scanDead) || (b.kind == 0 && !v.scanOthers); });
			m_blips = std::move(a_blips);
			m_loaded = true;
		}

	private:
		std::vector<Ui::Blip> m_blips;  // nearest first
		bool                  m_loaded = false;
		int                   m_range = 1;  // index into kRanges, kept between openings
	};

	Scanner& Instance()
	{
		static Scanner app;
		return app;
	}
}

namespace Apps
{
	OS::App& ScannerApp() { return Instance(); }
}

namespace Ui
{
	void SetRadar(std::vector<Blip> a_blips)
	{
		std::lock_guard lk(OS::Lock());
		Instance().Set(std::move(a_blips));
		OS::Invalidate();
	}
}
