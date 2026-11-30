#pragma once

// Phone apps made by Papyrus scripts (no SFSE plugin): a script calls Debug.ExecuteConsole("starphone <command>"),
// the phone takes the line before the console sees it, and events go back to the script's global function through
// the console command cgf. The commands are documented in plugin/examples/papyrus/StarPhoneExample.psc.
namespace ScriptApps
{
	void Install();  // SFSE load: hook Debug.ExecuteConsole
}
