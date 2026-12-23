// Phone apps made by Papyrus scripts, through the console (see scriptapps.h).
//
// Starfield.exe 1.16.244 (Ghidra): the native Debug.ExecuteConsole (ID 117306, FUN_1420034E0) turns its string
// argument into a C string and tail-jumps to the console's line runner FUN_141EA1E10(console manager DAT_1461E26B0,
// const char* line): "JMP" at +0x2C (string from the pool) and +0x43 (inline string); a None string jumps at +0x57
// with a null line (not hooked). Both jumps are replaced; a line starting with "starphone " is handled here and never
// reaches the console, every other line goes on unchanged.
//
// Script -> phone: "starphone <command>|<field>|<field>..." (fields split at '|'; the last field of "page" is the rest
// of the line, so the JSON may contain '|').
// Phone -> script: console "cgf \"<Script>.OnStarPhoneEvent\" \"<app id>\" <type> \"<target>\" <value> \"<text>\"" on
// the game thread (STARPHONE_EVENT_* types; key events are not sent: a script cannot answer in time).

#include "pch.h"
#include "scriptapps.h"

#include "dial.h"
#include "stats.h"
#include "ui.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace
{
	constexpr REL::ID          kExecuteConsoleNative{ 117306 };
	constexpr std::ptrdiff_t   kJumpPooled = 0x2C, kJumpInline = 0x43;
	constexpr std::string_view kPrefix = "starphone ";

	using RunLine_t = std::uintptr_t (*)(void* a_console, const char* a_line);
	RunLine_t g_runLine = nullptr;

	std::mutex                 g_lock;
	std::map<std::string, int> g_apps;  // script app id -> handle

	std::vector<std::string> Split(const std::string& a_line, std::size_t a_max)
	{
		std::vector<std::string> out;
		std::size_t              at = 0;
		while (out.size() + 1 < a_max) {
			const auto bar = a_line.find('|', at);
			if (bar == std::string::npos) break;
			out.push_back(a_line.substr(at, bar - at));
			at = bar + 1;
		}
		out.push_back(a_line.substr(at));
		return out;
	}

	int Handle(const std::string& a_id)
	{
		std::lock_guard lk(g_lock);
		const auto      it = g_apps.find(a_id);
		return it != g_apps.end() ? it->second : -1;
	}

	// a console string argument: no quotes or line breaks
	std::string Quoted(std::string a_text)
	{
		for (char& ch : a_text) {
			if (ch == '"') ch = '\'';
			else if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
		}
		return "\"" + a_text + "\"";
	}

	bool ValidScript(const std::string& a_name)
	{
		return !a_name.empty() && a_name.size() < 128 &&
		       std::all_of(a_name.begin(), a_name.end(), [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || ch == ':'; });
	}

	// Papyrus strings have no easy way to write '"': a page with no '"' may use ' for JSON quotes
	std::string Json(std::string a_text)
	{
		if (a_text.find('"') == std::string::npos) std::replace(a_text.begin(), a_text.end(), '\'', '"');
		return a_text;
	}

	// numbers of the dial pad that belong to a quest (dial.h)
	bool NumberCommand(const std::vector<std::string>& f, const std::string& a_line)
	{
		const auto& cmd = f[0];
		if (cmd != "number" && cmd != "nonumber" && cmd != "call" && cmd != "ring" && cmd != "text") return false;
		auto        arg = [&](std::size_t i) -> std::string { return i < f.size() ? f[i] : std::string{}; };
		const auto  key = arg(1);
		Dial::Quest q;
		const bool  known = Dial::QuestOf(key, q);
		bool        ok = true;
		if (cmd == "number") {
			// number|<key>|<Script>|<known 0/1>
			q.script = arg(2);
			q.known = arg(3) == "1";
			ok = ValidScript(q.script) && Dial::SetQuest(key, std::move(q));
			if (ok) REX::INFO("starphone: number '{}' in service for {}", key, arg(2));
		} else if (cmd == "nonumber") {
			Dial::DropQuest(key);
		} else if (!known) {
			ok = false;
		} else if (cmd == "call") {
			// call|<key>|<call, "" = none>|<flag>,<flag>...
			q.call = arg(2);
			q.flags.clear();
			std::string flag;
			for (const char ch : arg(3) + ",") {
				if (ch != ',') flag += ch;
				else if (!flag.empty()) q.flags.insert(std::exchange(flag, {}));
			}
			ok = Dial::SetQuest(key, std::move(q));
		} else if (cmd == "ring") {
			Stats::DialRing(key);
		} else {
			// text|<key>|<zh>|<en>
			Stats::DialText(key, arg(2), arg(3));
		}
		if (!ok) REX::WARN("starphone: no such number, call or script: {}", a_line);
		return true;
	}

	void Run(const std::string& a_line)
	{
		const auto f = Split(a_line, a_line.rfind("page|", 0) == 0 ? 3 : 16);
		const auto& cmd = f[0];
		auto        arg = [&](std::size_t i) -> std::string { return i < f.size() ? f[i] : std::string{}; };
		auto        num = [&](std::size_t i, int a_default) { return i < f.size() && !f[i].empty() ? std::atoi(f[i].c_str()) : a_default; };
		if (cmd == "register") {
			// register|<id>|<Script>|<name zh>|<name en>|<icon hex>|<flags>
			const auto id = arg(1), script = arg(2);
			if (id.empty() || !ValidScript(script)) {
				REX::WARN("starphone: register needs an id and a script name ({})", a_line);
				return;
			}
			Ui::ExtAppDesc d;
			d.id = "papyrus." + id;
			d.nameZh = arg(3).empty() ? id : arg(3);
			d.nameEn = arg(4);
			d.icon = int(std::strtol(arg(5).c_str(), nullptr, 16));
			d.settings = (num(6, 0) & 1) != 0;
			d.onEvent = [id, script](const Ui::ExtEvent& a_ev) -> int {
				if (a_ev.type == Ui::kExtKey) return 0;  // the phone's default
				Stats::Console("cgf \"" + script + ".OnStarPhoneEvent\" " + Quoted(id) + " " + std::to_string(a_ev.type) + " " + Quoted(a_ev.target) + " " +
				                   std::to_string(a_ev.value) + " " + Quoted(a_ev.text),
					false);
				return 0;
			};
			const int h = Ui::ExtRegister(d);
			if (h >= 0) {
				std::lock_guard lk(g_lock);
				g_apps[id] = h;
			}
			REX::INFO("starphone: script app '{}' ({}) registered as {}", id, script, h);
			return;
		}
		if (NumberCommand(f, a_line)) return;
		const int h = Handle(arg(1));
		if (h < 0) {
			REX::WARN("starphone: '{}' is not registered ({})", arg(1), cmd);
			return;
		}
		if (cmd == "page") {
			if (!Ui::ExtSetPage(h, Json(arg(2)))) REX::WARN("starphone: page of '{}' refused (see the app api line above)", arg(1));
		} else if (cmd == "notify") {
			Ui::ExtNotify(h, arg(2), arg(3));
		} else if (cmd == "badge") {
			Ui::ExtSetBadge(h, num(2, 0));
		} else if (cmd == "keyboard") {
			Ui::ExtOpenKeyboard(h, arg(2), arg(3), arg(4), num(5, 64));
		} else if (cmd == "dialog") {
			Ui::ExtOpenDialog(h, arg(2), arg(3), arg(4), arg(5), arg(6));
		} else if (cmd == "timer") {
			Ui::ExtSetTimer(h, arg(2), num(3, 0), num(4, 0) != 0);
		} else if (cmd == "sound") {
			Ui::ExtSound(h, arg(2));
		} else if (cmd == "vibrate") {
			Ui::ExtVibrate(h, float(std::atof(arg(2).c_str())), float(std::atof(arg(3).c_str())));
		} else {
			REX::WARN("starphone: unknown command '{}'", cmd);
		}
	}

	std::uintptr_t RunLine_Hook(void* a_console, const char* a_line)
	{
		if (a_line && std::string_view(a_line).size() > kPrefix.size() &&
			std::equal(kPrefix.begin(), kPrefix.end(), a_line, [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); })) {
			Run(std::string(a_line + kPrefix.size()));
			return 0;
		}
		return g_runLine(a_console, a_line);
	}
}

namespace ScriptApps
{
	void Install()
	{
		const auto base = kExecuteConsoleNative.address();
		for (const auto off : { kJumpPooled, kJumpInline }) {
			if (*reinterpret_cast<const std::uint8_t*>(base + off) != 0xE9) {
				REX::ERROR("starphone: expected a JMP at Debug.ExecuteConsole +0x{:X}; script apps disabled", off);
				return;
			}
		}
		for (const auto off : { kJumpPooled, kJumpInline }) {
			const auto orig = REL::GetTrampoline().write_jmp<5>(base + off, RunLine_Hook);
			if (!g_runLine) g_runLine = reinterpret_cast<RunLine_t>(orig);
		}
		REX::INFO("starphone: script apps ready (console runner {:X})", reinterpret_cast<std::uintptr_t>(g_runLine));
	}
}
