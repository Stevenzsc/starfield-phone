// Save identity probe (diagnostics only). See saveprobe.h.
//
// Starfield.exe 1.16.244 (Ghidra, static analysis 2026-12-08, what this file checks in game):
// - BGSSaveLoadManager (singleton ID 883588). Save name builder FUN_14184EEC0 formats
//   "<kind><number>_<charId hex>_<flags><name hex>_<played DDHHMM>_<UTC YYYYMMDDHHMMSS>_<level>_<?>_4";
//   number = +0x38 (manual saves) / +0x48 (autosaves); character ID +0x108.
// - Seen in game (2026-12-08), not what the static reading of FUN_1418501B0 suggested: +0x70 (char*) is the current
//   save file name (the file just written after a save's success event, the loaded file on the first tick after a
//   load); **(+0x58) is the file a Load (op 6) is loading, during the load; +0x160 held only an Exitsave name around
//   the main menu; +0x118 / +0x168 / +0x940 stayed empty. Op 2 and op 0xB were not tried.
// - String entries (+0x118/+0x160/+0x168/+0x940 hold a pointer to one): +0x08 length (or, with flag bit 1 at +0x14
//   set, a pointer to the entry that holds the text), +0x10 refcount, +0x14 flags, +0x18 text.
// - PlayerCharacter (ID 922868) +0xE88 played milliseconds, +0xE80 the GetTickCount64 it was last brought up to date
//   at (getter FUN_14033A910 = ID 37711 adds the time since unless +0x112E bit 1 is set).

#include "pch.h"
#include "saveprobe.h"

#include <windows.h>
#undef ERROR  // wingdi.h's ERROR macro breaks REX::ERROR

#include <cstdint>
#include <cstring>

namespace
{
	constexpr REL::ID kSaveLoadManager{ 883588 };
	constexpr REL::ID kPlayer{ 922868 };

	struct Probe
	{
		bool          mgrOk = false, playerOk = false;
		std::uint32_t manualNo = 0, autoNo = 0, charId = 0;
		char          last[260]{}, prev[260]{}, pend168[260]{}, mostRecent[260]{}, load58[260]{}, named[260]{};
		std::uint64_t playedMs = 0, playedTick = 0, now = 0;
		std::uint8_t  playedFlags = 0;
	};

	// no C++ objects with destructors below: SEH frames
	void CopyText(char* a_out, const char* a_text)
	{
		std::size_t i = 0;
		for (; a_text[i] && i < 259; ++i) a_out[i] = (a_text[i] >= 0x20 && a_text[i] < 0x7F) ? a_text[i] : '?';
		a_out[i] = 0;
	}

	void EntryText(char* a_out, const std::uint8_t* a_entry)
	{
		for (int guard = 0; a_entry && guard < 3; ++guard) {
			const auto flags = *reinterpret_cast<const std::uint32_t*>(a_entry + 0x14);
			if (!(flags & 2)) {
				CopyText(a_out, reinterpret_cast<const char*>(a_entry + 0x18));
				return;
			}
			a_entry = *reinterpret_cast<const std::uint8_t* const*>(a_entry + 0x08);
		}
		CopyText(a_out, "<external?>");
	}

	void FieldEntry(char* a_out, const std::uint8_t* a_mgr, std::size_t a_off)
	{
		__try {
			const auto* e = *reinterpret_cast<const std::uint8_t* const*>(a_mgr + a_off);
			if (!e) CopyText(a_out, "<null>");
			else EntryText(a_out, e);
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			CopyText(a_out, "<fault>");
		}
	}

	void FieldChars(char* a_out, const std::uint8_t* a_mgr, std::size_t a_off, bool a_indirect)
	{
		__try {
			const auto* p = *reinterpret_cast<const std::uint8_t* const*>(a_mgr + a_off);
			if (p && a_indirect) p = *reinterpret_cast<const std::uint8_t* const*>(p);
			if (!p) CopyText(a_out, "<null>");
			else CopyText(a_out, reinterpret_cast<const char*>(p));
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			CopyText(a_out, "<fault>");
		}
	}

	// a char* field of the manager (no C++ objects here: SEH frame)
	void ManagerChars(char* a_out, std::size_t a_off, bool a_indirect)
	{
		const std::uint8_t* mgr = nullptr;
		__try {
			mgr = *reinterpret_cast<const std::uint8_t* const*>(kSaveLoadManager.address());
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			mgr = nullptr;
		}
		if (mgr) FieldChars(a_out, mgr, a_off, a_indirect);
		else CopyText(a_out, "<null>");
	}

	void Read(Probe& a_p)
	{
		const std::uint8_t* mgr = nullptr;
		const std::uint8_t* player = nullptr;
		__try {
			mgr = *reinterpret_cast<const std::uint8_t* const*>(kSaveLoadManager.address());
			player = *reinterpret_cast<const std::uint8_t* const*>(kPlayer.address());
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			mgr = player = nullptr;
		}
		a_p.now = GetTickCount64();
		if (mgr) {
			__try {
				a_p.manualNo = *reinterpret_cast<const std::uint32_t*>(mgr + 0x38);
				a_p.autoNo = *reinterpret_cast<const std::uint32_t*>(mgr + 0x48);
				a_p.charId = *reinterpret_cast<const std::uint32_t*>(mgr + 0x108);
				a_p.mgrOk = true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				a_p.mgrOk = false;
			}
			if (a_p.mgrOk) {
				FieldEntry(a_p.last, mgr, 0x160);
				FieldEntry(a_p.prev, mgr, 0x118);
				FieldEntry(a_p.pend168, mgr, 0x168);
				FieldChars(a_p.mostRecent, mgr, 0x70, false);
				FieldChars(a_p.load58, mgr, 0x58, true);
				FieldEntry(a_p.named, mgr, 0x940);
			}
		}
		if (player) {
			__try {
				a_p.playedMs = *reinterpret_cast<const std::uint64_t*>(player + 0xE88);
				a_p.playedTick = *reinterpret_cast<const std::uint64_t*>(player + 0xE80);
				a_p.playedFlags = *reinterpret_cast<const std::uint8_t*>(player + 0x112E);
				a_p.playerOk = true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				a_p.playerOk = false;
			}
		}
	}
}

namespace SaveProbe
{
	std::string CurrentSaveName()
	{
		char buf[260]{};
		ManagerChars(buf, 0x70, false);
		return buf[0] == '<' ? std::string{} : std::string(buf);
	}

	std::string LoadingSaveName()
	{
		char buf[260]{};
		ManagerChars(buf, 0x58, true);
		return buf[0] == '<' ? std::string{} : std::string(buf);
	}

	void Log(const char* a_when, int a_op, int a_status)
	{
		Probe p;
		Read(p);
		REX::INFO("saveprobe: {} op {} status {} | mgr {} manual# {} auto# {} char {:08X}", a_when, a_op, a_status,
			p.mgrOk ? "ok" : "missing", p.manualNo, p.autoNo, p.charId);
		if (p.mgrOk) {
			REX::INFO("saveprobe:   +160 last '{}' | +118 prev '{}' | +168 '{}'", p.last, p.prev, p.pend168);
			REX::INFO("saveprobe:   +70 '{}' | **+58 '{}' | +940 '{}'", p.mostRecent, p.load58, p.named);
		}
		if (p.playerOk) {
			// live = what the getter would return now (when not paused)
			const auto live = (p.playedFlags & 2) ? p.playedMs : p.playedMs + (p.now - p.playedTick);
			REX::INFO("saveprobe:   played ms {} (tick {}, now {}, flags {:02X}) -> live {} = {:.3f} h", p.playedMs, p.playedTick,
				p.now, p.playedFlags, live, double(live) / 3600000.0);
		}
	}
}
