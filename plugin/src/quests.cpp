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
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <fstream>
#include <atomic>
#include <map>
#include <mutex>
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
	// mission board menu (FUN_1415EDBE0 / FUN_1415F1900) passes the quest's current instance, the int at quest +0x70;
	// the first entry of the instance list at +0x60 / +0x68 is often not it (the tags then stay unresolved).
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
		const auto   q = reinterpret_cast<std::uintptr_t>(a_quest);
		const auto   instance = *reinterpret_cast<const std::int32_t*>(q + 0x70);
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

	// The quest name as the game shows it: mission board quests carry tags in FULL ("Kill the <Alias=PrimaryRef> on
	// <Alias=TargetPlanetLocation>"), filled in the same way as objectives. Main thread only (see Resolve).
	std::string DisplayName(const RE::TESForm* a_quest)
	{
		// the game's text replacement needs a running quest's aliases; stopped ones show their raw name
		const bool running = (Read<std::uint32_t>(a_quest, kQuestFlags) & 1) != 0;
		return running ? Clean(Resolve(QuestName(a_quest), a_quest).c_str()) : Clean(QuestName(a_quest));
	}

	// Activities whose name is a developer placeholder ("Misc Pointer", "Wrapper for NeonZ01", "[BE - Mayday]",
	// "Dubai Landmark Quest", "Handles various systems for Crew"): the phone lists their objectives one by one, as
	// the mission menu does. Real activities ("Wanted... Dead not Alive", "Survey Says", "Board and Lodging") keep
	// their name. Decided by editor ID so it works in every language and for other plugins; checked against all 186
	// activities in Starfield.esm.
	bool IsPointerActivity(const RE::TESForm* a_quest, const std::string& a_name)
	{
		// Starfield.esm placeholders the editor-ID rule misses
		constexpr std::uint32_t kPointers[] = {
			0x000F437A,  // City_CY_RedTape02_Blackmail "Misc Pointer"
			0x00224B21,  // SE_SurveySatellite "Surveys:"
		};
		const auto id = a_quest->GetFormID();
		if (std::find(std::begin(kPointers), std::end(kPointers), id) != std::end(kPointers)) {
			return true;
		}
		std::string edid = a_quest->GetFormEditorID() ? a_quest->GetFormEditorID() : "";
		std::transform(edid.begin(), edid.end(), edid.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		for (const char* part : { "misc", "pointer", "wrapper", "handler", "landmark", "companion", "dialogue", "convo",
				 "tutorial", "trait" }) {
			if (edid.find(part) != std::string::npos) {
				return true;
			}
		}
		if (edid.rfind("sq_", 0) == 0) {
			return true;
		}
		// no name, a bracketed dev label ("[BE - Survey Says]"), or the editor ID itself ("RL083")
		std::string name = a_name;
		std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
		return name.empty() || name.front() == '[' || name == edid;
	}
}

namespace
{
	// All forms by ID (TESForm::LookupByID, FUN_1405DE3B0, reads it): Address Library ID 883341 holds a pointer to a
	// hash map; +0x10 entry array (0x18 bytes each: u32 form ID at +0, TESForm* at +8, u32 next index at +0x10),
	// +0x18 capacity, +0x30 BSReadWriteLock. CommonLibSF's TESDataHandler::formArrays looked empty for quests in this
	// version. A slot is empty when its next index is -1 (FUN_1405ACAD0, the find); an empty slot can still hold the
	// pointer of a removed form, so never read the form before that check (Nexus CTD 2026-12-03 in 1.4.2:
	// form->GetFormID() on a freed form while a save loaded).
	constexpr REL::ID kAllFormsMap{ 883341 };
	constexpr int     kQuestType = 91;  // form type byte (+0x2E) of MQ101, matches CommonLibSF's kQUST

	// Every quest's form ID, found once. IDs, not pointers: a form can be freed later (the scan may run while a save
	// loads), and a cached pointer to a freed quest crashed PollChanges (2026-12-03, trainwreck: quests.cpp:303).
	std::vector<std::uint32_t> g_questIDs;
	std::mutex                 g_questLock;
	std::atomic<bool>          g_scanned = false;

	// the quest forms alive right now, looked up by ID on every call
	std::vector<const RE::TESForm*> QuestForms()
	{
		std::vector<std::uint32_t> ids;
		{
			std::lock_guard lock(g_questLock);
			ids = g_questIDs;
		}
		std::vector<const RE::TESForm*> out;
		out.reserve(ids.size());
		for (const auto id : ids) {
			const auto* q = RE::TESForm::LookupByID(id);
			if (q && q->GetFormID() == id && Read<std::uint8_t>(q, 0x2E) == kQuestType) {
				out.push_back(q);
			}
		}
		return out;
	}

	void ScanQuests()
	{
		std::lock_guard scanLock(g_questLock);
		if (g_scanned) {
			return;  // another thread scanned meanwhile
		}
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
			if (*reinterpret_cast<const std::int32_t*>(e + 0x10) == -1) {
				continue;  // empty slot
			}
			const auto* form = *reinterpret_cast<const RE::TESForm* const*>(e + 8);
			if (!form || *reinterpret_cast<const std::uint32_t*>(e) != form->GetFormID()) {
				continue;
			}
			++forms;
			// skip created forms (load order index FF): they come and go with saves
			if (Read<std::uint8_t>(form, 0x2E) == kQuestType && (form->GetFormID() >> 24) != 0xFF) {
				g_questIDs.push_back(form->GetFormID());
			}
		}
		lock->UnlockRead();
		REX::INFO("quests: scanned {} forms (map capacity {}), {} quests", forms, capacity, g_questIDs.size());
	}
}

namespace Quests
{
	void Reset()
	{
		std::lock_guard lock(g_questLock);
		g_questIDs.clear();
		g_scanned = false;
	}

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
		for (const RE::TESForm* q : QuestForms()) {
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
			entry.name = DisplayName(q);
			if (entry.name.empty()) {
				entry.name = q->GetFormEditorID() ? q->GetFormEditorID() : "?";
			}
			entry.formID = q->GetFormID();
			entry.tracked = (Read<std::uint32_t>(q, kQuestFlags) & kTrackedBit) != 0;
			const auto* type = TypeOf(q);
			entry.group = Tr(type ? type->label : "其他");
			const auto prio = Read<std::uint8_t>(q, kDnamPriority);
			if (type && type->keyword == kActivities && IsPointerActivity(q, Clean(QuestName(q)))) {
				// Pointer activities have a developer placeholder as name (e.g. "霓虹城Z01的封装" =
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
		for (const RE::TESForm* q : QuestForms()) {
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
				std::string title = type && type->keyword == kActivities && IsPointerActivity(q, Clean(QuestName(q))) ? std::string(Tr(type->label)) : DisplayName(q);
				if (title.empty()) {
					title = Tr("任务");
				}
				changes.push_back({ std::move(title), what + text, now, DisplayName(q), text });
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

	namespace
	{
		struct Tally
		{
			std::vector<std::string> done, open, failed;  // displayed objective texts, quest order
		};

		Tally TallyOf(const RE::TESForm* a_quest)
		{
			Tally      t;
			const auto count = Read<std::uint32_t>(a_quest, kObjCount);
			const auto objs = Read<const void* const*>(a_quest, kObjArray);
			if (!objs || count == 0 || count > 1024) {
				return t;
			}
			for (std::uint32_t k = 0; k < count; ++k) {
				const void* o = objs[k];
				if (!o) continue;
				const int shown = ShownState(Read<int>(o, kObjState));
				if (!shown) continue;
				auto text = Clean(Resolve(reinterpret_cast<const RE::BSFixedString*>(o)->c_str(), a_quest).c_str());
				if (text.empty()) continue;
				(shown == 1 ? t.open : shown == 2 ? t.done : t.failed).push_back(std::move(text));
			}
			return t;
		}

		std::string Hex(std::uint32_t a_id)
		{
			char buf[16];
			std::snprintf(buf, sizeof(buf), "%08X", a_id);
			return buf;
		}
	}

	namespace
	{
		// ---- mission boards ----
		// Mission quests (QTYP 001E2D30) carry keywords (KWDA): the board's faction (MissionBoardFaction_*) and the
		// mission type (MissionBoardType*). Boards without a faction keyword show the rest (city and generic boards).
		// Form.HasKeyword = ID 117988 (vm, stack, form, keyword); the VM is only used for a None keyword.
		constexpr REL::ID kHasKeyword{ 117988 };

		bool HasKeyword(const RE::TESForm* a_form, std::uint32_t a_keyword)
		{
			auto* kw = RE::TESForm::LookupByID(a_keyword);
			if (!a_form || !kw) return false;
			using fn_t = bool (*)(void*, std::uint32_t, const void*, const void*);
			return reinterpret_cast<fn_t>(kHasKeyword.address())(nullptr, 0, a_form, kw);
		}

		struct Board
		{
			const char*   id;
			std::uint32_t keyword;   // 0: missions without a faction keyword
			std::uint32_t faction;   // FACT whose name titles the board (0: none, use the fallback)
			const char*   fallback;  // board name when the faction has no name
			std::uint32_t location;  // where the faction's terminal stands (missions are made for it); 0: the player's
			std::uint32_t mustBeIn;  // the story manager starts the board's missions only while the player is here (0: anywhere)
		};
		// terminal locations as MissionBoardActivatorScript.ResetMissions picks them: the first settlement
		// (LocTypeSettlement 00022611) above the location of the cell holding the faction's MissionBoardConsole_*
		// reference, else that location itself (the consoles set no OverrideLocation).
		// mustBeIn: the story manager branches (children of MissionBranch 00015302) check the player's location
		// (condition forms MB_PlayerIn*, GetInCurrentLocation): MissionBranch_UC MB_PlayerInTheVigilance,
		// MissionBranch_FCR MB_PlayerInAkilaCity, MissionBranch_RIR MB_PlayerInNeon (and RI board access), the Crimson
		// Fleet nodes MB_PlayerInTheKey (StationTheKeyParentLocation). Constellation's survey node has no such check.
		constexpr Board kBoards[] = {
			{ "uc", 0x003303A3, 0, "联合殖民地", 0x002BF36E, 0x002BF36E },               // MissionBoardFaction_UC, LC082VigilanceLocation
			{ "fc", 0x0014E960, 0x0026FB6D, "自由星系联盟", 0x00010DFB, 0x00010DFB },   // _FC / FreestarFaction, CityAkilaCityLocation
			{ "ri", 0x0013F73A, 0x002C9BF9, "龙神集团", 0x0017CFC9, 0x00015FFE },         // _RI, CityNeonRyujinTowerLocation; in CityNeonLocation
			{ "cf", 0x001B39B8, 0, "深红舰队", 0x0001535A, 0x00015359 },                 // _CF, StationTheKeyInteriorLocation; in its parent
			{ "con", 0x0013757A, 0x000191DC, "群星组织", 0x0001295A, 0 },                   // _Constellation, CityNewAtlantisLocation
			{ "all", 0, 0, "通用", 0, 0 },
		};

		struct MType
		{
			std::uint32_t keyword;
			const char*   label;
		};
		constexpr MType kTypes[] = {
			{ 0x001E2671, "赏金" }, { 0x001E2670, "货运" }, { 0x001E266D, "载客" }, { 0x001E266E, "勘探" }, { 0x001E266C, "勘探" },
			{ 0x001E266F, "补给" }, { 0x001B1DD2, "走私" }, { 0x001A6C4B, "劫掠" }, { 0x00196523, "盗窃" }, { 0x0014C1B3, "救援" },
			{ 0x003514C4, "狩猎" }, { 0x003514C2, "本地" },
		};

		// quest -> board id from web\missions.tsv (tools/make_mission_table.py: the quests' KWDA in Starfield.esm)
		const std::map<std::uint32_t, std::string>& BoardTable()
		{
			static std::map<std::uint32_t, std::string> table;
			static bool                                 loaded = false;
			if (!loaded) {
				loaded = true;
				std::ifstream in("Data\\SFSE\\Plugins\\PhoneTest\\web\\missions.tsv", std::ios::binary);
				for (std::string line; std::getline(in, line);) {
					if (line.empty() || line[0] == '#') continue;
					const auto tab = line.find('\t');
					if (tab == std::string::npos) continue;
					auto board = line.substr(tab + 1, line.find('\t', tab + 1) - tab - 1);
					if (!board.empty() && board.back() == '\r') board.pop_back();
					table[std::uint32_t(std::strtoul(line.c_str(), nullptr, 16))] = std::move(board);
				}
				REX::INFO("missions: board table with {} faction missions", table.size());
			}
			return table;
		}

		const Board* BoardOf(const RE::TESForm* a_quest)
		{
			const auto& table = BoardTable();
			if (const auto it = table.find(a_quest->GetFormID()); it != table.end()) {
				for (const auto& b : kBoards) {
					if (it->second == b.id) return &b;
				}
			}
			for (const auto& b : kBoards) {  // missions of plugins not in the table
				if (b.keyword && HasKeyword(a_quest, b.keyword)) return &b;
			}
			return &kBoards[std::size(kBoards) - 1];
		}

		const char* TypeLabel(const RE::TESForm* a_quest)
		{
			for (const auto& t : kTypes) {
				if (HasKeyword(a_quest, t.keyword)) return t.label;
			}
			return "任务";
		}

		std::string BoardName(const Board& a_b)
		{
			std::string name;
			if (auto* f = a_b.faction ? RE::TESForm::LookupByID(a_b.faction) : nullptr) name = Clean(QuestName(f));  // any form
			if (name.empty()) name = Tr(a_b.fallback);
			return name + Tr(" 任务板");
		}

		// the mission's target from its location aliases, resolved by the game ("" if not filled in)
		std::string Alias(const RE::TESForm* a_quest, const char* a_alias)
		{
			if (!(Read<std::uint32_t>(a_quest, kQuestFlags) & 1)) return {};  // aliases are only filled while running
			const std::string tag = std::string("<Alias=") + a_alias + ">";
			auto              s = Resolve(tag.c_str(), a_quest);
			if (s.empty() || s.find('<') != std::string::npos || s == tag) return {};
			return Clean(s.c_str());
		}

		std::string Where(const RE::TESForm* a_quest)
		{
			const auto loc = Alias(a_quest, "TargetLocation"), planet = Alias(a_quest, "TargetPlanetLocation"),
					   sys = Alias(a_quest, "TargetSystemLocation");
			std::string out = loc;
			if (!planet.empty() && planet != loc) out += (out.empty() ? "" : Tr("，")) + planet;
			if (!sys.empty() && sys != planet) out += (out.empty() ? "" : Tr("，")) + sys;
			return out;
		}

		bool IsMission(const RE::TESForm* a_quest)
		{
			const auto* type = TypeOf(a_quest);
			return type && type->keyword == 0x001E2D30;  // QuestTypeMission
		}

		// The board's description of a mission: quest +0x168 points to the mission data, a BGSLocalizedString at +0x10
		// (read with FUN_14064A770, ID 48608, like FUN_1415EDBE0 does); filled in with the quest's aliases.
		std::string MissionText(const RE::TESForm* a_quest)
		{
			const auto* data = Read<const std::uint8_t*>(a_quest, 0x168);
			if (!data) return {};
			using get_t = const char* (*)(const void*);
			static const REL::Relocation<get_t> get{ REL::ID(48608) };
			const char* raw = get(data + 0x10);
			if (!raw || !*raw) return {};
			const bool running = (Read<std::uint32_t>(a_quest, kQuestFlags) & 1) != 0;
			return running ? Clean(Resolve(raw, a_quest).c_str()) : Clean(raw);
		}

		std::string MissionName(const RE::TESForm* a_quest)
		{
			// the game's text replacement needs a running quest's aliases; stopped ones show their raw name
			const bool running = (Read<std::uint32_t>(a_quest, kQuestFlags) & 1) != 0;
			return running ? Clean(Resolve(QuestName(a_quest), a_quest).c_str()) : Clean(QuestName(a_quest));
		}
	}

	// What a mission terminal does when it loads (MissionBoardActivatorScript.ResetMissions -> MissionParentScript.
	// ResetMissions on MB_Parent 00015300): every mission type's story manager keyword gets SendStoryEvent(akLoc =
	// the terminal's location), and the story manager starts the missions that fit. The console route (cqf) passed
	// the location as text, which the call did not turn into a Location: nothing started. So the keywords (MB_Parent's
	// MissionTypes property, read from Starfield.esm) are sent here directly through the native Keyword.SendStoryEvent
	// (FUN_141FE5D80, ID 117066: (vm, stack, keyword, location, ref1, ref2, int, int); the VM is only used for an
	// error when the story manager is not up, flag byte +0x100 of the object at ID 938103).
	constexpr std::uint32_t kMissionStoryKeywords[] = {
		0x00015301, 0x0005BD85, 0x0005BD86, 0x0007031C, 0x0021FD35, 0x0021C77A, 0x001B1DD3, 0x001A6C4D, 0x0019B986, 0x0017E660,
		0x0014D4A6, 0x0014D4A5, 0x0014D4A4, 0x0014D49B, 0x0013F734, 0x0013F733, 0x0013F732, 0x0013732A, 0x003514C3,
	};

	namespace
	{
		using SendStoryEvent_t = void (*)(void*, std::uint32_t, const void*, const void*, const void*, const void*, std::int32_t, std::int32_t);

		bool SendStoryEvent(SendStoryEvent_t a_fn, const void* a_keyword, const void* a_location)
		{
			__try {
				a_fn(nullptr, 0, a_keyword, a_location, nullptr, nullptr, 0, 0);
				return true;
			} __except (1) {
				return false;
			}
		}
	}

	namespace
	{
		// a location and its parents (BGSLocation parent at +0xC0)
		template <class F>
		const RE::TESForm* UpLocations(const RE::TESForm* a_loc, F&& a_test)
		{
			for (int depth = 0; a_loc && depth < 16; ++depth) {
				if (a_test(a_loc)) return a_loc;
				a_loc = Read<const RE::TESForm*>(a_loc, 0xC0);
			}
			return nullptr;
		}
	}

	Refresh RefreshBoard(const std::string& a_board, std::uint32_t a_playerLocation)
	{
		Refresh      r;
		const Board* board = nullptr;
		for (const auto& b : kBoards) {
			if (a_board == b.id) board = &b;
		}
		const auto* here = a_playerLocation ? RE::TESForm::LookupByID(a_playerLocation) : nullptr;
		if (!board) {
			r.error = Tr("没有这个任务板。");
			return r;
		}
		if (board->mustBeIn &&
			!UpLocations(here, [&](const RE::TESForm* a_l) { return a_l->GetFormID() == board->mustBeIn; })) {
			auto place = Clean(QuestName(RE::TESForm::LookupByID(board->mustBeIn)));  // any form's full name
			if (place.empty()) place = Tr("那里");
			r.error = BoardName(*board) + Tr("的任务只在你身处") + place + Tr("时生成（游戏规则），远程刷新不了。到了那里再刷新，或直接用当地的终端。");
			REX::INFO("missions: refresh '{}': the player is not in {:08X}", a_board, board->mustBeIn);
			return r;
		}
		const RE::TESForm* location = nullptr;
		if (board->location) {
			location = RE::TESForm::LookupByID(board->location);
		} else {
			// the general board: missions come from places with LocTypeMissionSource (002DF8AD; MissionBranchLocal
			// checks the event's location for it): the nearest one at or above the player's location
			location = UpLocations(here, [](const RE::TESForm* a_l) { return HasKeyword(a_l, 0x002DF8AD); });
			if (!location) {
				r.error = Tr("这里附近没有发布任务的地方。去一座城市或定居点再刷新。");
				REX::INFO("missions: refresh '{}': no mission source above {:08X}", a_board, a_playerLocation);
				return r;
			}
		}
		const auto loc = location ? location->GetFormID() : 0u;
		if (!location) {
			r.error = Tr("无法连接终端：不知道你现在的位置。");
			REX::WARN("missions: refresh '{}': no location", a_board);
			return r;
		}
		const auto* sm = *reinterpret_cast<const std::uint8_t* const*>(REL::ID(938103).address());
		if (!sm || !sm[0x100]) {
			r.error = Tr("终端暂时无法连接，稍后再试。");
			REX::WARN("missions: refresh '{}': the story manager is not ready", a_board);
			return r;
		}
		LogBoards("before refresh");
		const auto fn = reinterpret_cast<SendStoryEvent_t>(REL::ID(117066).address());
		for (const auto id : kMissionStoryKeywords) {
			if (auto* kw = RE::TESForm::LookupByID(id); kw && SendStoryEvent(fn, kw, location)) ++r.sent;
		}
		REX::INFO("missions: refresh '{}': {} story events sent for location {:08X}", a_board, r.sent, loc);
		if (!r.sent) r.error = Tr("终端暂时无法连接，稍后再试。");
		return r;
	}

	void LogBoards(const char* a_when)
	{
		if (!g_scanned) ScanQuests();
		std::map<const Board*, std::pair<int, int>> counts;  // accepted, open
		for (const RE::TESForm* q : QuestForms()) {
			if (!IsMission(q) || !(Read<std::uint32_t>(q, kQuestFlags) & 1)) continue;
			const auto t = TallyOf(q);
			auto&      c = counts[BoardOf(q)];
			(t.open.empty() ? c.second : c.first)++;
		}
		std::string line;
		for (const auto& b : kBoards) line += std::string(" ") + b.id + " " + std::to_string(counts[&b].first) + "/" + std::to_string(counts[&b].second);
		REX::INFO("missions: {} (running missions accepted/open per board):{}", a_when, line);
	}

	std::string Name(std::uint32_t a_formID)
	{
		auto* q = RE::TESForm::LookupByID(a_formID);
		return q && Read<std::uint8_t>(q, 0x2E) == kQuestType ? (IsMission(q) ? MissionName(q) : Clean(QuestName(q))) : std::string{};
	}

	bool HasShownObjective(std::uint32_t a_formID)
	{
		auto* q = RE::TESForm::LookupByID(a_formID);
		return q && Read<std::uint8_t>(q, 0x2E) == kQuestType && !TallyOf(q).open.empty();
	}

	bool ObjectiveOpen(std::uint32_t a_formID, std::uint16_t a_index)
	{
		auto* q = RE::TESForm::LookupByID(a_formID);
		if (!q || Read<std::uint8_t>(q, 0x2E) != kQuestType) return false;
		const auto count = Read<std::uint32_t>(q, kObjCount);
		const auto objs = Read<const void* const*>(q, kObjArray);
		if (!objs || count > 1024) return false;
		for (std::uint32_t k = 0; k < count; ++k) {
			if (objs[k] && Read<std::uint16_t>(objs[k], 0x24) == a_index) return ShownState(Read<int>(objs[k], kObjState)) == 1;
		}
		return false;
	}

	std::vector<Web::Block> Boards()
	{
		if (!g_scanned) {
			ScanQuests();
		}
		std::map<const Board*, std::pair<int, int>> counts;  // accepted, open
		for (const RE::TESForm* q : QuestForms()) {
			if (!IsMission(q)) continue;
			const auto t = TallyOf(q);
			const bool open = t.open.empty() && t.done.empty() && t.failed.empty() && (Read<std::uint32_t>(q, kQuestFlags) & 1);
			if (t.open.empty() && !open) continue;
			const auto name = MissionName(q);
			if (name.empty() || name.find("…") != std::string::npos) continue;
			auto& c = counts[BoardOf(q)];
			(t.open.empty() ? c.second : c.first)++;
		}
		// diagnostics, once a session: do the faction missions run at all, and does the keyword check see them
		static bool logged = false;
		if (!logged) {
			logged = true;
			int running = 0, shown = 0, kwSeen = 0;
			for (const auto& [id, board] : BoardTable()) {
				auto* q = RE::TESForm::LookupByID(id);
				if (!q) continue;
				running += (Read<std::uint32_t>(q, kQuestFlags) & 1) ? 1 : 0;
				shown += TallyOf(q).open.empty() ? 0 : 1;
				for (const auto& b : kBoards) {
					if (b.id == board && b.keyword && HasKeyword(q, b.keyword)) ++kwSeen;
				}
			}
			REX::INFO("missions: faction missions: {} running, {} accepted; keyword check sees {} of {}", running, shown, kwSeen,
				BoardTable().size());
			for (const auto& b : kBoards) {
				const auto c = counts[&b];
				REX::INFO("missions:   board {}: {} accepted, {} open", b.id, c.first, c.second);
			}
		}
		std::vector<Web::Block> out;
		out.push_back(Web::Heading(Tr("任务板")));
		int shown = 0;
		for (const auto& b : kBoards) {
			const auto c = counts[&b];
			if (!c.first && !c.second) continue;  // boards without missions are hidden
			char sub[96];
			std::snprintf(sub, sizeof(sub), Tr("已接 %d · 可接 %d"), c.first, c.second);
			out.push_back(Web::Link(BoardName(b), std::string("@missions:") + b.id, sub));
			++shown;
		}
		if (!shown) out.push_back(Web::Paragraph(Tr("现在没有任务。连接一个阵营的终端来生成任务。")));
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("连接阵营终端"), "@terminals", Tr("在手机上打开各阵营的任务终端，生成新任务")));
		return out;
	}

	// "@refresh:<board>:<n>": n changes with every page build, so the browser runs each refresh instead of showing the
	// result of the last one
	std::string RefreshLink(const char* a_board)
	{
		static unsigned n = 0;
		return std::string("@refresh:") + a_board + ":" + std::to_string(++n);
	}

	std::vector<Web::Block> Terminals()
	{
		std::vector<Web::Block> out;
		for (const auto& b : kBoards) {
			out.push_back(Web::Link(BoardName(b), RefreshLink(b.id), Tr("连接终端，刷新任务")));
		}
		return out;
	}

	std::vector<Web::Block> Missions(const std::string& a_board)
	{
		if (!g_scanned) {
			ScanQuests();
		}
		const Board* board = nullptr;
		for (const auto& b : kBoards) {
			if (a_board == b.id) board = &b;
		}
		struct Row
		{
			std::string   name, sub;
			std::uint32_t id;
		};
		std::vector<Row> taken, open;
		for (const RE::TESForm* q : QuestForms()) {
			if (!IsMission(q) || (board && BoardOf(q) != board)) continue;
			const auto t = TallyOf(q);
			auto       name = MissionName(q);
			if (name.empty() || name.find("…") != std::string::npos) continue;
			std::string sub = Tr(TypeLabel(q));
			if (const auto where = Where(q); !where.empty()) sub += " · " + where;
			if (!t.open.empty()) {
				taken.push_back({ std::move(name), sub, q->GetFormID() });
			} else if (t.done.empty() && t.failed.empty() && (Read<std::uint32_t>(q, kQuestFlags) & 1)) {
				open.push_back({ std::move(name), sub, q->GetFormID() });  // running, nothing shown yet
			}
		}
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("missions: board '{}': {} accepted, {} open", a_board, taken.size(), open.size());
		}
		std::vector<Web::Block> out;
		if (board) out.push_back(Web::Note(BoardName(*board)));
		out.push_back(Web::Heading(Tr("已接任务") + std::string(" (") + std::to_string(taken.size()) + ")"));
		for (auto& r : taken) out.push_back(Web::Link(std::move(r.name), "@mission:" + Hex(r.id), std::move(r.sub)));
		if (taken.empty()) out.push_back(Web::Paragraph(Tr("没有已接的任务。")));
		out.push_back(Web::Heading(Tr("可接任务") + std::string(" (") + std::to_string(open.size()) + ")"));
		for (auto& r : open) out.push_back(Web::Link(std::move(r.name), "@mission:" + Hex(r.id), std::move(r.sub)));
		if (open.empty()) out.push_back(Web::Paragraph(Tr("这个任务板现在没有可接的任务。")));
		if (board) {
			out.push_back(Web::Rule());
			out.push_back(Web::Link(Tr("连接终端，刷新任务"), RefreshLink(board->id), Tr("和在终端前打开任务板一样，会重新生成可接任务")));
		}
		return out;
	}

	std::vector<Web::Block> Mission(std::uint32_t a_formID)
	{
		std::vector<Web::Block> out;
		auto*                   q = RE::TESForm::LookupByID(a_formID);
		if (!q || Read<std::uint8_t>(q, 0x2E) != kQuestType) {
			out.push_back(Web::Paragraph(Tr("这个任务已经下架。")));
			return out;
		}
		const auto t = TallyOf(q);
		const bool tracked = (Read<std::uint32_t>(q, kQuestFlags) & kTrackedBit) != 0;
		out.push_back(Web::Pair(Tr("状态"), !t.open.empty() ? (tracked ? Tr("进行中 · 追踪中") : Tr("进行中")) :
		                                     !t.done.empty() ? Tr("已完成") : Tr("可接")));
		out.push_back(Web::Pair(Tr("类型"), Tr(TypeLabel(q))));
		out.push_back(Web::Pair(Tr("任务板"), BoardName(*BoardOf(q))));
		if (IsMission(q)) {
			if (auto text = MissionText(q); !text.empty() && text.find("…") == std::string::npos) {
				out.push_back(Web::Heading(Tr("任务简介")));
				out.push_back(Web::Paragraph(std::move(text)));
			}
		}
		const auto loc = Alias(q, "TargetLocation"), planet = Alias(q, "TargetPlanetLocation"), sys = Alias(q, "TargetSystemLocation");
		if (!loc.empty()) out.push_back(Web::Pair(Tr("地点"), loc));
		if (!planet.empty() && planet != loc) out.push_back(Web::Pair(Tr("星球"), planet));
		if (!sys.empty()) out.push_back(Web::Pair(Tr("星系"), sys));
		if (!t.open.empty()) {
			out.push_back(Web::Heading(Tr("目标")));
			for (const auto& o : t.open) out.push_back(Web::Paragraph("· " + o));
		}
		if (!t.done.empty()) {
			out.push_back(Web::Heading(Tr("已完成")));
			for (const auto& d : t.done) out.push_back(Web::Paragraph("· " + d));
		}
		if (t.open.empty() && t.done.empty()) {
			out.push_back(Web::Paragraph(Tr("接取后，目标会显示在这里，并自动追踪。")));
			out.push_back(Web::Link(Tr("远程接取"), "@accept:" + Hex(a_formID), Tr("收起手机后，游戏会弹出确认框")));
		}
		return out;
	}

	// The mission board menu accepts a mission in FUN_1415F0160 (ID 91763), called with {menu, quest form ID}: unless
	// the menu's byte +0x428 is set it looks the form up, checks it is a quest (type 0x5B) and sends
	// TESMissionAcceptedEvent{form ID} through its event source (FUN_140B9A650); Papyrus turns that into the quest's
	// OnMissionAccepted, and MissionQuestScript shows MissionBoardAcceptMessage and sets AcceptStage. The menu itself
	// is only read for that byte, so a zeroed buffer stands in for it.
	bool AcceptMission(std::uint32_t a_formID)
	{
		constexpr REL::ID kSendMissionAccepted{ 91763 };
		auto*             q = RE::TESForm::LookupByID(a_formID);
		if (!q || Read<std::uint8_t>(q, 0x2E) != kQuestType) {
			REX::WARN("missions: {:08X} is not a quest", a_formID);
			return false;
		}
		alignas(16) static std::uint8_t menu[0x440];
		std::memset(menu, 0, sizeof(menu));
		struct Args
		{
			void*         menu;
			std::uint64_t formID;
		} args{ menu, a_formID };
		using fn_t = void (*)(Args*);
		reinterpret_cast<fn_t>(kSendMissionAccepted.address())(&args);
		REX::INFO("missions: accept event sent for {:08X} '{}' (sent flag {})", a_formID, Clean(QuestName(q)), menu[0x428]);
		return menu[0x428] != 0;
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
