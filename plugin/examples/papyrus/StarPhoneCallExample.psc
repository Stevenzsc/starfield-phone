ScriptName StarPhoneCallExample extends Quest
{ A quest with a phone number: the player dials it (Contacts > dial pad), or the person calls the player.

  Files of your mod, beside the phone's own (Data\SFSE\Plugins\PhoneTest\dial):
    quest_<name>.txt     the number and what is said, format in plugin/src/dial.h
    voice\<file>.ogg     one mono Ogg Vorbis recording for each spoken line. The file name is <key>_<hash>.ogg, hash =
                         FNV-1a 64 of "<voice>|<speed>|<English text>" as 16 hex digits. Without a recording the line is
                         shown as text; the phone writes the missing name to PhoneTest.log

  quest_example.txt:
    N|example|5550|TEST|none|1|安娜|Anna||
    L|测试|Test||
    Q
    P|*
    C|@first
    n|你好，要帮我吗？|Hello. Will you help me?||
    o|+yes>end|好。|Yes.||
    a|谢谢！|Thank you!||
    o|不行。|No.||
    a|可惜。|A pity.||
    -
    I
    r|现在没事。|Nothing for now.||

  Commands (Debug.ExecuteConsole("starphone ..."), fields split at |)
    number|<key>|<ScriptName>|<0/1>   the number works from now on; 1 = it stands in the list of recent calls
    call|<key>|<call>|<flag>,<flag>   what is said when they are called next ("" = an idle line, I), and the flags that
                                      are set already
    ring|<key>                        they call the player, with that same call, once it can ring: on one of their worlds,
                                      no fight, no menu. If it is not answered, the player can still call back
    text|<key>|<Chinese>|<English>    a message from them
    nonumber|<key>                    the number does not work any more
  The phone keeps nothing of this: say it again after every load (your quest's stage knows what to say).

  Answers: the phone calls the global function OnStarPhoneCall(key, call, result, flag1, flag2, flag3, flag4):
    "heard"   the call was heard to its last line; the flags are the ones set in this call, in alphabetical order. The
              call is not repeated until you give the next "call" (or the same again)
    "missed"  the player did not take their call
  A call that is hung up early does not count, and nothing is sent. Papyrus does not keep the case of strings: use lower
  case for keys, calls and flags. }

Event OnQuestInit()
	RegisterForRemoteEvent(Game.GetPlayer(), "OnPlayerLoadGame")
	Connect()
	Phone("ring|example")
EndEvent

Event Actor.OnPlayerLoadGame(Actor akSender)
	Connect()
EndEvent

Function Phone(String cmd)
	Debug.ExecuteConsole("starphone " + cmd)
EndFunction

; from the quest's stage: everything the phone has to know
Function Connect()
	Phone("number|example|StarPhoneCallExample|1")
	If GetStage() < 10
		Phone("call|example|first|")
	EndIf
EndFunction

Function OnStarPhoneCall(String who, String talk, String result, String flag1, String flag2, String flag3, String flag4) Global
	StarPhoneCallExample q = Game.GetFormFromFile(0x800, "StarPhoneCallExample.esm") as StarPhoneCallExample
	If q && q.IsRunning() && result == "heard" && talk == "first"
		If flag1 == "yes"
			q.SetStage(10)
		Else
			q.Connect() ; they can be asked again
		EndIf
	EndIf
EndFunction
