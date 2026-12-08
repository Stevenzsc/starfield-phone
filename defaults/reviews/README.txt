StarSpot (星点评) review data
=============================

The phone's StarSpot app reads every *.tsv file in Data\SFSE\Plugins\PhoneTest\reviews\ at game start. Files are
read in name order; later files add to earlier ones. Add your own shops and reviews with a new file (e.g.
MyMod_reviews.tsv): never edit the built-in files, an update of the phone replaces them.

Format: UTF-8, one record per line, fields separated by TAB, no tabs or line breaks inside a field. Lines starting
with # are comments. Empty fields are allowed where noted ("-" also means empty).

Shop key: any text without tabs. Built-in shops use the vendor faction's Starfield.esm form ID ("0022ED89"). Use your
plugin's name in your own keys ("MyMod.esm:Bar01") so they never clash.

Form IDs (merchants, cells, chest, location, quests) are written as:
  0022ED89              a Starfield.esm form (8 hex digits)
  MyMod.esm:000801      a form of another plugin: plugin file name, ':', the form ID inside the plugin (hex)
Lists are comma separated.

S  shop
   S <key> <hot|normal> <type> <name zh> <name en> <tags zh> <tags en> <blurb zh> <blurb en>
   type: bar food cafe club general weapons armor clothing medical ship trade books curios minerals drugs hotel casino
   tags: a few short tags, comma separated. A second S line with the same key replaces the first (other files may
   rename a built-in shop).

M  where the shop is (optional; without it the shop is never recognised on arrival)
   M <key> <merchant refs> <cells> <vendor chest ref> <location>
   merchant refs: the placed references (ACHR) of the people who sell there; the shop is recognised when the player
     stands within 12 m of one of them in the same cell.
   cells: cells of the shop; a cell that belongs to only one shop recognises it anywhere inside (interiors).
   vendor chest: the faction's vendor container reference: the app shows the credits the merchant has left.
   location: the cell's location; "nearby" lists use it. "-" for any of them = none.

R  review
   R <key> <stars 1-5> <date YYYY-MM-DD> <author zh> <author en> <text zh> <text en> [<condition>]
   condition (optional): the review shows only while it holds. Comma separated checks, all must hold:
     <quest>:<stage>     the quest's stage is done (e.g. 000D249B:100)
     !<quest>:<stage>    the quest's stage is not done
     a|b                 either of the stages is done (with ! in front: neither is done)
   Authors are known by their English name: the same name on reviews of several shops is one person.

A  reviewer profile (optional)
   A <author en> <author zh> <title zh> <title en> <bio zh> <bio en>
   A reviewer with a profile, or with reviews of 3 or more shops, is listed under Regular reviewers.

O  the shop's owner (optional): who answers reviews for the shop
   O <key> <name zh> <name en>          without one the app says "the owner"

P  a reply under a review
   P <key> <review author en> <who> <who zh> <text zh> <text en>
   The reply goes under the newest review of that author for that shop and shows whenever that review shows.
   who: "owner" (who zh "-"), or the en name of a reviewer (who zh: their zh name).

T  a template: the app writes a review from it when something happens in the game (saved per character)
   T <event> <shop types> <stars> <author zh> <author en> <text zh> <text en>
   events: buy / sell (the player traded a lot there); theft / assault / murder (the player's bounty went up there:
   someone near found dead is murder, someone near turned hostile assault, else theft), crime (another crime, and
   the kinds above when they have no templates); broke (the merchant ran out of credits), closed (the shop's
   merchants are dead); owner / follow answer the player's own review, the owner 6-24 game hours after it is posted
   and another customer (6 times in 10) 24-60 hours after (stars = the rating they answer; owner: authors "-").
   shop types: comma separated, or * for any.
   {shop} and {owner} in a text become the shop's and the owner's name.

W  a sentence the player can pick for their own review
   W <stars> <text zh> <text en>

Reviews without a condition come in over the game, oldest first: 15% of each shop's (at least 2) show at first. A
first visit to a shop finds it and brings 2-3 at once (the arrival note then says so). After that they come in
batches, when 3 game days and half an hour of play have passed since the last: each batch picks about a fifth of
the shops found (2 to 6; hot ones and those visited in the last week more likely) and brings 1 review to each (a
hot one sometimes 2), dated the day it came. Shops not found stay at their first ones. New ones are marked in the
app (and listed on its home page) until the shop's page is opened; nothing is announced. The story is the
character's, not a save's: after loading an earlier save, what came later is hidden, and dropped once the game goes
on from there.
Reviews with conditions show as soon as theirs hold.

Other languages
---------------
The app shows the zh text in Chinese and the en text in English. Never put a third language into these files:
translate in a file of its own, and the review files stay as they are.

  Data\SFSE\Plugins\PhoneTest\lang\<code>\<any name>.tsv        e.g. lang\ru\starspot.tsv

One line per text: <zh text> TAB <translation> TAB <en text, for reference only>. A text without zh is keyed by its
en text. Texts without a translation show in English. The phone reads lang\<code>.tsv (its own strings) first, then
the files in the folder lang\<code> in name order; the first translation of a text wins. A folder alone also adds the
language to Settings.

Translations are found by the source text, so an update of these files keeps them: a changed text shows in English
until it is translated again. Author names, shop names, tags, owners, replies, templates and phrases all translate
the same way; the files still know authors by their en name.

Start from TRANSLATE_starspot.txt in this folder: every text of the built-in files, untranslated. Save a copy as
lang\<code>\starspot.tsv and fill it. To update it after a phone update (or to add your own files' texts), use the
phone's repository tool (Python 3):
  py -I tools/review_strings.py <this reviews folder> <lang\ru\starspot.tsv>
It lists every text of every file here (your own files too), keeps the translations a file already has, and moves
texts that are gone to the end. Translate the second column only; keep {shop} and {owner} as they are.
