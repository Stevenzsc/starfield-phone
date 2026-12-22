#include "os/mosaic.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace
{
	constexpr int         kCells = 72;
	constexpr std::size_t kColors = 32;

	using Rgb3 = std::array<int, 3>;

	Rgb3 Mean(const std::vector<Rgb3>& a_px)
	{
		Rgb3 sum{};
		for (const auto& p : a_px) {
			for (int k = 0; k < 3; ++k) sum[k] += p[k];
		}
		for (auto& s : sum) s /= std::max(1, int(a_px.size()));
		return sum;
	}

	std::uint32_t Pack(const Rgb3& a_c) { return std::uint32_t(a_c[0]) << 16 | std::uint32_t(a_c[1]) << 8 | std::uint32_t(a_c[2]); }

	// the widest channel of a box and its range
	std::pair<int, int> Spread(const std::vector<Rgb3>& a_px)
	{
		std::pair<int, int> best{ 0, -1 };
		for (int k = 0; k < 3; ++k) {
			const auto [lo, hi] = std::minmax_element(a_px.begin(), a_px.end(), [k](const Rgb3& a, const Rgb3& b) { return a[k] < b[k]; });
			if ((*hi)[k] - (*lo)[k] > best.second) best = { k, (*hi)[k] - (*lo)[k] };
		}
		return best;
	}

	// median cut
	std::vector<Rgb3> Palette(const std::vector<Rgb3>& a_px)
	{
		std::vector<std::vector<Rgb3>> boxes{ a_px };
		while (boxes.size() < kColors) {
			std::size_t at = 0;
			int         channel = 0;
			double      most = 0;
			for (std::size_t i = 0; i < boxes.size(); ++i) {
				const auto [k, range] = Spread(boxes[i]);
				const double weight = range * std::sqrt(double(boxes[i].size()));
				if (weight > most) most = weight, at = i, channel = k;
			}
			if (most <= 0) break;  // every box is one colour
			auto&      box = boxes[at];
			const auto mid = box.begin() + std::ptrdiff_t(box.size() / 2);
			std::nth_element(box.begin(), mid, box.end(), [channel](const Rgb3& a, const Rgb3& b) { return a[channel] < b[channel]; });
			std::vector<Rgb3> upper(mid, box.end());
			box.erase(mid, box.end());
			boxes.push_back(std::move(upper));
		}
		std::vector<Rgb3> out;
		for (const auto& b : boxes) out.push_back(Mean(b));
		return out;
	}
}

namespace Mosaic
{
	std::vector<Gfx::PathOp> Circle(float a_cx, float a_cy, float a_r)
	{
		std::vector<Gfx::PathOp> out;
		constexpr int            kSteps = 16;
		const float              step = 6.2831853f / kSteps, outer = a_r / std::cos(step / 2);
		out.push_back({ 0, a_cx + a_r, a_cy, 0, 0 });
		for (int i = 1; i <= kSteps; ++i) {
			const float a = step * i, m = a - step / 2;
			out.push_back({ 2, a_cx + a_r * std::cos(a), a_cy + a_r * std::sin(a), a_cx + outer * std::cos(m), a_cy + outer * std::sin(m) });
		}
		out.push_back({ 3, 0, 0, 0, 0 });
		return out;
	}

	std::vector<Patch> Disc(const std::uint8_t* a_rgba, int a_w, int a_h, float a_x, float a_y, float a_size)
	{
		if (!a_rgba || a_w <= 0 || a_h <= 0) return {};
		constexpr int N = kCells;
		const int     side = std::min(a_w, a_h), left = (a_w - side) / 2, top = (a_h - side) / 2;

		std::vector<int>  cell(N * N, -1);  // index into px, then the colour; -1 outside the disc
		std::vector<Rgb3> px;
		for (int y = 0; y < N; ++y) {
			for (int x = 0; x < N; ++x) {
				const float dx = x + 0.5f - N / 2.0f, dy = y + 0.5f - N / 2.0f;
				if (dx * dx + dy * dy > N * N / 4.0f) continue;
				const int x0 = x * side / N, x1 = std::max(x0 + 1, (x + 1) * side / N);
				const int y0 = y * side / N, y1 = std::max(y0 + 1, (y + 1) * side / N);
				std::array<long long, 3> sum{};
				for (int yy = y0; yy < y1; ++yy) {
					for (int xx = x0; xx < x1; ++xx) {
						const auto* p = a_rgba + (std::size_t(top + yy) * a_w + left + xx) * 4;
						for (int k = 0; k < 3; ++k) sum[k] += p[k];
					}
				}
				const long long n = (long long)(x1 - x0) * (y1 - y0);
				cell[std::size_t(y * N + x)] = int(px.size());
				px.push_back({ int(sum[0] / n), int(sum[1] / n), int(sum[2] / n) });
			}
		}
		const auto palette = Palette(px);
		for (auto& c : cell) {
			if (c < 0) continue;
			int best = 0, least = 1 << 30;
			for (int i = 0; i < int(palette.size()); ++i) {
				int d = 0;
				for (int k = 0; k < 3; ++k) d += (px[std::size_t(c)][k] - palette[std::size_t(i)][k]) * (px[std::size_t(c)][k] - palette[std::size_t(i)][k]);
				if (d < least) least = d, best = i;
			}
			c = best;
		}

		std::vector<Patch> out;
		out.push_back({ Pack(Mean(px)), Circle(a_x + a_size / 2, a_y + a_size / 2, a_size / 2) });
		const float k = a_size / N;
		const auto  at = [&](int x, int y) { return x < 0 || y < 0 || x >= N || y >= N ? -1 : cell[std::size_t(y * N + x)]; };
		constexpr int             kDx[4] = { 1, 0, -1, 0 }, kDy[4] = { 0, 1, 0, -1 };  // east, south, west, north
		std::vector<std::uint8_t> edge((N + 1) * (N + 1));  // directions that leave a corner, the patch on the right
		const auto                corner = [&](int x, int y) -> std::uint8_t& { return edge[std::size_t(y * (N + 1) + x)]; };
		for (int c = 0; c < int(palette.size()); ++c) {
			bool any = false;
			for (int y = 0; y < N; ++y) {
				for (int x = 0; x < N; ++x) {
					if (at(x, y) != c) continue;
					any = true;
					if (at(x, y - 1) != c) corner(x, y) |= 1;
					if (at(x + 1, y) != c) corner(x + 1, y) |= 2;
					if (at(x, y + 1) != c) corner(x + 1, y + 1) |= 4;
					if (at(x - 1, y) != c) corner(x, y + 1) |= 8;
				}
			}
			if (!any) continue;
			Patch patch{ Pack(palette[std::size_t(c)]), {} };
			for (int y = 0; y <= N; ++y) {
				for (int x = 0; x <= N; ++x) {
					while (corner(x, y)) {
						int dir = 0;
						while (!(corner(x, y) >> dir & 1)) ++dir;
						int cx = x, cy = y;
						patch.path.push_back({ 0, a_x + cx * k, a_y + cy * k, 0, 0 });
						for (;;) {  // every corner has as many edges coming in as going out: the walk ends where it began
							corner(cx, cy) &= std::uint8_t(~(1 << dir));
							cx += kDx[dir], cy += kDy[dir];
							int next = -1;
							for (const int turn : { 1, 0, 3 }) {  // right first: patches that only touch at a corner stay apart
								if (corner(cx, cy) >> ((dir + turn) % 4) & 1) {
									next = (dir + turn) % 4;
									break;
								}
							}
							if (cx == x && cy == y) next = -1;
							if (next != dir) patch.path.push_back({ 1, a_x + cx * k, a_y + cy * k, 0, 0 });
							if (next < 0) break;
							dir = next;
						}
					}
				}
			}
			patch.path.push_back({ 3, 0, 0, 0, 0 });
			out.push_back(std::move(patch));
		}
		return out;
	}
}
