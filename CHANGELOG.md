# Changelog

## [Unreleased] — 2026-11-29

### Added
- **SolNet browser**: portal start page with favourites and recent pages; signal from nearby allies, your ship and settled locations; pages stay readable offline; extra sites load from `Data/SFSE/Plugins/PhoneTest/web/*.json`.
  - **SSNN**: the game's own news, unlocked by story progress.
  - **SolSearch**: search pages, forum, mail, quests, items, homes and factions; pinyin search for Chinese.
  - **Forum and SolMail**, written from game events.
  - **Stellar Bank**: credits ledger with chart and history, per character; loading an older save starts a separate timeline.
  - **SolMart**: buy items, delivered to your ship's cargo.
  - **Used Market**: list up to 5 items (weapons, apparel, resources, junk); sells within 1–12 game hours at the trader's price; shows quality, rarity and legendary stars.
  - Bounties (pay fines online), planet weather, real estate, ads.
- **Crewline**: posts from people you know about your quests, level-ups, places, purchases and more.
- **Profile** app replaces Character, Ship and Outposts (Left / Right switches tabs).
- Hold Back (B / Backspace, 0.6 s) to return to the open app's first page.
- Messages app keeps the latest 100 messages per character.

### Changed
- Phone model v5: held deeper in the hand, so it no longer looks like it's floating.
- Bigger home screen icons; button prompt bar raised slightly.
- Better text wrapping for English and Chinese.
- Controller: the open gesture only takes the phone out; B puts it away.
- The phone can't be taken out while crouched.

### Fixed
- NPCs reading data slates no longer hold the phone.
- Battery no longer drains while sleeping, waiting, fast travelling or loading.
- Bank no longer records false +/- entries during menus, loads or transitions.
- Level-up messages are no longer sent twice after loading an older save.

### Upgrade notes
- Your old `PhoneBank.tsv` is imported into the new ledger automatically.
