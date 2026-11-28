// Quest data for the Quests app. CommonLibSF's TESQuest is mostly padding, so this uses the layout found in
// Starfield.exe 1.16.244 (Ghidra; see docs/p0-findings.md):
//   Papyrus Quest.IsObjectiveDisplayed (FUN_1420CB700) -> objective lookup FUN_140D09190 and the quest loader
//   FUN_140D0B8D0 (QOBJ/FNAM/NNAM) and FUN_140D090A0 (adds an objective) show:
//   TESQuest +0x114  uint32 runtime flags, bit 0 = running
//            +0x148  uint32 objective count, +0x14C capacity, +0x150 BGSQuestObjective** (sorted by index)
//   BGSQuestObjective (0x30 bytes): +0x00 display text (BGSLocalizedString = BSFixedString, from NNAM),
//            +0x18 owner quest, +0x20 FNAM flags, +0x24 uint16 index, +0x28 int state
//            state: 0 dormant, 1 displayed (in progress), 2 completed, 3 completed+displayed, 4 failed, 5 failed+displayed
// The quest name: the TESFullName component, found once by scanning a quest for TESFullName's vtable.

#include "pch.h"
#include "lang.h"
#include "quests.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>

namespace
{
	constexpr std::ptrdiff_t kQuestFlags = 0x114;
	constexpr std::ptrdiff_t kObjCount = 0x148;
	constexpr std::ptrdiff_t kObjArray = 0x150;
	constexpr std::ptrdiff_t kObjState = 0x28;
	constexpr std::ptrdiff_t kObjIndex = 0x24;
	constexpr std::uint32_t  kActivities = 0x000475F8;  // QuestTypeActivities

	// objective state -> what the mission menu shows: 0 nothing, 1 in progress, 2 completed, 3 failed
	int ShownState(int a_state)
	{
		switch (a_state) {
		case 1: return 1;
		case 3: return 2;
		case 5: return 3;
		default: return 0;
		}
	}
	// Quest.IsActive / SetActive (Papyrus natives registered in FUN_1420CCAF0): "active" = tracked = bit 11 (0x800)
	// of +0x114. SetActive's native (FUN_1420CDE80, ID 119077) flips that bit, calls FUN_141A42E70 first when
	// activating, then notifies with FUN_140CF2750; its VM and stack-ID arguments are unused.
	constexpr std::uint32_t kTrackedBit = 0x800;
	constexpr REL::ID       kQuestSetActive{ 119077 };
	constexpr std::ptrdiff_t kDnamPriority = 0x118;  // DNAM byte 4 = priority (verified: MQ402 90, misc 30-50)
	// QTYP (loader writes param_1[0x24]): the quest-type keyword; a form ID at load, a KYWD pointer once resolved
	constexpr std::ptrdiff_t kQuestTypeKeyword = 0x120;

	struct QuestType
	{
		std::uint32_t keyword;  // Starfield.esm KYWD
		int           rank;     // mission menu order
		const char*   label;
	};
	constexpr QuestType kQuestTypes[] = {
		{ 0x000475FA, 0, "主线" },      // QuestTypeMainQuest
		{ 0x000475FD, 1, "派系" },      // QuestTypeFactions
		{ 0x00047600, 2, "支线" },      // QuestTypeSideQuest
		{ 0x001E2D30, 3, "任务板" },    // QuestTypeMission
		{ 0x000475F8, 4, "活动" },      // QuestTypeActivities
	};

	const QuestType* TypeOf(const RE::TESForm* a_quest)
	{
		const auto raw = *reinterpret_cast<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(a_quest) + kQuestTypeKeyword);
		std::uint32_t id = 0;
		if (raw > 0xFFFFFFFFull) {
			id = reinterpret_cast<const RE::TESForm*>(raw)->GetFormID();
		} else {
			id = static_cast<std::uint32_t>(raw);
		}
		for (const auto& t : kQuestTypes) {
			if (t.keyword == id) {
				return &t;
			}
		}
		return nullptr;
	}

	template <class T>
	T Read(const void* a_base, std::ptrdiff_t a_off)
	{
		return *reinterpret_cast<const T*>(reinterpret_cast<std::uintptr_t>(a_base) + a_off);
	}

	// The quest name is not inside TESQuest: the loader (FUN_140D0B8D0) puts FULL in a separate form component
	// (key DAT_145FDCE50). FUN_1405E3E30 (Address Library ID 47496) returns a form's full name through it, already
	// without a "<ID=...>" prefix.
	constexpr REL::ID kGetFullName{ 47496 };

	const char* QuestName(const RE::TESForm* a_quest)
	{
		using fn_t = const char* (*)(const RE::TESForm*);
		return reinterpret_cast<fn_t>(kGetFullName.address())(a_quest);
	}

	// The game's own text replacement: FUN_140CA6EA0 (ID 67657) (BSString* text, TESQuest* quest, int instance) fills
	// <Alias=...>, <Global=...> etc. in place, the way the mission menu shows objectives (caller FUN_14054E640). The
	// instance is picked by id from quest +0x60 (u32 count) / +0x68 (pointers; first int = id); we pass the first one.
	// BSString: 12 inline bytes or a heap pointer at +0 (when the u16 capacity at +0xC exceeds 12), u16 length at +0xE
	// (0xFFFF = use strlen); set with FUN_1402D31D0 (ID 36345) (str, text, 0). One string is kept for good, so the
	// engine's buffer is reused instead of being freed by us. Main thread (task queue) only.
	constexpr REL::ID kProcessText{ 67657 };
	constexpr REL::ID kStringSet{ 36345 };

	struct EngineString
	{
		std::uint8_t  bytes[12]{};
		std::uint16_t cap = 1;
		std::uint16_t len = 0;
	};
	static_assert(sizeof(EngineString) == 16);

	std::string Resolve(const char* a_text, const RE::TESForm* a_quest)
	{
		if (a_text && std::strncmp(a_text, "<ID=", 4) == 0) {  // localized-string prefix: the resolver does not know it
			const char* end = std::strchr(a_text, '>');
			a_text = end ? end + 1 : "";
		}
		if (!a_text || !a_quest || !std::strchr(a_text, '<')) {
			return a_text ? a_text : "";
		}
		static EngineString s;
		using set_t = void (*)(EngineString*, const char*, std::uint32_t);
		using proc_t = void (*)(EngineString*, const RE::TESForm*, std::int32_t);
		reinterpret_cast<set_t>(kStringSet.address())(&s, a_text, 0);
		std::int32_t instance = 0;
		const auto   q = reinterpret_cast<std::uintptr_t>(a_quest);
		if (*reinterpret_cast<const std::uint32_t*>(q + 0x60) != 0) {
			const auto* arr = *reinterpret_cast<const std::int32_t* const* const*>(q + 0x68);
			if (arr && arr[0]) {
				instance = *arr[0];
			}
		}
		reinterpret_cast<proc_t>(kProcessText.address())(&s, a_quest, instance);
		const char* out = s.cap > 12 ? *reinterpret_cast<const char* const*>(s.bytes) : reinterpret_cast<const char*>(s.bytes);
		return out ? std::string(out, s.len != 0xFFFF ? s.len : std::strlen(out)) : std::string{};
	}

	std::string Clean(const char* a_text)
	{
		std::string s = a_text ? a_text : "";
		// localized strings can start with an "<ID=xxxxxxxx>" prefix (see RE::BGSLocalizedString): drop it
		if (s.rfind("<ID=", 0) == 0) {
			const auto end = s.find('>');
			s = end == std::string::npos ? std::string{} : s.substr(end + 1);
		}
		// show text-replacement tags like <Alias=Target> (filled in by the game at display time) as "…"
		std::string out;
		bool        inTag = false;
		for (char c : s) {
			if (c == '<') {
				inTag = true;
				out += "…";
				continue;
			}
			if (c == '>' && inTag) {
				inTag = false;
				continue;
			}
			if (!inTag) {
				out += c;
			}
		}
		return out;
	}
}

namespace
{
	// All forms by ID (TESForm::LookupByID, FUN_1405DE3B0, reads it): Address Library ID 883341 holds a pointer to a
	// hash map; +0x10 entry array (0x18 bytes each: u32 form ID at +0, TESForm* at +8), +0x18 capacity,
	// +0x30 BSReadWriteLock. CommonLibSF's TESDataHandler::formArrays looked empty for quests in this version.
	constexpr REL::ID kAllFormsMap{ 883341 };
	constexpr int     kQuestType = 91;  // form type byte (+0x2E) of MQ101, matches CommonLibSF's kQUST

	std::vector<const RE::TESForm*> g_quests;  // every quest form, found once
	bool                            g_scanned = false;

	void ScanQuests()
	{
		g_scanned = true;
		auto* map = *reinterpret_cast<std::uint8_t**>(kAllFormsMap.address());
		if (!map) {
			REX::WARN("quests: form map not ready");
			g_scanned = false;
			return;
		}
		auto* lock = reinterpret_cast<RE::BSReadWriteLock*>(map + 0x30);
		lock->LockRead();
		const auto* entries = *reinterpret_cast<const std::uint8_t* const*>(map + 0x10);
		const auto  capacity = *reinterpret_cast<const std::uint64_t*>(map + 0x18);
		std::uint64_t forms = 0;
		for (std::uint64_t i = 0; entries && i < capacity && i < (1ull << 26); ++i) {
			const auto* e = entries + i * 0x18;
			const auto* form = *reinterpret_cast<const RE::TESForm* const*>(e + 8);
			if (!form || *reinterpret_cast<const std::uint32_t*>(e) != form->GetFormID()) {
				continue;  // empty slot
			}
			++forms;
			if (Read<std::uint8_t>(form, 0x2E) == kQuestType) {
				g_quests.push_back(form);
			}
		}
		lock->UnlockRead();
		REX::INFO("quests: scanned {} forms (map capacity {}), {} quests", forms, capacity, g_quests.size());
	}
}

namespace Quests
{
	std::vector<Ui::QuestEntry> CollectActive(std::size_t a_maxQuests)
	{
		std::vector<Ui::QuestEntry> result;
		if (!g_scanned) {
			ScanQuests();
		}
		struct Keyed
		{
			int                type;  // rank in the mission menu (unknown types last)
			std::uint8_t       priority;
			const RE::TESForm* form;
			Ui::QuestEntry     entry;
		};
		std::vector<Keyed> keyed;
		for (const RE::TESForm* q : g_quests) {
			const auto count = Read<std::uint32_t>(q, kObjCount);
			const auto objs = Read<const void* const*>(q, kObjArray);
			if (!objs || count == 0 || count > 1024) {
				continue;
			}
			Ui::QuestEntry entry;
			for (std::uint32_t k = 0; k < count; ++k) {
				const void* o = objs[k];
				if (!o) {
					continue;
				}
				const int shown = ShownState(Read<int>(o, kObjState));
				if (!shown) {
					continue;
				}
				auto t = Clean(Resolve(reinterpret_cast<const RE::BSFixedString*>(o)->c_str(), q).c_str());
				if (t.empty()) {
					continue;
				}
				if (shown == 1) {
					entry.objectives.push_back(t);
				}
				entry.details.push_back({ std::move(t), shown });
			}
			if (entry.objectives.empty()) {
				continue;
			}
			entry.name = Clean(QuestName(q));
			if (entry.name.empty()) {
				entry.name = q->GetFormEditorID() ? q->GetFormEditorID() : "?";
			}
			entry.formID = q->GetFormID();
			entry.tracked = (Read<std::uint32_t>(q, kQuestFlags) & kTrackedBit) != 0;
			const auto* type = TypeOf(q);
			entry.group = Tr(type ? type->label : "其他");
			const auto prio = Read<std::uint8_t>(q, kDnamPriority);
			if (type && type->keyword == kActivities) {
				// Activities are "pointer" quests whose name is a developer placeholder (e.g. "霓虹城Z01的封装" =
				// "FFNeonZ01 wrapper"); the game's mission menu lists them by objective, so the phone does too.
				for (const auto& o : entry.objectives) {
					Ui::QuestEntry one = entry;
					one.name = o;
					one.objectives.clear();
					keyed.push_back({ type->rank, prio, q, std::move(one) });
				}
				continue;
			}
			keyed.push_back({ type ? type->rank : 99, prio, q, std::move(entry) });
		}
		// like the game's mission menu: main, factions, side, missions, activities, others; then priority
		std::stable_sort(keyed.begin(), keyed.end(), [](const Keyed& a, const Keyed& b) {
			if (a.type != b.type) return a.type < b.type;
			if (a.priority != b.priority) return a.priority > b.priority;
			return a.entry.name < b.entry.name;
		});
		static bool logged = false;
		for (auto& k : keyed) {
			if (!logged) {
				REX::INFO("quests: rank {} priority {} {:08X} '{}' = '{}'", k.type, k.priority, k.form->GetFormID(),
					k.form->GetFormEditorID() ? k.form->GetFormEditorID() : "", k.entry.name);
			}
			if (result.size() < a_maxQuests) {
				result.push_back(std::move(k.entry));
			}
		}
		logged = logged || !keyed.empty();
		return result;
	}

	std::vector<Change> PollChanges(bool a_silent)
	{
		static std::unordered_map<std::uint64_t, int> last;  // (quest form ID << 16 | objective index) -> state
		static bool                                   baseline = false;
		std::vector<Change>                           changes;
		if (!g_scanned) {
			ScanQuests();
		}
		std::size_t seen = 0;
		for (const RE::TESForm* q : g_quests) {
			const auto count = Read<std::uint32_t>(q, kObjCount);
			const auto objs = Read<const void* const*>(q, kObjArray);
			if (!objs || count == 0 || count > 1024) {
				continue;
			}
			for (std::uint32_t k = 0; k < count; ++k) {
				const void* o = objs[k];
				if (!o) {
					continue;
				}
				const int  state = Read<int>(o, kObjState);
				const auto key = (std::uint64_t(q->GetFormID()) << 16) | Read<std::uint16_t>(o, kObjIndex);
				auto [it, added] = last.try_emplace(key, state);
				if (added && state == 0) {
					continue;
				}
				const int before = added ? 0 : it->second;
				it->second = state;
				if (before == state) {
					continue;
				}
				++seen;
				const int   now = ShownState(state), was = ShownState(before);
				const char* what = nullptr;
				if (now == 1 && was != 1) {
					what = Tr("新目标：");
				} else if (now == 2 && was != 2) {
					what = Tr("已完成：");
				} else if (now == 3 && was != 3) {
					what = Tr("已失败：");
				}
				if (!what || !baseline || a_silent) {
					continue;
				}
				auto text = Clean(Resolve(reinterpret_cast<const RE::BSFixedString*>(o)->c_str(), q).c_str());
				if (text.empty()) {
					continue;
				}
				const auto* type = TypeOf(q);
				std::string title = type && type->keyword == kActivities ? std::string(Tr(type->label)) : Clean(QuestName(q));
				if (title.empty()) {
					title = Tr("任务");
				}
				changes.push_back({ std::move(title), what + text });
			}
		}
		// a save load changes many objectives at once: record silently
		if (!baseline || a_silent || changes.size() > 6) {
			if (seen) {
				REX::INFO("quests: {} objective changes recorded silently (baseline {}, silent {})", seen, baseline, a_silent);
			}
			baseline = true;
			changes.clear();
		}
		return changes;
	}

	bool SetTracked(std::uint32_t a_formID, bool a_tracked)
	{
		auto* quest = RE::TESForm::LookupByID(a_formID);
		if (!quest || Read<std::uint8_t>(quest, 0x2E) != kQuestType) {
			REX::WARN("quests: {:08X} is not a quest", a_formID);
			return false;
		}
		using setActive_t = void (*)(void* a_vm, std::uint32_t a_stackID, RE::TESForm* a_quest, bool a_active);
		reinterpret_cast<setActive_t>(kQuestSetActive.address())(nullptr, 0, quest, a_tracked);
		const bool now = (Read<std::uint32_t>(quest, kQuestFlags) & kTrackedBit) != 0;
		REX::INFO("quests: {} {:08X} '{}' -> tracked {}", a_tracked ? "track" : "untrack", a_formID,
			quest->GetFormEditorID() ? quest->GetFormEditorID() : "", now);
		return now == a_tracked;
	}
}
