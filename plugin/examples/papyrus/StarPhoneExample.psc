ScriptName StarPhoneExample extends Quest
{ A phone app for StarPhone Pro Max made in Papyrus alone (no SFSE plugin of your own; the phone needs SFSE).

  Attach this script to a quest that starts with the game (Start Game Enabled) in your plugin, and put that plugin's
  file name and the quest's form ID in OnStarPhoneEvent below.

  How it works
  - The script talks to the phone with Debug.ExecuteConsole("starphone <command>|<field>|<field>..."). The phone takes
    these lines; the console never sees them.
  - The phone answers by calling the global function OnStarPhoneEvent of the script named at "register" (console cgf).

  Commands (fields split at |)
    register|<id>|<ScriptName>|<name zh>|<name en>|<icon hex>|<flags>   flags 1 = listed in Settings > App settings
    page|<id>|<page JSON>       the page, the same JSON as StarPhoneAPI.h. A JSON with no " may use ' instead.
    notify|<id>|<title>|<text>  a message in the phone's Messages app
    badge|<id>|<number>         the red number on the tile (0 hides it)
    keyboard|<id>|<tag>|<hint>|<text>|<max length>
    dialog|<id>|<tag>|<title>|<text>|<button 0>|<button 1>   (button 1 empty = one button)
    timer|<id>|<tag>|<milliseconds>|<repeat 0/1>             (0 ms stops it)
    sound|<id>|<move / ok / back / game UI sound event>
    vibrate|<id>|<strength 0..1>|<seconds>
  Register again on every game load (the phone forgets script apps when the game closes).

  Events: OnStarPhoneEvent(app id, type, target, value, text), type as STARPHONE_EVENT_* in StarPhoneAPI.h:
    1 open (target "settings" when opened from Settings), 2 close, 3 link (target = the link's "to"),
    5 language (value 1 Chinese / 2 English), 6 phone (value 1 out / 0 away),
    7 text (target = tag or input "to", text, value 1 entered / 0 cancelled), 8 dialog (value = button, -1 Back),
    9 timer (target = tag).
  Keys (type 4) are not sent to scripts: the phone does its default. }

Int count = 0

Event OnQuestInit()
	Register()
	RegisterForRemoteEvent(Game.GetPlayer(), "OnPlayerLoadGame")
EndEvent

Event Actor.OnPlayerLoadGame(Actor akSender)
	Register()
EndEvent

Function Register()
	; icon E8D6 = Audio (Segoe Fluent Icons)
	Debug.ExecuteConsole("starphone register|example|StarPhoneExample|Papyrus|Papyrus|E8D6|0")
	ShowPage()
EndFunction

Function Phone(String cmd)
	Debug.ExecuteConsole("starphone " + cmd)
EndFunction

Function ShowPage()
	Phone("page|example|{ 'id': 'home', 'blocks': [ { 'h': 'Made in Papyrus' }, { 'kv': [ 'Count', '" + count + "' ] }, { 'link': 'Add one', 'to': 'add' }, { 'link': 'Ask me', 'to': 'ask' }, { 'input': 'Name', 'to': 'name', 'hint': 'Type a name' } ] }")
	Phone("badge|example|" + count)
EndFunction

; the phone calls this (global: it finds the quest to keep its state)
Function OnStarPhoneEvent(String app, Int type, String target, Int value, String text) Global
	StarPhoneExample q = Game.GetFormFromFile(0x800, "StarPhoneExample.esm") as StarPhoneExample
	If q
		q.HandleEvent(type, target, value, text)
	EndIf
EndFunction

Function HandleEvent(Int type, String target, Int value, String text)
	If type == 3 && target == "add"
		count += 1
		ShowPage()
	ElseIf type == 3 && target == "ask"
		Phone("dialog|example|ask|Papyrus dialog|Add ten?|Yes|No")
	ElseIf type == 8 && target == "ask" && value == 0
		count += 10
		ShowPage()
	ElseIf type == 7 && value == 1
		Phone("notify|example|Papyrus|Hello " + text)
	EndIf
EndFunction
