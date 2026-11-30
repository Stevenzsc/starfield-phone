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

	void Scan(const void* a_head, const char* a_who)
	{
		int guard = 0;  // a frame has a few dozen events at most
		for (auto* e = static_cast<const std::uint8_t*>(a_head); e && guard < 256; e = Field<const std::uint8_t*>(e, 0x18), ++guard) {
			const auto device = Field<std::uint8_t>(e, 0x08);
			const auto type = Field<std::uint32_t>(e, 0x10);
			if (device != kDeviceGamepad || type != kEventButton) {
				if (g_loggedOther.load(std::memory_order_relaxed) < 4) {
					++g_loggedOther;
					REX::INFO("padhook: {} event device {} type {}", a_who, device, type);
				}
				continue;
			}
			const auto code = Field<std::uint32_t>(e, 0x30);
			const auto value = Field<float>(e, 0x48);
			const auto held = Field<float>(e, 0x4C);
			if (g_loggedPad.load(std::memory_order_relaxed) < 12) {
				++g_loggedPad;
				REX::INFO("padhook: {} gamepad button {:X} value {:.2f} held {:.2f}", a_who, code, value, held);
			}
			Gamepad::FeedGame(code, value, held);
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
		std::uint32_t old = 0;
		if (!REX::W32::VirtualProtect(slot, sizeof(*slot), REX::W32::PAGE_READWRITE, &old)) {
			REX::ERROR("padhook: {}: VirtualProtect failed", a_name);
			return false;
		}
		a_orig = reinterpret_cast<Process_t>(*slot);
		*slot = reinterpret_cast<std::uintptr_t>(a_hook);
		REX::W32::VirtualProtect(slot, sizeof(*slot), old, &old);
		REX::INFO("padhook: {} receiver hooked (original {:X})", a_name, reinterpret_cast<std::uintptr_t>(a_orig));
		return true;
	}
}

namespace PadHook
{
	void Install()
	{
		Replace(kCameraReceiverVtbl, &Camera_Hook, g_origCamera, "camera");
		Replace(kMenuControlsReceiverVtbl, &Menu_Hook, g_origMenu, "menu");
	}
}
