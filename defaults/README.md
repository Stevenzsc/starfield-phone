# Default poses

Tuned in game (Camera page, dev_keys=1, numpad) and saved by the plugin. Copy them to
`<Starfield>\Data\SFSE\Plugins\` next to `PhoneTest.dll`:

- `PhoneTest_camera_offset.txt`: the phone's pose while the Camera page is shown (moved out of the cropped area).
- `PhoneTest_arm_pose.txt`: rotation offsets of the left arm bones (clavicle, upper arm, forearm, wrist) for the
  photo pose; they blend in over 0.35 s with the phone pose.

# UI languages

`lang/<code>.tsv`: phone UI translations besides the built-in Chinese and English. Copy the folder to
`<Starfield>\Data\SFSE\Plugins\PhoneTest\lang\`; each file adds a language to Settings > Language and to
`language=` in PhoneTest.ini (`auto`, `zhhans`, `en`, or the file name such as `ru`). Format and the tool that adds
new strings: `tools/lang_strings.py` (`py -I tools/lang_strings.py plugin/src defaults/lang/ru.tsv`).

SSNN news on the SolNet site is the game's own text, read from `strings/starfield_<lang>.ilstrings` (loose in
`<Starfield>\Data\Strings\` first, then `Starfield - Localization.ba2`). Languages tried in order: the phone's language
if the game has strings for it (`en`, `de`, `es`, `fr`, `it`, `ja`, `pl`, `ptbr`, `zhhans`), then the game's text
language, then English. So a Japanese phone shows Japanese news even in an English game, and a phone in a language
without game strings (`ru`) follows the game's text, including community translations that replace the English files.
