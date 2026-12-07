// Screen texture writer (P0): find the phone screen texture by its unique size when the game creates it, and copy
// an animated test pattern into it while the phone is open.
//
// Same idea as ScreenSFSE (its log shows it): hook the ID3D12Device resource-creation methods to catch the texture,
// and hook ID3D12CommandQueue::ExecuteCommandLists to run our own copy before the game's command lists.
//
// This file does not use CommonLibSF so that <windows.h> and <d3d12.h> can be included normally.

#include "screen.h"
#include "ui.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")

namespace
{
	Screen::LogFn g_log = nullptr;

	void Log(const char* a_fmt, ...)
	{
		if (!g_log) {
			return;
		}
		char    buf[512];
		va_list ap;
		va_start(ap, a_fmt);
		std::vsnprintf(buf, sizeof(buf), a_fmt, ap);
		va_end(ap);
		g_log(buf);
	}

	// vtable slots (d3d12.h declaration order)
	constexpr int kSlotCreateCommittedResource = 27;
	constexpr int kSlotCreatePlacedResource = 29;
	constexpr int kSlotCreatePlacedResource1 = 70;
	constexpr int kSlotCreatePlacedResource2 = 77;
	constexpr int kSlotCreateReservedResource = 30;
	constexpr int kSlotCreateCommittedResource1 = 53;  // ID3D12Device4
	constexpr int kSlotCreateReservedResource1 = 55;   // ID3D12Device4
	constexpr int kSlotCreateCommittedResource2 = 69;  // ID3D12Device8
	constexpr int kSlotCreateCommittedResource3 = 76;  // ID3D12Device10
	constexpr int kSlotCreateReservedResource2 = 78;   // ID3D12Device10
	constexpr int kSlotExecuteCommandLists = 10;

	using CreateCommitted_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
		const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
	using CreatePlaced_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*,
		D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
	using CreatePlaced1_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*,
		D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
	using CreatePlaced2_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC1*,
		D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, UINT32, const DXGI_FORMAT*, REFIID, void**);
	using CreateReserved_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
		const D3D12_CLEAR_VALUE*, REFIID, void**);
	using CreateCommitted1_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
		const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**);
	using CreateReserved1_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES,
		const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**);
	using CreateCommitted2_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
		const D3D12_RESOURCE_DESC1*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, REFIID, void**);
	using CreateCommitted3_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS,
		const D3D12_RESOURCE_DESC1*, D3D12_BARRIER_LAYOUT, const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32,
		const DXGI_FORMAT*, REFIID, void**);
	using CreateReserved2_t = HRESULT(STDMETHODCALLTYPE*)(ID3D12Device*, const D3D12_RESOURCE_DESC*, D3D12_BARRIER_LAYOUT,
		const D3D12_CLEAR_VALUE*, ID3D12ProtectedResourceSession*, UINT32, const DXGI_FORMAT*, REFIID, void**);
	using Execute_t = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

	CreateCommitted_t g_createCommitted = nullptr;
	CreatePlaced_t    g_createPlaced = nullptr;
	CreatePlaced1_t   g_createPlaced1 = nullptr;
	CreatePlaced2_t   g_createPlaced2 = nullptr;
	CreateReserved_t   g_createReserved = nullptr;
	CreateCommitted1_t g_createCommitted1 = nullptr;
	CreateReserved1_t  g_createReserved1 = nullptr;
	CreateCommitted2_t g_createCommitted2 = nullptr;
	CreateCommitted3_t g_createCommitted3 = nullptr;
	CreateReserved2_t  g_createReserved2 = nullptr;
	Execute_t         g_execute = nullptr;

	std::uint32_t g_width = 0;
	std::uint32_t g_height = 0;

	std::mutex           g_lock;
	ID3D12Resource*      g_target = nullptr;  // AddRef'd
	std::atomic_bool     g_active{ false };
	std::atomic_uint32_t g_marker{ 0 };
	std::atomic_uint32_t g_matches{ 0 };
	std::atomic_uint32_t g_writes{ 0 };

	// second-view render texture (viewprobe.cpp), found by its unique size; any format
	// Armed right before the texture is created: only the next matching RGBA8 texture is ours. The render graph then
	// allocates its own intermediates of the same size in aliased heaps; those must not be touched (adding flags to
	// them crashed the game).
	std::uint32_t    g_viewW = 0, g_viewH = 0;
	std::atomic_bool g_viewArmed{ false };
	ID3D12Resource*  g_viewTarget = nullptr;  // AddRef'd, guarded by g_lock

	bool IsViewDesc(UINT64 a_width, UINT a_height, D3D12_RESOURCE_DIMENSION a_dim, D3D12_RESOURCE_FLAGS a_flags, UINT a_samples,
		DXGI_FORMAT a_fmt)
	{
		if (!g_viewArmed.load() || a_dim != D3D12_RESOURCE_DIMENSION_TEXTURE2D || a_width != g_viewW || a_height != g_viewH ||
			a_samples > 1 || (a_flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) {
			return false;
		}
		if (a_fmt != DXGI_FORMAT_R8G8B8A8_TYPELESS && a_fmt != DXGI_FORMAT_R8G8B8A8_UNORM && a_fmt != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) {
			return false;
		}
		bool expected = true;
		return g_viewArmed.compare_exchange_strong(expected, false);  // first match only
	}

	void CaptureView(const char* a_via, void** a_out, DXGI_FORMAT a_fmt, D3D12_RESOURCE_FLAGS a_flags)
	{
		if (!a_out || !*a_out) {
			return;
		}
		ID3D12Resource* res = nullptr;
		if (FAILED(static_cast<IUnknown*>(*a_out)->QueryInterface(IID_PPV_ARGS(&res)))) {
			return;
		}
		std::lock_guard lk(g_lock);
		if (g_viewTarget) {
			g_viewTarget->Release();
		}
		g_viewTarget = res;
		Log("view target captured via %s: %ux%u fmt=%d flags=0x%X", a_via, g_viewW, g_viewH, a_fmt, (unsigned)a_flags);
	}

	bool IsScreenDesc(UINT64 a_width, UINT a_height, D3D12_RESOURCE_DIMENSION a_dim, DXGI_FORMAT a_fmt)
	{
		return a_dim == D3D12_RESOURCE_DIMENSION_TEXTURE2D && a_width == g_width && a_height == g_height &&
		       (a_fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS || a_fmt == DXGI_FORMAT_R8G8B8A8_UNORM ||
				   a_fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
	}

	// ---- black screen diagnosis: textures that look like the screen texture but are not taken ----
	// A texture optimizer that halves textures makes it 378x666 (or 189x333 ...); a compressor makes it BC7 at the full
	// size. Neither matches IsScreenDesc, so the screen stays black: remember the last one for Screen::Diagnose.
	std::atomic_bool          g_installed{ false };
	std::mutex                g_nearLock;
	Screen::Diagnosis::Cause  g_nearCause = Screen::Diagnosis::kNotSeen;
	std::uint32_t             g_nearW = 0, g_nearH = 0;
	int                       g_nearFmt = 0;

	void NoteTexture(const char* a_via, UINT64 a_width, UINT a_height, D3D12_RESOURCE_DIMENSION a_dim, DXGI_FORMAT a_fmt)
	{
		if (a_dim != D3D12_RESOURCE_DIMENSION_TEXTURE2D || !g_width || IsScreenDesc(a_width, a_height, a_dim, a_fmt)) {
			return;
		}
		auto cause = Screen::Diagnosis::kNotSeen;
		if (a_width == g_width && a_height == g_height) {
			cause = Screen::Diagnosis::kConverted;  // the right size in another format (BC7, BGRA ...)
		} else {
			for (int k = 1; k <= 4; ++k) {  // exactly 1/2 .. 1/16 of the size: top mips dropped or the file downscaled
				if (a_width == std::max(1u, g_width >> k) && a_height == std::max(1u, g_height >> k)) {
					cause = Screen::Diagnosis::kDownscaled;
					break;
				}
			}
		}
		if (cause == Screen::Diagnosis::kNotSeen) {
			return;
		}
		std::lock_guard lk(g_nearLock);
		if (g_nearCause == cause && g_nearW == a_width && g_nearH == a_height && g_nearFmt == int(a_fmt)) {
			return;
		}
		g_nearCause = cause;
		g_nearW = std::uint32_t(a_width);
		g_nearH = a_height;
		g_nearFmt = int(a_fmt);
		Log("screen texture look-alike via %s: %llux%u fmt=%d (wanted %ux%u RGBA8): not used, the phone screen stays black",
			a_via, (unsigned long long)a_width, a_height, int(a_fmt), g_width, g_height);
	}

	void Capture(const char* a_via, REFIID a_riid, void** a_out, DXGI_FORMAT a_fmt, UINT16 a_mips)
	{
		if (!a_out || !*a_out) {
			return;
		}
		ID3D12Resource* res = nullptr;
		if (FAILED(static_cast<IUnknown*>(*a_out)->QueryInterface(IID_PPV_ARGS(&res)))) {
			return;
		}
		(void)a_riid;
		std::lock_guard lk(g_lock);
		if (g_target) {
			g_target->Release();
		}
		g_target = res;  // keep the QueryInterface reference
		const auto n = ++g_matches;
		Log("screen texture captured via %s: %ux%u fmt=%d mips=%u (match #%u)", a_via, g_width, g_height, a_fmt, a_mips, n);
	}

	HRESULT STDMETHODCALLTYPE CreateCommitted_Hook(ID3D12Device* a_this, const D3D12_HEAP_PROPERTIES* a_heap,
		D3D12_HEAP_FLAGS a_flags, const D3D12_RESOURCE_DESC* a_desc, D3D12_RESOURCE_STATES a_state,
		const D3D12_CLEAR_VALUE* a_clear, REFIID a_riid, void** a_out)
	{
		if (a_desc) NoteTexture("CreateCommittedResource", a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
		if (a_desc && IsViewDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Flags, a_desc->SampleDesc.Count, a_desc->Format)) {
			D3D12_RESOURCE_DESC desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			auto hr = g_createCommitted(a_this, a_heap, a_flags, &desc, a_state, a_clear, a_riid, a_out);
			if (FAILED(hr)) {
				hr = g_createCommitted(a_this, a_heap, a_flags, a_desc, a_state, a_clear, a_riid, a_out);
				if (SUCCEEDED(hr)) Log("view target via CreateCommittedResource would not take simultaneous access; not used");
				return hr;
			}
			CaptureView("CreateCommittedResource", a_out, desc.Format, desc.Flags);
			return hr;
		}
		if (a_desc && IsScreenDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format)) {
			D3D12_RESOURCE_DESC desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			const auto hr = g_createCommitted(a_this, a_heap, a_flags, &desc, a_state, a_clear, a_riid, a_out);
			if (SUCCEEDED(hr)) {
				Capture("CreateCommittedResource", a_riid, a_out, desc.Format, desc.MipLevels);
			}
			return hr;
		}
		return g_createCommitted(a_this, a_heap, a_flags, a_desc, a_state, a_clear, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreatePlaced_Hook(ID3D12Device* a_this, ID3D12Heap* a_heap, UINT64 a_offset,
		const D3D12_RESOURCE_DESC* a_desc, D3D12_RESOURCE_STATES a_state, const D3D12_CLEAR_VALUE* a_clear,
		REFIID a_riid, void** a_out)
	{
		if (a_desc) NoteTexture("CreatePlacedResource", a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
		if (a_desc && IsViewDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Flags, a_desc->SampleDesc.Count, a_desc->Format)) {
			D3D12_RESOURCE_DESC desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			auto hr = g_createPlaced(a_this, a_heap, a_offset, &desc, a_state, a_clear, a_riid, a_out);
			if (FAILED(hr)) {
				hr = g_createPlaced(a_this, a_heap, a_offset, a_desc, a_state, a_clear, a_riid, a_out);
				if (SUCCEEDED(hr)) Log("view target via CreatePlacedResource would not take simultaneous access; not used");
				return hr;
			}
			CaptureView("CreatePlacedResource", a_out, desc.Format, desc.Flags);
			return hr;
		}
		if (a_desc && IsScreenDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format)) {
			D3D12_RESOURCE_DESC desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			const auto hr = g_createPlaced(a_this, a_heap, a_offset, &desc, a_state, a_clear, a_riid, a_out);
			if (SUCCEEDED(hr)) {
				Capture("CreatePlacedResource", a_riid, a_out, desc.Format, desc.MipLevels);
			} else {
				Log("CreatePlacedResource with simultaneous access failed (0x%08X); retrying without", (unsigned)hr);
				const auto hr2 = g_createPlaced(a_this, a_heap, a_offset, a_desc, a_state, a_clear, a_riid, a_out);
				if (SUCCEEDED(hr2)) {
					Capture("CreatePlacedResource (no simultaneous)", a_riid, a_out, a_desc->Format, a_desc->MipLevels);
				}
				return hr2;
			}
			return hr;
		}
		return g_createPlaced(a_this, a_heap, a_offset, a_desc, a_state, a_clear, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreatePlaced1_Hook(ID3D12Device* a_this, ID3D12Heap* a_heap, UINT64 a_offset,
		const D3D12_RESOURCE_DESC1* a_desc, D3D12_RESOURCE_STATES a_state, const D3D12_CLEAR_VALUE* a_clear,
		REFIID a_riid, void** a_out)
	{
		if (a_desc) NoteTexture("CreatePlacedResource1", a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
		if (a_desc && IsViewDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Flags, a_desc->SampleDesc.Count, a_desc->Format)) {
			D3D12_RESOURCE_DESC1 desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			auto hr = g_createPlaced1(a_this, a_heap, a_offset, &desc, a_state, a_clear, a_riid, a_out);
			if (FAILED(hr)) {
				hr = g_createPlaced1(a_this, a_heap, a_offset, a_desc, a_state, a_clear, a_riid, a_out);
				if (SUCCEEDED(hr)) Log("view target via CreatePlacedResource1 would not take simultaneous access; not used");
				return hr;
			}
			CaptureView("CreatePlacedResource1", a_out, desc.Format, desc.Flags);
			return hr;
		}
		if (a_desc && IsScreenDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format)) {
			D3D12_RESOURCE_DESC1 desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			const auto hr = g_createPlaced1(a_this, a_heap, a_offset, &desc, a_state, a_clear, a_riid, a_out);
			if (SUCCEEDED(hr)) {
				Capture("CreatePlacedResource1", a_riid, a_out, desc.Format, desc.MipLevels);
			}
			return hr;
		}
		return g_createPlaced1(a_this, a_heap, a_offset, a_desc, a_state, a_clear, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreatePlaced2_Hook(ID3D12Device* a_this, ID3D12Heap* a_heap, UINT64 a_offset,
		const D3D12_RESOURCE_DESC1* a_desc, D3D12_BARRIER_LAYOUT a_layout, const D3D12_CLEAR_VALUE* a_clear,
		UINT32 a_numCastable, const DXGI_FORMAT* a_castable, REFIID a_riid, void** a_out)
	{
		if (a_desc) NoteTexture("CreatePlacedResource2", a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
		if (a_desc && IsViewDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Flags, a_desc->SampleDesc.Count, a_desc->Format)) {
			D3D12_RESOURCE_DESC1 desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			auto hr = g_createPlaced2(a_this, a_heap, a_offset, &desc, a_layout, a_clear, a_numCastable, a_castable, a_riid, a_out);
			if (FAILED(hr)) {
				hr = g_createPlaced2(a_this, a_heap, a_offset, a_desc, a_layout, a_clear, a_numCastable, a_castable, a_riid, a_out);
				if (SUCCEEDED(hr)) Log("view target via CreatePlacedResource2 would not take simultaneous access; not used");
				return hr;
			}
			CaptureView("CreatePlacedResource2", a_out, desc.Format, desc.Flags);
			return hr;
		}
		if (a_desc && IsScreenDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format)) {
			D3D12_RESOURCE_DESC1 desc = *a_desc;
			desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
			const auto hr = g_createPlaced2(a_this, a_heap, a_offset, &desc, a_layout, a_clear, a_numCastable, a_castable, a_riid, a_out);
			if (SUCCEEDED(hr)) {
				Capture("CreatePlacedResource2", a_riid, a_out, desc.Format, desc.MipLevels);
			}
			return hr;
		}
		return g_createPlaced2(a_this, a_heap, a_offset, a_desc, a_layout, a_clear, a_numCastable, a_castable, a_riid, a_out);
	}

	// ---- the other creation methods: the screen texture only (no view target) ----
	// The game, the driver or a wrapper may create the texture through any of them; on some machines the four hooks
	// above never saw it (1.3.2 logs: "texture NOT captured, matches 0").

	// a_create(desc): first with simultaneous access (the writer copies without barriers), then as asked
	template <class Desc, class Create>
	HRESULT CreateScreen(const char* a_via, const Desc* a_desc, REFIID a_riid, void** a_out, Create&& a_create)
	{
		Desc desc = *a_desc;
		desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS;
		const auto hr = a_create(&desc);
		if (SUCCEEDED(hr)) {
			Capture(a_via, a_riid, a_out, desc.Format, desc.MipLevels);
			return hr;
		}
		Log("%s with simultaneous access failed (0x%08X); retrying without", a_via, (unsigned)hr);
		const auto hr2 = a_create(a_desc);
		if (SUCCEEDED(hr2)) {
			Capture(a_via, a_riid, a_out, a_desc->Format, a_desc->MipLevels);
		}
		return hr2;
	}

	template <class Desc>
	bool IsScreen(const char* a_via, const Desc* a_desc)
	{
		if (!a_desc) {
			return false;
		}
		NoteTexture(a_via, a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
		return IsScreenDesc(a_desc->Width, a_desc->Height, a_desc->Dimension, a_desc->Format);
	}

	HRESULT STDMETHODCALLTYPE CreateReserved_Hook(ID3D12Device* a_this, const D3D12_RESOURCE_DESC* a_desc,
		D3D12_RESOURCE_STATES a_state, const D3D12_CLEAR_VALUE* a_clear, REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateReservedResource", a_desc)) {
			return CreateScreen("CreateReservedResource", a_desc, a_riid, a_out,
				[&](const D3D12_RESOURCE_DESC* d) { return g_createReserved(a_this, d, a_state, a_clear, a_riid, a_out); });
		}
		return g_createReserved(a_this, a_desc, a_state, a_clear, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreateCommitted1_Hook(ID3D12Device* a_this, const D3D12_HEAP_PROPERTIES* a_heap,
		D3D12_HEAP_FLAGS a_flags, const D3D12_RESOURCE_DESC* a_desc, D3D12_RESOURCE_STATES a_state,
		const D3D12_CLEAR_VALUE* a_clear, ID3D12ProtectedResourceSession* a_session, REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateCommittedResource1", a_desc)) {
			return CreateScreen("CreateCommittedResource1", a_desc, a_riid, a_out, [&](const D3D12_RESOURCE_DESC* d) {
				return g_createCommitted1(a_this, a_heap, a_flags, d, a_state, a_clear, a_session, a_riid, a_out);
			});
		}
		return g_createCommitted1(a_this, a_heap, a_flags, a_desc, a_state, a_clear, a_session, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreateReserved1_Hook(ID3D12Device* a_this, const D3D12_RESOURCE_DESC* a_desc,
		D3D12_RESOURCE_STATES a_state, const D3D12_CLEAR_VALUE* a_clear, ID3D12ProtectedResourceSession* a_session,
		REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateReservedResource1", a_desc)) {
			return CreateScreen("CreateReservedResource1", a_desc, a_riid, a_out, [&](const D3D12_RESOURCE_DESC* d) {
				return g_createReserved1(a_this, d, a_state, a_clear, a_session, a_riid, a_out);
			});
		}
		return g_createReserved1(a_this, a_desc, a_state, a_clear, a_session, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreateCommitted2_Hook(ID3D12Device* a_this, const D3D12_HEAP_PROPERTIES* a_heap,
		D3D12_HEAP_FLAGS a_flags, const D3D12_RESOURCE_DESC1* a_desc, D3D12_RESOURCE_STATES a_state,
		const D3D12_CLEAR_VALUE* a_clear, ID3D12ProtectedResourceSession* a_session, REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateCommittedResource2", a_desc)) {
			return CreateScreen("CreateCommittedResource2", a_desc, a_riid, a_out, [&](const D3D12_RESOURCE_DESC1* d) {
				return g_createCommitted2(a_this, a_heap, a_flags, d, a_state, a_clear, a_session, a_riid, a_out);
			});
		}
		return g_createCommitted2(a_this, a_heap, a_flags, a_desc, a_state, a_clear, a_session, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreateCommitted3_Hook(ID3D12Device* a_this, const D3D12_HEAP_PROPERTIES* a_heap,
		D3D12_HEAP_FLAGS a_flags, const D3D12_RESOURCE_DESC1* a_desc, D3D12_BARRIER_LAYOUT a_layout,
		const D3D12_CLEAR_VALUE* a_clear, ID3D12ProtectedResourceSession* a_session, UINT32 a_numCastable,
		const DXGI_FORMAT* a_castable, REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateCommittedResource3", a_desc)) {
			return CreateScreen("CreateCommittedResource3", a_desc, a_riid, a_out, [&](const D3D12_RESOURCE_DESC1* d) {
				return g_createCommitted3(a_this, a_heap, a_flags, d, a_layout, a_clear, a_session, a_numCastable, a_castable, a_riid, a_out);
			});
		}
		return g_createCommitted3(a_this, a_heap, a_flags, a_desc, a_layout, a_clear, a_session, a_numCastable, a_castable, a_riid, a_out);
	}

	HRESULT STDMETHODCALLTYPE CreateReserved2_Hook(ID3D12Device* a_this, const D3D12_RESOURCE_DESC* a_desc,
		D3D12_BARRIER_LAYOUT a_layout, const D3D12_CLEAR_VALUE* a_clear, ID3D12ProtectedResourceSession* a_session,
		UINT32 a_numCastable, const DXGI_FORMAT* a_castable, REFIID a_riid, void** a_out)
	{
		if (IsScreen("CreateReservedResource2", a_desc)) {
			return CreateScreen("CreateReservedResource2", a_desc, a_riid, a_out, [&](const D3D12_RESOURCE_DESC* d) {
				return g_createReserved2(a_this, d, a_layout, a_clear, a_session, a_numCastable, a_castable, a_riid, a_out);
			});
		}
		return g_createReserved2(a_this, a_desc, a_layout, a_clear, a_session, a_numCastable, a_castable, a_riid, a_out);
	}

	// ---- writer: our own command list, executed on the game's direct queue before its lists ----

	constexpr int kSlots = 3;

	struct Writer
	{
		ID3D12Device*                      device = nullptr;
		ID3D12CommandAllocator*            alloc[kSlots]{};
		ID3D12GraphicsCommandList*         list = nullptr;
		ID3D12Resource*                    upload[kSlots]{};
		std::uint8_t*                      mapped[kSlots]{};
		UINT64                             fenceValue[kSlots]{};
		ID3D12Fence*                       fence = nullptr;
		UINT64                             nextFence = 1;
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		int                                slot = 0;
		bool                               ok = false;
		bool                               failed = false;
	} g_w;

	bool InitWriter(ID3D12Resource* a_target)
	{
		if (g_w.ok) {
			return true;
		}
		if (g_w.failed) {
			return false;
		}
		g_w.failed = true;  // cleared on success
		if (FAILED(a_target->GetDevice(IID_PPV_ARGS(&g_w.device)))) {
			Log("writer: GetDevice failed");
			return false;
		}
		const auto desc = a_target->GetDesc();
		UINT64     total = 0;
		g_w.device->GetCopyableFootprints(&desc, 0, 1, 0, &g_w.footprint, nullptr, nullptr, &total);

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

		for (int i = 0; i < kSlots; ++i) {
			if (FAILED(g_w.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_w.alloc[i]))) ||
				FAILED(g_w.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
					nullptr, IID_PPV_ARGS(&g_w.upload[i]))) ||
				FAILED(g_w.upload[i]->Map(0, nullptr, reinterpret_cast<void**>(&g_w.mapped[i])))) {
				Log("writer: slot %d setup failed", i);
				return false;
			}
		}
		if (FAILED(g_w.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_w.alloc[0], nullptr, IID_PPV_ARGS(&g_w.list))) ||
			FAILED(g_w.list->Close()) ||
			FAILED(g_w.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_w.fence)))) {
			Log("writer: command list / fence setup failed");
			return false;
		}
		g_w.ok = true;
		g_w.failed = false;
		Log("writer ready: footprint rowPitch=%u size=%llu, format %d", g_w.footprint.Footprint.RowPitch,
			(unsigned long long)total, desc.Format);
		return true;
	}

	// Animated test pattern: colour bands that scroll down, a white frame, and a moving square.
	void FillPattern(std::uint8_t* a_dst, std::uint32_t a_frame)
	{
		const auto pitch = g_w.footprint.Footprint.RowPitch;
		for (std::uint32_t y = 0; y < g_height; ++y) {
			auto* row = a_dst + std::size_t(y) * pitch;
			const std::uint32_t band = ((y + a_frame * 6) / 74) % 6;
			static constexpr std::uint8_t colors[6][3] = {
				{ 255, 40, 40 }, { 255, 200, 0 }, { 40, 220, 60 }, { 0, 200, 255 }, { 60, 80, 255 }, { 220, 40, 255 }
			};
			for (std::uint32_t x = 0; x < g_width; ++x) {
				auto* p = row + std::size_t(x) * 4;
				const bool border = x < 12 || y < 12 || x >= g_width - 12 || y >= g_height - 12;
				const std::uint32_t sx = (a_frame * 7) % (g_width - 80);
				const bool square = x >= sx && x < sx + 80 && y >= g_height / 2 - 40 && y < g_height / 2 + 40;
				// variant marker: N white squares (24 px, 6 px gap, wrapping every 14) near the top, on black
				const std::uint32_t mx = x >= 24 ? (x - 24) : 0xFFFF, my = y >= 30 ? (y - 30) : 0xFFFF;
				const std::uint32_t idx = (my / 34) * 14 + mx / 30;
				const bool inBand = x >= 24 && y >= 30 && my / 34 < 2 && mx / 30 < 14;
				const bool mark = inBand && idx < g_marker.load() && (mx % 30) < 24 && (my % 34) < 24;
				if (inBand) {
					p[0] = p[1] = p[2] = mark ? 255 : 0;
				} else if (border || square) {
					p[0] = p[1] = p[2] = 255;
				} else {
					p[0] = colors[band][0];
					p[1] = colors[band][1];
					p[2] = colors[band][2];
				}
				p[3] = 255;
			}
		}
	}

	// direct queues seen in ExecuteCommandLists and how often (the camera copies the back buffer on the busiest)
	struct QueueCount
	{
		ID3D12CommandQueue* queue = nullptr;
		std::uint64_t       calls = 0;
	};
	std::mutex g_queueLock;
	QueueCount g_queues[8];

	void CountQueue(ID3D12CommandQueue* a_queue)
	{
		std::lock_guard lk(g_queueLock);
		for (auto& q : g_queues) {
			if (q.queue == a_queue) {
				++q.calls;
				return;
			}
			if (!q.queue) {
				q.queue = a_queue;
				q.calls = 1;
				Log("direct queue seen: %p", (void*)a_queue);
				return;
			}
		}
	}

	// The phone's picture is drawn by a worker thread straight into the next free upload buffer (Ui::Render takes a
	// few to tens of milliseconds); the game's ExecuteCommandLists only submits the finished frame's copy. Drawing
	// inside the hook held up the game's own render submission on every phone frame.
	std::atomic_int  g_ready{ -1 };  // slot with a finished frame for the hook to send, -1 none
	std::atomic_bool g_workerOn{ false };

	void RenderWorker()
	{
		using Clock = std::chrono::steady_clock;
		auto          last = Clock::now();
		std::uint32_t frame = 0;
		int           next = 0;
		double        sumMs = 0, maxMs = 0;
		unsigned      n = 0;
		for (;;) {
			if (!g_active.load()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(30));
				continue;
			}
			int camW = 0, camH = 0;
			// transitions: 40 fps; viewfinder: 25 fps; otherwise 15 fps
			const auto interval = std::chrono::milliseconds(Ui::Animating() ? 25 : Ui::CameraTarget(camW, camH) ? 40 : 66);
			const auto now = Clock::now();
			if (now - last < interval) {
				std::this_thread::sleep_for(std::min<Clock::duration>(interval - (now - last), std::chrono::milliseconds(5)));
				continue;
			}
			// the last frame not sent yet, or its buffer still read by the GPU
			if (g_ready.load(std::memory_order_acquire) >= 0 || g_w.fence->GetCompletedValue() < g_w.fenceValue[next]) {
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				continue;
			}
			last = now;
			if (!Ui::Render(g_w.mapped[next], g_w.footprint.Footprint.RowPitch, g_width, g_height)) {
				FillPattern(g_w.mapped[next], frame);  // no font: test pattern
			}
			++frame;
			const double ms = std::chrono::duration<double, std::milli>(Clock::now() - now).count();
			sumMs += ms, maxMs = std::max(maxMs, ms), ++n;
			if (n == 300) {
				Log("phone frames: 300 drawn, %.1f ms average, %.1f ms slowest", sumMs / n, maxMs);
				sumMs = maxMs = 0, n = 0;
			}
			g_ready.store(next, std::memory_order_release);
			next = (next + 1) % kSlots;
		}
	}

	void STDMETHODCALLTYPE Execute_Hook(ID3D12CommandQueue* a_this, UINT a_count, ID3D12CommandList* const* a_lists)
	{
		if (a_this->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
			CountQueue(a_this);
		}

		if (g_active.load() && a_this->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
			std::unique_lock lk(g_lock, std::try_to_lock);
			if (lk.owns_lock() && g_target && InitWriter(g_target)) {
				if (!g_workerOn.exchange(true)) std::thread(RenderWorker).detach();
				const int s = g_ready.load(std::memory_order_acquire);
				if (s >= 0) {
					g_w.alloc[s]->Reset();
					g_w.list->Reset(g_w.alloc[s], nullptr);
					D3D12_TEXTURE_COPY_LOCATION dst{};
					dst.pResource = g_target;
					dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
					dst.SubresourceIndex = 0;
					D3D12_TEXTURE_COPY_LOCATION src{};
					src.pResource = g_w.upload[s];
					src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
					src.PlacedFootprint = g_w.footprint;
					g_w.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
					g_w.list->Close();

					ID3D12CommandList* ours[] = { g_w.list };
					g_execute(a_this, 1, ours);
					g_w.fenceValue[s] = g_w.nextFence++;
					a_this->Signal(g_w.fence, g_w.fenceValue[s]);
					g_ready.store(-1, std::memory_order_release);

					const auto n = ++g_writes;
					if (n == 1 || n % 300 == 0) {
						Log("screen writes: %u", n);
					}
				}
			}
		}
		g_execute(a_this, a_count, a_lists);
	}

	template <class T>
	void Patch(void** a_vtbl, int a_slot, T a_hook, T& a_orig, const char* a_name)
	{
		DWORD old = 0;
		if (!VirtualProtect(&a_vtbl[a_slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old)) {
			Log("hook %s: VirtualProtect failed", a_name);
			return;
		}
		a_orig = reinterpret_cast<T>(a_vtbl[a_slot]);
		a_vtbl[a_slot] = reinterpret_cast<void*>(a_hook);
		VirtualProtect(&a_vtbl[a_slot], sizeof(void*), old, &old);
		Log("hooked %s (slot %d)", a_name, a_slot);
	}
}

namespace
{
	// ---- install checks for a black screen (Screen::MissingFiles, Screen::GraphicsMods) ----

	bool FileExists(const std::wstring& a_path)
	{
		const DWORD a = GetFileAttributesW(a_path.c_str());
		return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
	}

	bool AnyFile(const std::wstring& a_pattern)
	{
		WIN32_FIND_DATAW fd{};
		const HANDLE     h = FindFirstFileW(a_pattern.c_str(), &fd);
		if (h == INVALID_HANDLE_VALUE) {
			return false;
		}
		FindClose(h);
		return true;
	}

	// the folder Starfield.exe is in
	std::wstring GameDir()
	{
		wchar_t     buf[MAX_PATH];
		const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
		if (!n || n >= MAX_PATH) {
			return {};
		}
		std::wstring s(buf, n);
		const auto   slash = s.find_last_of(L"\\/");
		return slash == std::wstring::npos ? std::wstring{} : s.substr(0, slash);
	}

	std::wstring DocsData()
	{
		PWSTR docs = nullptr;
		if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs))) {
			return {};
		}
		std::wstring dir = docs;
		CoTaskMemFree(docs);
		return dir + L"\\My Games\\Starfield\\Data";
	}

	std::wstring Widen(const char* a_utf8)
	{
		const int n = MultiByteToWideChar(CP_UTF8, 0, a_utf8, -1, nullptr, 0);
		if (n <= 1) {
			return {};
		}
		std::wstring w(std::size_t(n - 1), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, a_utf8, -1, w.data(), n);
		return w;
	}

	// a module of this name loaded from inside the game folder (a proxy DLL put there by a mod), not from System32
	bool ProxyLoaded(const wchar_t* a_name, const std::wstring& a_game)
	{
		const HMODULE m = GetModuleHandleW(a_name);
		if (!m || a_game.empty()) {
			return false;
		}
		wchar_t     buf[MAX_PATH];
		const DWORD n = GetModuleFileNameW(m, buf, MAX_PATH);
		return n && n < MAX_PATH && n > a_game.size() && _wcsnicmp(buf, a_game.c_str(), a_game.size()) == 0 &&
		       (buf[a_game.size()] == L'\\' || buf[a_game.size()] == L'/');
	}
}

namespace Screen
{
	bool Install(std::uint32_t a_width, std::uint32_t a_height, LogFn a_log)
	{
		g_log = a_log;
		g_width = a_width;
		g_height = a_height;

		ID3D12Device* dev = nullptr;
		if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) {
			Log("D3D12CreateDevice (dummy) failed; screen writer disabled");
			return false;
		}
		D3D12_COMMAND_QUEUE_DESC qd{};
		qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
		ID3D12CommandQueue* queue = nullptr;
		if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
			Log("CreateCommandQueue (dummy) failed; screen writer disabled");
			dev->Release();
			return false;
		}

		auto** dv = *reinterpret_cast<void***>(dev);
		auto** qv = *reinterpret_cast<void***>(queue);
		Patch(dv, kSlotCreateCommittedResource, &CreateCommitted_Hook, g_createCommitted, "CreateCommittedResource");
		Patch(dv, kSlotCreatePlacedResource, &CreatePlaced_Hook, g_createPlaced, "CreatePlacedResource");
		Patch(dv, kSlotCreateReservedResource, &CreateReserved_Hook, g_createReserved, "CreateReservedResource");
		// the newer methods only where the runtime has them (a shorter vtable must not be written past its end)
		auto has = [&](REFIID a_iid, const char* a_name) {
			IUnknown* p = nullptr;
			if (FAILED(dev->QueryInterface(a_iid, reinterpret_cast<void**>(&p))) || !p) {
				Log("%s not available: its creation methods are not hooked", a_name);
				return false;
			}
			p->Release();
			return true;
		};
		if (has(__uuidof(ID3D12Device4), "ID3D12Device4")) {
			Patch(dv, kSlotCreateCommittedResource1, &CreateCommitted1_Hook, g_createCommitted1, "CreateCommittedResource1");
			Patch(dv, kSlotCreateReservedResource1, &CreateReserved1_Hook, g_createReserved1, "CreateReservedResource1");
		}
		if (has(__uuidof(ID3D12Device8), "ID3D12Device8")) {
			Patch(dv, kSlotCreateCommittedResource2, &CreateCommitted2_Hook, g_createCommitted2, "CreateCommittedResource2");
			Patch(dv, kSlotCreatePlacedResource1, &CreatePlaced1_Hook, g_createPlaced1, "CreatePlacedResource1");
		}
		if (has(__uuidof(ID3D12Device10), "ID3D12Device10")) {
			Patch(dv, kSlotCreateCommittedResource3, &CreateCommitted3_Hook, g_createCommitted3, "CreateCommittedResource3");
			Patch(dv, kSlotCreatePlacedResource2, &CreatePlaced2_Hook, g_createPlaced2, "CreatePlacedResource2");
			Patch(dv, kSlotCreateReservedResource2, &CreateReserved2_Hook, g_createReserved2, "CreateReservedResource2");
		}
		Patch(qv, kSlotExecuteCommandLists, &Execute_Hook, g_execute, "ExecuteCommandLists");

		// the vtables live in the D3D12 runtime and stay valid; the dummy objects are no longer needed
		queue->Release();
		dev->Release();
		Log("screen writer armed for %ux%u RGBA8 textures", a_width, a_height);
		g_installed = true;
		return true;
	}

	void WatchViewTarget(std::uint32_t a_width, std::uint32_t a_height)
	{
		g_viewW = a_width;
		g_viewH = a_height;
	}

	void ArmViewTarget()
	{
		g_viewArmed = true;
	}

	ID3D12Resource* ViewTarget()
	{
		std::lock_guard lk(g_lock);
		if (g_viewTarget) {
			g_viewTarget->AddRef();
		}
		return g_viewTarget;
	}

	ID3D12CommandQueue* MainQueue()
	{
		std::lock_guard lk(g_queueLock);
		const QueueCount* best = nullptr;
		for (const auto& q : g_queues) {
			if (q.queue && (!best || q.calls > best->calls)) {
				best = &q;
			}
		}
		if (!best) {
			return nullptr;
		}
		best->queue->AddRef();
		return best->queue;
	}

	Diagnosis Diagnose()
	{
		Diagnosis d;
		{
			std::lock_guard lk(g_lock);
			if (g_target) {
				d.cause = Diagnosis::kCaptured;
				return d;
			}
		}
		if (!g_installed.load()) {
			d.cause = Diagnosis::kNoHooks;
			return d;
		}
		std::lock_guard lk(g_nearLock);
		d.cause = g_nearCause;
		d.width = g_nearW;
		d.height = g_nearH;
		d.format = g_nearFmt;
		return d;
	}

	std::string MissingFiles(const char* a_mesh)
	{
		const auto game = GameDir();
		if (game.empty()) {
			return {};
		}
		const auto data = game + L"\\Data";
		if (AnyFile(data + L"\\StarPhoneProMax - *.ba2")) {
			return {};  // packed: the archive's contents are not checked
		}
		const auto docs = DocsData();
		std::vector<std::wstring> files{ L"Textures\\PhoneTest\\PhoneScreenTest.dds" };
		if (a_mesh && *a_mesh) {
			files.push_back(L"Meshes\\" + Widen(a_mesh));
		}
		std::string missing;
		for (const auto& f : files) {
			if (FileExists(data + L"\\" + f) || (!docs.empty() && FileExists(docs + L"\\" + f))) {
				continue;
			}
			const auto slash = f.find_last_of(L"\\/");
			const auto name = f.substr(slash == std::wstring::npos ? 0 : slash + 1);
			if (!missing.empty()) missing += ", ";
			for (const wchar_t c : name) missing += c < 0x80 ? char(c) : '?';  // our file names are ASCII
			Log("black screen check: %ls is in neither %ls nor %ls", f.c_str(), data.c_str(), docs.c_str());
		}
		return missing;
	}

	std::string GraphicsMods()
	{
		const auto game = GameDir();
		if (game.empty()) {
			return {};
		}
		std::string found;
		auto add = [&](const char* a_name) {
			if (found.find(a_name) != std::string::npos) return;
			if (!found.empty()) found += ", ";
			found += a_name;
		};
		if (AnyFile(game + L"\\OptiScaler.ini") || GetModuleHandleW(L"OptiScaler.dll") || GetModuleHandleW(L"OptiScaler.asi")) add("OptiScaler");
		if (AnyFile(game + L"\\ReShade.ini") || AnyFile(game + L"\\*.addon64") || GetModuleHandleW(L"ReShade64.dll")) add("ReShade");
		if (AnyFile(game + L"\\dlssg_to_fsr3*.dll")) add("DLSS-to-FSR3 frame generation");
		// any other D3D12 / DXGI proxy in the game folder (Starfield's own D3D12 runtime is D3D12\D3D12Core.dll)
		for (const wchar_t* dll : { L"dxgi.dll", L"d3d12.dll", L"d3d11.dll" }) {
			if (ProxyLoaded(dll, game)) {
				char name[32];
				std::snprintf(name, sizeof(name), "%ls", dll);
				add(name);
			}
		}
		if (!found.empty()) {
			Log("black screen check: graphics mods in the game folder: %s", found.c_str());
		}
		return found;
	}

	void SetMarker(std::uint32_t a_count)
	{
		g_marker = a_count;
	}

	void SetActive(bool a_active)
	{
		g_active = a_active;
		Log("screen writer %s (texture %s, matches %u, writes %u)", a_active ? "ON" : "OFF",
			g_target ? "captured" : "NOT captured", g_matches.load(), g_writes.load());
		if (!a_active) {
			// The game makes a new screen texture on every open and frees the old one once the phone is away. Our
			// reference keeps the resource object, not its place in the game's texture heap: that memory goes to other
			// textures. Writing there on the next open (before the new texture is caught) painted the world (yellow
			// fog, black ground) until a restart. So forget the texture here; the next open writes only once its own
			// texture is caught.
			std::lock_guard lk(g_lock);
			if (g_target) {
				g_target->Release();
				g_target = nullptr;
			}
		}
	}
}
