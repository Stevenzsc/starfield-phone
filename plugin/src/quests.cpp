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
#include <cstdio>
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

	std::vector<Web::Block> News()
	{
		if (!g_scanned) {
			ScanQuests();
		}
		struct Headline
		{
			int                rank;
			std::uint8_t       priority;
			bool               ongoing;
			std::size_t        steps;
			std::string        name;
			std::uint32_t      id;
		};
		std::vector<Headline> stories;
		for (const RE::TESForm* q : g_quests) {
			const auto* type = TypeOf(q);
			if (!type || type->rank > 2) continue;  // main, factions, side; missions and activities are not news
			const auto t = TallyOf(q);
			if (t.done.empty() && t.open.empty() && t.failed.empty()) continue;
			auto name = Clean(QuestName(q));
			if (name.empty()) continue;
			stories.push_back({ type->rank, Read<std::uint8_t>(q, kDnamPriority), !t.open.empty(), t.done.size() + t.failed.size(),
				std::move(name), q->GetFormID() });
		}
		std::stable_sort(stories.begin(), stories.end(), [](const Headline& a, const Headline& b) {
			if (a.ongoing != b.ongoing) return a.ongoing;
			if (a.rank != b.rank) return a.rank < b.rank;
			if (a.priority != b.priority) return a.priority > b.priority;
			return a.steps > b.steps;
		});
		std::vector<Web::Block> out;
		if (stories.empty()) {
			out.push_back(Web::Heading(Tr("头条")));
			out.push_back(Web::Paragraph(Tr("今天星系很平静。去冒险吧，你的故事会出现在这里。")));
			return out;
		}
		int shownOngoing = -1;  // section heading written for: -1 none, 1 ongoing, 0 concluded
		int n = 0;
		for (const auto& s : stories) {
			if (++n > 30) break;
			if (int(s.ongoing) != shownOngoing) {
				shownOngoing = int(s.ongoing);
				out.push_back(Web::Heading(s.ongoing ? Tr("正在发生") : Tr("近期报道")));
			}
			std::string head;
			switch (s.rank) {
			case 0: head = s.ongoing ? Tr("独家追踪：") + s.name : s.name + Tr("：事件告一段落"); break;
			case 1: head = s.ongoing ? Tr("派系动态：") + s.name : s.name + Tr("：尘埃落定"); break;
			default: head = Tr("社区：") + s.name; break;
			}
			std::string sub = Tr(kQuestTypes[std::clamp(s.rank, 0, 2)].label);
			sub += " · ";
			sub += s.ongoing ? Tr("进行中") : Tr("已结束");
			if (s.steps) {
				sub += " · " + std::to_string(s.steps) + Tr(" 条进展");
			}
			out.push_back(Web::Link(std::move(head), "@story:" + Hex(s.id), std::move(sub)));
		}
		return out;
	}

	std::vector<Web::Block> Story(std::uint32_t a_formID)
	{
		std::vector<Web::Block> out;
		auto*                   q = RE::TESForm::LookupByID(a_formID);
		if (!q || Read<std::uint8_t>(q, 0x2E) != kQuestType) {
			out.push_back(Web::Paragraph(Tr("这篇报道已被删除。")));
			return out;
		}
		const auto  t = TallyOf(q);
		const auto  name = Clean(QuestName(q));
		const auto* type = TypeOf(q);
		(void)name;  // the page title is the headline
		out.push_back(Web::Note(std::string(Tr("星联快讯 · ")) + Tr(type ? type->label : "其他") + " · {date}"));
		if (!t.open.empty()) {
			out.push_back(Web::Paragraph(Tr("本台记者持续关注此事。据知情人士透露，当事人 {name} 仍在行动中。")));
		} else if (!t.failed.empty() && t.done.empty()) {
			out.push_back(Web::Paragraph(Tr("事件以出人意料的方式收场。")));
		} else {
			out.push_back(Web::Paragraph(Tr("事件已经结束。以下是本台整理的经过。")));
		}
		if (!t.done.empty() || !t.failed.empty()) {
			out.push_back(Web::Heading(Tr("事件经过")));
			for (const auto& d : t.done) out.push_back(Web::Paragraph("· " + d));
			for (const auto& f : t.failed) out.push_back(Web::Paragraph("· " + f + Tr("（未能达成）")));
		}
		if (!t.open.empty()) {
			out.push_back(Web::Heading(Tr("最新进展")));
			for (const auto& o : t.open) out.push_back(Web::Paragraph("· " + o));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回头条"), "news:"));
		return out;
	}

	std::string Topic()
	{
		if (!g_scanned) {
			ScanQuests();
		}
		const RE::TESForm* best = nullptr;
		int                bestRank = 99;
		std::uint8_t       bestPrio = 0;
		for (const RE::TESForm* q : g_quests) {
			const auto* type = TypeOf(q);
			if (!type || type->rank > 1) continue;  // main or faction
			if (TallyOf(q).open.empty()) continue;
			const auto prio = Read<std::uint8_t>(q, kDnamPriority);
			if (type->rank < bestRank || (type->rank == bestRank && prio > bestPrio)) {
				best = q, bestRank = type->rank, bestPrio = prio;
			}
		}
		return best ? Clean(QuestName(best)) : std::string{};
	}

	std::vector<Web::Block> Missions()
	{
		if (!g_scanned) {
			ScanQuests();
		}
		struct Row
		{
			std::string   name, sub;
			std::uint32_t id;
		};
		std::vector<Row> taken, open;
		for (const RE::TESForm* q : g_quests) {
			const auto* type = TypeOf(q);
			if (!type || type->keyword != 0x001E2D30) continue;  // QuestTypeMission
			const auto t = TallyOf(q);
			// the game's text replacement needs a running quest's aliases; stopped ones show their raw name
			const bool running = (Read<std::uint32_t>(q, kQuestFlags) & 1) != 0;
			auto       name = running ? Clean(Resolve(QuestName(q), q).c_str()) : Clean(QuestName(q));
			if (name.empty() || name.find("…") != std::string::npos) continue;
			if (!t.open.empty()) {
				taken.push_back({ std::move(name), t.open.front(), q->GetFormID() });
			} else if (t.done.empty() && t.failed.empty() && (Read<std::uint32_t>(q, kQuestFlags) & 1)) {
				open.push_back({ std::move(name), Tr("可远程接取"), q->GetFormID() });  // running, nothing shown yet
			}
		}
		static bool logged = false;
		if (!logged) {
			logged = true;
			REX::INFO("missions: {} accepted, {} open", taken.size(), open.size());
		}
		std::vector<Web::Block> out;
		out.push_back(Web::Heading(Tr("已接任务") + std::string(" (") + std::to_string(taken.size()) + ")"));
		for (auto& r : taken) out.push_back(Web::Link(std::move(r.name), "@mission:" + Hex(r.id), std::move(r.sub)));
		if (taken.empty()) out.push_back(Web::Paragraph(Tr("没有已接的任务。")));
		out.push_back(Web::Heading(Tr("可接任务") + std::string(" (") + std::to_string(open.size()) + ")"));
		for (auto& r : open) out.push_back(Web::Link(std::move(r.name), "@mission:" + Hex(r.id), std::move(r.sub)));
		if (open.empty()) out.push_back(Web::Paragraph(Tr("附近没有可接的任务。")));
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
		if (!t.open.empty()) {
			out.push_back(Web::Heading(Tr("目标")));
			for (const auto& o : t.open) out.push_back(Web::Paragraph("· " + o));
		}
		if (!t.done.empty()) {
			out.push_back(Web::Heading(Tr("已完成")));
			for (const auto& d : t.done) out.push_back(Web::Paragraph("· " + d));
		}
		if (t.open.empty() && t.done.empty()) {
			out.push_back(Web::Paragraph(Tr("接取后，目标会显示在这里。")));
			out.push_back(Web::Link(Tr("远程接取"), "@accept:" + Hex(a_formID), Tr("收起手机后，游戏会弹出确认框")));
		}
		out.push_back(Web::Rule());
		out.push_back(Web::Link(Tr("返回任务板"), "jobs:"));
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
