// Controller buttons from the game's own input queue, for the phone (Gamepad::FeedGame).
//
// XInput alone misses the pads the game reads some other way: a PS5 controller did nothing at all (user report), and an
// Xbox pad only worked part of the time. The game's input events cover every pad the game itself supports.
//
// Starfield.exe 1.16.244 (Ghidra, static analysis):
// - BSPCGamepadDevice::Poll (vtable slot 2, FUN_142300720) reads the pad through GameInput and makes one ButtonEvent
//   per button and frame while it is down or was just released (FUN_1422FC2A0). The idCode is the button's XInput
//   mask (table at 0x145973D60: GameInput DPadUp -> 0x1, ..., A -> 0x1000, Y -> 0x8000); the triggers are 9 and 10, the
//   thumbsticks 11 and 12 (thumbstick events).
// - Event fields (FUN_1422DA4A0 fills a pooled ButtonEvent): u8 device type +0x08 (2 = gamepad), u32 event type +0x10
//   (0 = button), next event +0x18, idCode +0x30, value +0x48 (1 down, 0 released; triggers 0..1), held seconds +0x4C.
// - Every BSInputEventReceiver gets the frame's list in PerformInputProcessing (vtable slot 1, argument = list head).
//   Hooked here: PlayerCamera's receiver (vtable ID 459715, subobject +0x48, FUN_141E8BC00) and MenuControls' (vtable
//   ID 460734, FUN_141ED4660). Both walk the list by +0x18 and skip events with status +0x24 == 2. Both may see the
//   same list; feeding an event twice changes nothing.
// NOT yet verified in game: the first events of each kind are logged (PhoneTest.log "padhook:").

#include "pch.h"
#include "padhook.h"

#include "gamepad.h"

#include <windows.h>
#undef ERROR  // wingdi.h's ERROR macro breaks REX::ERROR

#include <atomic>
#include <cstdint>

namespace
{
	constexpr REL::ID kCameraReceiverVtbl{ 459715 };
	constexpr REL::ID kMenuControlsReceiverVtbl{ 460734 };

	constexpr std::uint8_t  kDeviceGamepad = 2;
	constexpr std::uint32_t kEventButton = 0;

	using Process_t = void (*)(void* a_receiver, const void* a_head);
	Process_t g_origCamera = nullptr;
	Process_t g_origMenu = nullptr;

	// the first few events are logged, to check the layout in game
	std::atomic_int g_loggedPad{ 0 };
	std::atomic_int g_loggedOther{ 0 };

	template <class T>
	T Field(const std::uint8_t* a_event, std::size_t a_offset)
	{
		return *reinterpret_cast<const T*>(a_event + a_offset);
	}

	// A user-mode heap address (canonical, below 0x7FFF'FFFF'FFFF) aligned to 8: anything else is not an event.
	bool Plausible(const void* a_p)
	{
		const auto v = reinterpret_cast<std::uintptr_t>(a_p);
		return v >= 0x10000 && v < 0x00007FFFFFFFFFFFull && (v & 7) == 0;
	}

	struct PadEvent
	{
		std::uint32_t code;
		float         value;
		float         held;
	};
	struct OtherEvent
	{
		std::uint8_t  device;
		std::uint32_t type;
	};
	constexpr int kMaxEvents = 64;

	// Read the list only (no C++ objects here, so SEH can guard it). Some list reached this hook while docking with
	// other mods installed (crash reports: StarfieldPauseLODHold / GravNav in the stack) whose +0x18 led to a garbage
	// pointer; a bad pointer now ends the walk, and a fault there is caught. Returns false if the walk faulted.
	// Every input event starts with its class's vtable, which lies in Starfield.exe: a list entry without one is not an
	// event (the walk stops there).
	std::uintptr_t g_exeLo = 0, g_exeHi = 0;
	void InitExeRange()
	{
		const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
		const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
		g_exeLo = reinterpret_cast<std::uintptr_t>(base);
		g_exeHi = g_exeLo + nt->OptionalHeader.SizeOfImage;
	}

	// why a walk ended early (for the log): 0 = the list's end, 1 = a next pointer that is no address, 2 = an entry
	// without a Starfield.exe vtable; a_bad = that pointer, a_at = its position in the list
	struct Stop
	{
		int            reason = 0;
		std::uintptr_t bad = 0;
		int            at = 0;
	};

	bool Collect(const void* a_head, PadEvent* a_pad, int& a_padCount, OtherEvent* a_other, int& a_otherCount, Stop& a_stop)
	{
		a_padCount = a_otherCount = 0;
		a_stop = {};
		__try {
			int  guard = 0;  // a frame has a few dozen events at most
			auto e = static_cast<const std::uint8_t*>(a_head);
			for (; Plausible(e) && guard < 256; e = Field<const std::uint8_t*>(e, 0x18), ++guard) {
				const auto vtbl = Field<std::uintptr_t>(e, 0);
				if (vtbl < g_exeLo || vtbl >= g_exeHi) {
					a_stop = { 2, reinterpret_cast<std::uintptr_t>(e), guard };
					break;
				}
				const auto device = Field<std::uint8_t>(e, 0x08);
				const auto type = Field<std::uint32_t>(e, 0x10);
				if (device != kDeviceGamepad || type != kEventButton) {
					if (a_otherCount < 4) a_other[a_otherCount++] = { device, type };
					continue;
				}
				if (a_padCount < kMaxEvents) a_pad[a_padCount++] = { Field<std::uint32_t>(e, 0x30), Field<float>(e, 0x48), Field<float>(e, 0x4C) };
			}
			if (e && a_stop.reason == 0 && guard < 256) {
				a_stop = { 1, reinterpret_cast<std::uintptr_t>(e), guard };  // not null, not an address: garbage
			}
		} __except (1) {
			return false;
		}
		return true;
	}

	std::atomic_int g_faults{ 0 };
	std::atomic_int g_stops{ 0 };

	void Scan(const void* a_head, const char* a_who)
	{
		PadEvent   pad[kMaxEvents];
		OtherEvent other[4];
		int        padCount = 0, otherCount = 0;
		Stop       stop;
		if (!Collect(a_head, pad, padCount, other, otherCount, stop)) {
			if (g_faults.fetch_add(1) < 3) {
				REX::WARN("padhook: {} event list unreadable (head {:X}); skipped", a_who, reinterpret_cast<std::uintptr_t>(a_head));
			}
		} else if (stop.reason != 0 && g_stops.fetch_add(1) < 5) {
			// before 1.4.2 this entry was read and crashed the game (docking, some loads)
			REX::WARN("padhook: {} event list: stopped at entry {} ({:X}): {}; {} events read before it", a_who, stop.at, stop.bad,
				stop.reason == 1 ? "not an address" : "no game vtable", padCount + otherCount);
		}
		for (int i = 0; i < otherCount && g_loggedOther.load(std::memory_order_relaxed) < 4; ++i) {
			++g_loggedOther;
			REX::INFO("padhook: {} event device {} type {}", a_who, other[i].device, other[i].type);
		}
		for (int i = 0; i < padCount; ++i) {
			if (g_loggedPad.load(std::memory_order_relaxed) < 12) {
				++g_loggedPad;
				REX::INFO("padhook: {} gamepad button {:X} value {:.2f} held {:.2f}", a_who, pad[i].code, pad[i].value, pad[i].held);
			}
			Gamepad::FeedGame(pad[i].code, pad[i].value, pad[i].held);
		}
	}

	void Camera_Hook(void* a_receiver, const void* a_head)
	{
		Scan(a_head, "camera");
		g_origCamera(a_receiver, a_head);
	}

	void Menu_Hook(void* a_receiver, const void* a_head)
	{
		Scan(a_head, "menu");
		g_origMenu(a_receiver, a_head);
	}

	bool Replace(const REL::ID& a_vtbl, Process_t a_hook, Process_t& a_orig, const char* a_name)
	{
		auto*         slot = reinterpret_cast<std::uintptr_t*>(a_vtbl.address() + 8);  // slot 1: PerformInputProcessing
		DWORD old = 0;  // <windows.h> is included here: its PAGE_READWRITE macro breaks REX::W32::PAGE_READWRITE
		if (!VirtualProtect(slot, sizeof(*slot), PAGE_READWRITE, &old)) {
			REX::ERROR("padhook: {}: VirtualProtect failed", a_name);
			return false;
		}
		a_orig = reinterpret_cast<Process_t>(*slot);
		*slot = reinterpret_cast<std::uintptr_t>(a_hook);
		VirtualProtect(slot, sizeof(*slot), old, &old);
		REX::INFO("padhook: {} receiver hooked (original {:X})", a_name, reinterpret_cast<std::uintptr_t>(a_orig));
		return true;
	}
}

namespace PadHook
{
	void Install()
	{
		InitExeRange();
		Replace(kCameraReceiverVtbl, &Camera_Hook, g_origCamera, "camera");
		Replace(kMenuControlsReceiverVtbl, &Menu_Hook, g_origMenu, "menu");
	}
}
