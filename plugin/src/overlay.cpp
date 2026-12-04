// Overlay: a card copied into the game's back buffer at Present time (see overlay.h).
//
// The card is converted on the CPU into an upload buffer in the back buffer's own format and colour space (SDR 8 or
// 10 bit, HDR10 PQ, scRGB half floats), once per card. Each frame it is shown, a copy from that buffer into the back
// buffer runs on the swap chain's queue just before the original Present.
//
// This file does not use CommonLibSF.

#include "overlay.h"
#include "screen.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace
{
	using Clock = std::chrono::steady_clock;

	Overlay::LogFn g_log = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) return;
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	constexpr float kPaperWhiteNits = 200.0f;  // SDR white in HDR output
	constexpr auto  kSlide = std::chrono::milliseconds(280);

	enum class Kind
	{
		kUnsupported,
		kRGBA8,
		kBGRA8,
		kRGB10A2,
		kRGBA16F,
	};

	Kind KindOf(DXGI_FORMAT a_fmt)
	{
		switch (a_fmt) {
		case DXGI_FORMAT_R8G8B8A8_TYPELESS:
		case DXGI_FORMAT_R8G8B8A8_UNORM:
		case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
			return Kind::kRGBA8;
		case DXGI_FORMAT_B8G8R8A8_TYPELESS:
		case DXGI_FORMAT_B8G8R8A8_UNORM:
		case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
		case DXGI_FORMAT_B8G8R8X8_TYPELESS:
		case DXGI_FORMAT_B8G8R8X8_UNORM:
		case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
			return Kind::kBGRA8;
		case DXGI_FORMAT_R10G10B10A2_TYPELESS:
		case DXGI_FORMAT_R10G10B10A2_UNORM:
			return Kind::kRGB10A2;
		case DXGI_FORMAT_R16G16B16A16_FLOAT:
			return Kind::kRGBA16F;
		default:
			return Kind::kUnsupported;
		}
	}

	float SrgbToLinear(std::uint8_t a_c)
	{
		const float c = float(a_c) / 255.0f;
		return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
	}

	// SMPTE ST 2084 inverse EOTF, a_y = luminance / 10000 nits
	float Pq(float a_y)
	{
		constexpr float m1 = 2610.0f / 16384.0f, m2 = 2523.0f / 4096.0f * 128.0f;
		constexpr float c1 = 3424.0f / 4096.0f, c2 = 2413.0f / 4096.0f * 32.0f, c3 = 2392.0f / 4096.0f * 32.0f;
		const float     p = std::pow(std::clamp(a_y, 0.0f, 1.0f), m1);
		return std::pow((c1 + c2 * p) / (1.0f + c3 * p), m2);
	}

	std::uint16_t FloatToHalf(float a_f)
	{
		std::uint32_t x;
		std::memcpy(&x, &a_f, 4);
		const std::uint32_t sign = (x >> 16) & 0x8000;
		const int           e = int((x >> 23) & 0xFF) - 127 + 15;
		const std::uint32_t m = x & 0x7FFFFF;
		if (e <= 0) return std::uint16_t(sign);  // tiny values: zero is close enough for a UI card
		if (e >= 31) return std::uint16_t(sign | 0x7BFF);
		return std::uint16_t(sign | ((std::uint32_t(e) << 10) + ((m + 0x1000) >> 13)));  // a rounding carry bumps the exponent
	}

	// one pixel of the card (sRGB bytes) in the back buffer's encoding
	void Encode(const std::uint8_t* a_rgb, Kind a_kind, int a_cs, std::uint8_t* a_out)
	{
		switch (a_kind) {
		case Kind::kRGBA8:
			a_out[0] = a_rgb[0], a_out[1] = a_rgb[1], a_out[2] = a_rgb[2], a_out[3] = 255;
			return;
		case Kind::kBGRA8:
			a_out[0] = a_rgb[2], a_out[1] = a_rgb[1], a_out[2] = a_rgb[0], a_out[3] = 255;
			return;
		case Kind::kRGB10A2: {
			std::uint32_t c[3];
			if (a_cs == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020) {  // HDR10: BT.2020 primaries, PQ
				const float r = SrgbToLinear(a_rgb[0]), g = SrgbToLinear(a_rgb[1]), b = SrgbToLinear(a_rgb[2]);
				const float w[3] = { 0.6274f * r + 0.3293f * g + 0.0433f * b, 0.0691f * r + 0.9195f * g + 0.0114f * b,
					0.0164f * r + 0.0880f * g + 0.8956f * b };
				for (int i = 0; i < 3; ++i) c[i] = std::uint32_t(Pq(w[i] * kPaperWhiteNits / 10000.0f) * 1023.0f + 0.5f);
			} else {
				for (int i = 0; i < 3; ++i) c[i] = (std::uint32_t(a_rgb[i]) * 1023 + 127) / 255;
			}
			const std::uint32_t v = c[0] | (c[1] << 10) | (c[2] << 20) | (3u << 30);
			std::memcpy(a_out, &v, 4);
			return;
		}
		case Kind::kRGBA16F: {
			// scRGB (linear, 1.0 = 80 nits) in HDR; linear 0..1 otherwise
			const float   k = a_cs == DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 ? 1.0f : kPaperWhiteNits / 80.0f;
			std::uint16_t h[4];
			for (int i = 0; i < 3; ++i) h[i] = FloatToHalf(SrgbToLinear(a_rgb[i]) * k);
			h[3] = FloatToHalf(1.0f);
			std::memcpy(a_out, h, 8);
			return;
		}
		default:
			return;
		}
	}

	constexpr int kAllocs = 3;

	struct State
	{
		std::mutex lock;  // everything below

		// the card
		std::vector<std::uint8_t> rgba;
		int                       w = 0, h = 0;
		unsigned                  version = 0;
		Clock::time_point         start{}, end{};

		// GPU side
		ID3D12Device*              device = nullptr;
		ID3D12GraphicsCommandList* list = nullptr;
		ID3D12CommandAllocator*    allocs[kAllocs]{};
		UINT64                     allocFence[kAllocs]{};
		ID3D12Fence*               fence = nullptr;
		UINT64                     nextFence = 1;
		bool                       ok = false, failed = false;

		ID3D12Resource*                    upload = nullptr;
		UINT64                             uploadSize = 0;
		UINT64                             uploadUsed = 0;  // fence of the last copy reading it
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
		unsigned                           uploadVersion = 0;
		DXGI_FORMAT                        uploadFormat = DXGI_FORMAT_UNKNOWN;
		int                                uploadCs = -1;
	} g;

	std::atomic_bool  g_showing{ false };      // a card is waiting or on screen (cheap check per Present)
	std::atomic_int   g_height{ 0 };
	std::atomic_int   g_colorSpace{ -1 };       // -1: the game never set one (SDR)
	std::atomic<long long> g_lastGood{ 0 };     // steady clock ticks of the last frame in a supported format

	bool Init(ID3D12Device* a_dev)
	{
		if (g.ok) return g.device == a_dev;
		if (g.failed) return false;
		g.failed = true;  // cleared on success
		g.device = a_dev;
		g.device->AddRef();
		for (auto& a : g.allocs) {
			if (FAILED(g.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) {
				Log("overlay: CreateCommandAllocator failed");
				return false;
			}
		}
		if (FAILED(g.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocs[0], nullptr, IID_PPV_ARGS(&g.list))) ||
			FAILED(g.list->Close()) || FAILED(g.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g.fence)))) {
			Log("overlay: command list / fence setup failed");
			return false;
		}
		g.ok = true;
		g.failed = false;
		return true;
	}

	// (re)fill the upload buffer with the card in the back buffer's format; false: not now
	bool Prepare(const D3D12_RESOURCE_DESC& a_bd, Kind a_kind, int a_cs)
	{
		if (g.upload && g.uploadVersion == g.version && g.uploadFormat == a_bd.Format && g.uploadCs == a_cs) return true;
		if (g.fence->GetCompletedValue() < g.uploadUsed) return false;  // the GPU still reads the old one

		D3D12_RESOURCE_DESC td = a_bd;
		td.Width = UINT64(g.w);
		td.Height = UINT(g.h);
		td.MipLevels = 1;
		td.DepthOrArraySize = 1;
		td.Flags = D3D12_RESOURCE_FLAG_NONE;
		UINT64 total = 0;
		g.device->GetCopyableFootprints(&td, 0, 1, 0, &g.fp, nullptr, nullptr, &total);
		if (!g.upload || g.uploadSize < total) {
			if (g.upload) g.upload->Release(), g.upload = nullptr, g.uploadSize = 0;
			D3D12_HEAP_PROPERTIES hp{};
			hp.Type = D3D12_HEAP_TYPE_UPLOAD;
			D3D12_RESOURCE_DESC bd{};
			bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
			bd.Width = total;
			bd.Height = 1;
			bd.DepthOrArraySize = 1;
			bd.MipLevels = 1;
			bd.SampleDesc.Count = 1;
			bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
			if (FAILED(g.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
					IID_PPV_ARGS(&g.upload)))) {
				Log("overlay: upload buffer (%llu bytes) failed", (unsigned long long)total);
				return false;
			}
			g.uploadSize = total;
		}
		std::uint8_t* base = nullptr;
		D3D12_RANGE   none{ 0, 0 };
		if (FAILED(g.upload->Map(0, &none, reinterpret_cast<void**>(&base)))) return false;
		const std::size_t bpp = a_kind == Kind::kRGBA16F ? 8 : 4;
		for (int y = 0; y < g.h; ++y) {
			auto*       d = base + g.fp.Offset + std::size_t(y) * g.fp.Footprint.RowPitch;
			const auto* s = &g.rgba[std::size_t(y) * std::size_t(g.w) * 4];
			for (int x = 0; x < g.w; ++x, s += 4, d += bpp) Encode(s, a_kind, a_cs, d);
		}
		g.upload->Unmap(0, nullptr);
		g.uploadVersion = g.version;
		g.uploadFormat = a_bd.Format;
		g.uploadCs = a_cs;
		static int logged = 0;
		if (logged < 4) {
			++logged;
			Log("overlay: card %dx%d for back buffer %llux%u fmt=%d colour space %d", g.w, g.h, (unsigned long long)a_bd.Width, a_bd.Height,
				int(a_bd.Format), a_cs);
		}
		return true;
	}

	void Draw(IDXGISwapChain* a_sc)
	{
		std::unique_lock lk(g.lock, std::try_to_lock);
		if (!lk.owns_lock()) return;
		const auto now = Clock::now();
		if (g.rgba.empty() || now >= g.end) {
			g.rgba.clear();
			g_showing = false;
			return;
		}

		IDXGISwapChain3* sc3 = nullptr;
		if (FAILED(a_sc->QueryInterface(IID_PPV_ARGS(&sc3)))) return;
		ID3D12Resource*     bb = nullptr;
		ID3D12Device*       dev = nullptr;
		ID3D12CommandQueue* queue = nullptr;
		auto release = [&] {
			if (bb) bb->Release();
			if (queue) queue->Release();
			if (dev) dev->Release();
		};
		HRESULT hr = sc3->GetBuffer(sc3->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&bb));
		sc3->Release();
		if (FAILED(hr) || FAILED(bb->GetDevice(IID_PPV_ARGS(&dev)))) return release();
		if (FAILED(a_sc->GetDevice(IID_PPV_ARGS(&queue)))) queue = Screen::MainQueue();  // AddRef'd like camera.cpp expects
		if (!queue) return release();
		ID3D12Device* qdev = nullptr;
		if (SUCCEEDED(queue->GetDevice(IID_PPV_ARGS(&qdev)))) {
			const bool same = qdev == dev;
			qdev->Release();
			if (!same) return release();
		}
		if (!Init(dev)) return release();

		const auto bd = bb->GetDesc();
		const Kind kind = KindOf(bd.Format);
		const auto W = int(bd.Width), H = int(bd.Height);
		if (kind == Kind::kUnsupported || g.w > W || g.h > H) return release();
		const int cs = g_colorSpace.load() >= 0 ? g_colorSpace.load()
		               : kind == Kind::kRGBA16F ? int(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709)  // FP16 swap chains are scRGB
		                                        : int(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		if (!Prepare(bd, kind, cs)) return release();

		// free command allocator
		const UINT64 done = g.fence->GetCompletedValue();
		int          slot = -1;
		for (int i = 0; i < kAllocs && slot < 0; ++i) {
			if (g.allocFence[i] <= done) slot = i;
		}
		if (slot < 0) return release();

		// slide down from above the screen, stay, slide back up
		const auto  t = now - g.start, left = g.end - now;
		const float in = std::min(1.0f, float(std::chrono::duration<double>(t) / kSlide));
		const float out = std::min(1.0f, float(std::chrono::duration<double>(left) / kSlide));
		const float k = std::min(in, out);
		const float e = 1.0f - (1.0f - k) * (1.0f - k) * (1.0f - k);  // ease out
		const int   top = int(float(H) * 0.05f);
		const int   y = int(std::lround(float(top) - float(top + g.h) * (1.0f - e)));
		const int   x = (W - g.w) / 2;
		const int   sy = std::max(0, -y);  // rows above the screen are cut off
		if (sy >= g.h) return release();

		g.allocs[slot]->Reset();
		g.list->Reset(g.allocs[slot], nullptr);
		D3D12_RESOURCE_BARRIER b{};
		b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		b.Transition.pResource = bb;
		b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
		b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
		b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
		g.list->ResourceBarrier(1, &b);
		D3D12_TEXTURE_COPY_LOCATION dst{};
		dst.pResource = bb;
		dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
		dst.SubresourceIndex = 0;
		D3D12_TEXTURE_COPY_LOCATION src{};
		src.pResource = g.upload;
		src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
		src.PlacedFootprint = g.fp;
		const D3D12_BOX box{ 0, UINT(sy), 0, UINT(g.w), UINT(g.h), 1 };
		g.list->CopyTextureRegion(&dst, UINT(x), UINT(y + sy), 0, &src, &box);
		std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
		g.list->ResourceBarrier(1, &b);
		g.list->Close();
		ID3D12CommandList* lists[] = { g.list };
		queue->ExecuteCommandLists(1, lists);
		const UINT64 f = g.nextFence++;
		queue->Signal(g.fence, f);
		g.allocFence[slot] = f;
		g.uploadUsed = f;
		release();
	}
}

namespace Overlay
{
	void SetLog(LogFn a_log) { g_log = a_log; }

	void Show(std::vector<std::uint8_t> a_rgba, int a_w, int a_h, int a_ms)
	{
		if (a_w <= 0 || a_h <= 0 || a_rgba.size() != std::size_t(a_w) * std::size_t(a_h) * 4) return;
		std::lock_guard lk(g.lock);
		g.rgba = std::move(a_rgba);
		g.w = a_w;
		g.h = a_h;
		++g.version;
		g.start = Clock::now();
		g.end = g.start + std::chrono::milliseconds(std::max(a_ms, 1000));
		g_showing = true;
	}

	void Hide()
	{
		std::lock_guard lk(g.lock);
		const auto now = Clock::now();
		if (!g.rgba.empty() && g.end - now > kSlide) g.end = now + kSlide;  // slide away
	}

	int ScreenHeight() { return g_height.load(); }

	bool Ready()
	{
		const long long last = g_lastGood.load();
		return last && Clock::now().time_since_epoch().count() - last <
		                   std::chrono::duration_cast<Clock::duration>(std::chrono::seconds(2)).count();
	}

	void Present(void* a_swapChain)
	{
		auto* sc = static_cast<IDXGISwapChain*>(a_swapChain);
		// once in a while: the size and whether the format is one the card can go into
		static Clock::time_point lastCheck{};
		const auto               now = Clock::now();
		if (now - lastCheck > std::chrono::milliseconds(500)) {
			lastCheck = now;
			DXGI_SWAP_CHAIN_DESC d{};
			if (SUCCEEDED(sc->GetDesc(&d))) {
				g_height = int(d.BufferDesc.Height);
				if (KindOf(d.BufferDesc.Format) != Kind::kUnsupported) g_lastGood = now.time_since_epoch().count();
			}
		}
		if (g_showing.load()) Draw(sc);
	}

	void SetColorSpace(int a_colorSpace)
	{
		if (g_colorSpace.exchange(a_colorSpace) != a_colorSpace) Log("overlay: swap chain colour space %d", a_colorSpace);
	}
}
