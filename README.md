# Real Xeno

Revision **2.0.0 "Hush"**. A difficulty mod for **Alien: Isolation** (Steam, GOG or Epic), covering the story missions and the story DLC.

**What "Hush" is:** the difficulty mod from 1.2.1 (with the menu entry renamed **Real Xeno**), plus a compiled microphone and Discord detector (`listener/ClaudeIsListening.exe`) and 32-bit game hook (`hook/xinput1_3.dll`) that feeds your voice directly into the game's `AISoundDispatcher` hearing pipeline. It is an alpha: **both native binaries are built, unit-tested on Windows, and installed automatically by `Install Real Xeno.bat`, ready for live in-game testing.** See [Hush: microphone and Discord (alpha)](#hush-microphone-and-discord-alpha). This line of the mod was branched from 1.2.1.

Pick **Real Xeno** in the difficulty menu and the creature stops being a patrol and starts acting like a predator. It watches before it strikes, waits in the ceiling over the routes you take, and drops in beside you just to show it can. You still can't kill it, and every mission can still be finished.

**It is active only on Real Xeno.** The game has five fixed difficulties and no room for a sixth, so Real Xeno takes over one of them: **Novice** by default, or **Nightmare** if you choose. Its menu entry is renamed Real Xeno, and the original difficulty is unavailable until you uninstall. The other four are exactly as in the unmodded game, and nothing in this mod runs on them.

This version has been checked against a report from a real install, but it has not been run in the game yet. See [What has and hasn't been tested](#what-has-and-hasnt-been-tested).

---

## What changes on Real Xeno

- **The Watcher.** In the unmodded game, when the creature half-sees you it walks over to look. Here it first stops dead and stares at you, then creeps toward you at its slow stalking pace for as long as it has a clear line to you, and stares again.
  - **How to survive it:** break line of sight. The creep stops the moment it can't see where you are.
  - If it gets a full look at you, or fully hears you, the stare is over and it hunts you.
- **Ceiling Trap.** The creature hangs in a vent opening and drops on whoever walks underneath. The game already has a rule that lets the creature choose to set one of these traps, but it sits behind a developer switch that is off in the shipped game. Real Xeno switches that rule on.
  - It can set one once it has spent a while in the vents (40 seconds in most areas). Where the game's designers switched traps off, such as the close scripted holds, they stay off.
  - **How to survive it:** listen for it settling above you, watch for drool, and go round a vent opening, not under it.
- **Drop and Vanish.** While it crawls the vents near you, it may drop out of a vent beside or behind you, pause, and climb straight back up.
  - **How to survive it:** stay still and out of its line of sight. It doesn't turn to look for you. If it senses you while it's down, it hunts you.
- **It's Behind You.** When you face the creature down with the flamethrower, or it starts a chase, the game gives it a 20% chance to break off, slip into a vent and come out of another one near you. Real Xeno raises that to about 60%.
- **Relentless.** People and androids are as on **Hard**. The creature starts from **Nightmare's** own tuning, the hardest the game ships, so nothing about it is softer than Nightmare. Then it goes further:
  - it comes back sooner after it leaves
  - it makes one more close pass than on Nightmare before retreating, and each pass lasts a little longer
  - it sweeps closer to you on the floor
  - it lingers above you longer
  - it hears further and reacts faster to footsteps, gunfire and your torch
  - Working Joes hear slightly further and spot you slightly faster
- **As on Nightmare:** it sweeps the vents close overhead, crouching hides you less, and if you are in a vent with it you have less time before it comes for you.

### Why it stays completable

- **It respects the game's own scripts.** Cutscenes, scripted holds, scripted withdrawals and attack bans all keep priority over every new behaviour.
- **It respects the creature's progression.** The new tricks only appear once the game has unlocked the matching ability (flanking, killtraps), so the creature still "learns" across the campaign as Creative Assembly designed.
- **Your safe moves still work.** Nothing new starts while you're hiding or in a vent, and the flamethrower still drives it off. The rule that keeps it away from mission objectives stays as on Hard, where Nightmare loosens it.
- **The scares are rationed.** The Watcher and Drop and Vanish each have a cooldown, and the drop only happens on a roll.
- **It can't break a scripted set-up.** The level scripts switch the creature between a dozen presets, and some exist for a single scripted moment. One difficulty file sits on top of all of them, so the installer checks every change against every preset in your game before it writes anything. A change is allowed if one of the game's own difficulties already goes that far, or if it leaves every preset with a working value. Anything else is held back, and the install log says so.

### What it can't do: walking on the ceiling

The creature can't walk along a corridor ceiling. This isn't a limit of the mod. The engine moves characters over a floor navigation mesh, and the game has no upside-down walking animations, so no AI or config change can put the creature on the ceiling.

What the mod does instead is put it **in** the ceiling, using the vent network the game already has. It shadows you overhead, waits over your path in traps, and drops in around you.

---

## Install

**You need:** the game installed, the game closed, and Python 3.9 or newer (`py -3 --version` in a terminal).

1. Unzip this folder anywhere.
2. **Recommended first:** double-click **`Check My Game.bat`**. It changes nothing. It writes `real_xeno_diagnostics.txt` in this folder, which shows what the mod found in your game and everything installing would do.
3. Double-click **`Install Real Xeno.bat`**. It finds the game through Steam and installs.
   - Game not in Steam? Open a terminal here and run:
     `py -3 real_xeno.py install --game "D:\Path\To\Alien Isolation"`
   - To see what it would do without writing anything: `py -3 real_xeno.py install --dry-run`
4. Start the game and choose **Real Xeno** where **Novice** used to be.

The behaviour follows the difficulty the game is running on. Start a new game on Real Xeno, load a save made on that slot, or switch a save to it with the game's own Difficulty option.

If Windows says "access denied", run the .bat as administrator.

## Uninstall

Double-click **`Uninstall Real Xeno.bat`**, or run `py -3 real_xeno.py uninstall`. Every file the mod touched is put back from the copy it made at install (`REAL_XENO_BACKUP` in the game folder), and that folder is removed.

If another tool has edited the creature's behaviour trees since you installed, uninstalling takes only the mod's own nodes out and keeps the other tool's edits. To put back the original file instead, run `py -3 real_xeno.py uninstall --force`.

Steam's **Verify integrity of game files** also removes the mod.

## Tuning

Edit `config/real_xeno.json`, then run the installer again. It always rebuilds from your original game files, so changes never stack.

- **`intensity`**: one dial for everything. `0.5` is gentler, `1.0` is as designed, `1.5` is brutal. It scales every cooldown, chance and difficulty change. You can also pass it once: `install --intensity 1.3`.
- **`behaviour`**: switch any of the four behaviours off, or change their distances, times, cooldowns and chances.
- **`difficulty_deltas`**: how far beyond its starting point each setting goes. The install log shows every value, and marks any that was held back to protect one of the game's presets.
- **`creature_start`**: where the creature's own settings start. `auto` is Nightmare. Set it to `base` to start them from Hard like everything else.
- **`menu_description`**: the line under the name in the menu. The game's own are 70 characters at most.
- **`slot`**: which of the game's difficulties Real Xeno replaces. Whichever you pick is renamed Real Xeno and stops being itself until you uninstall. Only two can be used:
  - `NOVICE` (the default): replaces Novice. Everything in Novice's settings file is replaced, so its gentler creature, weaker enemies and lighter hits on Ripley are gone. The game's patch notes say Novice also gives more resources and ammunition. That isn't in the settings file, so it is probably decided elsewhere from the slot itself and stays on Real Xeno. Unconfirmed.
  - `IRON`: replaces Nightmare. Nightmare's own handicaps (broken motion tracker, no HUD, map offline, fewer resources) aren't in its settings file either, so they probably stay on Real Xeno too. Unconfirmed. People and androids keep Nightmare's extra damage, because the settings start from Nightmare's own file.
  - Easy, Medium and Hard can't be used. The game builds the other difficulties on top of those files, so replacing one would change the others.
  - To move the mod to the other slot, just install again with the new slot. The old slot is put back.

## Is it working?

- **Status check:** `py -3 real_xeno.py status` should say `5 insertions active` and list them.
- **Visual check:** in OpenCAGE's Behaviour Tree editor, `ALIEN_BEHAVE` should contain `REAL_XENO_WATCHER` and `REAL_XENO_DROP_AND_VANISH`. Each starts with a `GameIsDifficulty` node that should read **NOVICE**, or **IRON** if you chose that slot.
- **In game, first:** start or load a game on Real Xeno. It should load as normal. If the game crashes or hangs while loading, run the uninstaller, which puts the game back exactly as it was, and report it.
- **In game, then:** play somewhere the creature hunts you freely (the San Cristobal Medical Facility is the first such place) on Real Xeno, then on Hard. The quickest way is to load a save from there and switch it with the game's Difficulty option. On Real Xeno you should see it freeze and stare when it half-spots you. On Hard it should behave as it always has.

## Hush: microphone and Discord (alpha)

The aim: the creature hears you. Talk, shout, knock the desk, or have friends talking on Discord, and it counts as noise in the game, the way footsteps and gunshots do.

**Where it stands in this revision**

- **Built and tested on Windows: the detector**, `listener/ClaudeIsListening.exe` (64-bit, rebuilt with all `alpha.4`–`alpha.7` fixes). Measures how loud your microphone and Discord are against your own normal speaking voice and sorts it into soft, talking, loud and shout. Ignores keyboard and mouse clicks, the game's own sound coming out of your speakers, and steady fans/heaters. Measures loudness only: nothing is recorded, saved or sent anywhere, and the program has no network code in it.
- **Built and tested on Windows: the game hook**, `hook/xinput1_3.dll` (32-bit, reverse-engineered from Steam `AI.exe` 17 Feb 2015). Implements `game_make_noise()` via Creative Assembly's own `AISoundDispatcher` sound-message pipeline (`HEARD_MOVEMENT` `0.35` / `0.75` / `1.00`, and `HEARD_COMBAT` `1.00` for shouts). Installed and backed up automatically by `Install Real Xeno.bat` (pass `--no-hook` to skip).
- **Ready for live playtesting:** all native unit tests (71 DSP checks + 30 hook checks + 3-thread attach race) and `AI.exe` byte/ABI checks pass; live in-game playtesting is the remaining check to confirm feel and tune the four loudness values if needed.

**How to use Hush in game**

1. Install the mod with **`Install Real Xeno.bat`** (this installs both the **Real Xeno** difficulty mod and `xinput1_3.dll` next to `AI.exe`).
2. Double-click `listener/ClaudeIsListening.exe` before launching the game. The first run asks you to stay quiet, then read a sentence aloud, so it knows your normal voice.
3. Launch *Alien: Isolation* and load a level with the creature. `ClaudeIsListening.exe` should switch from `waiting for a level` to **`in a level and listening`**, and `real_xeno_hook.log` next to `AI.exe` will confirm attachment and noises passed to the game.
4. `ClaudeIsListening.exe --test 10` shows levels for ten seconds; `--devices` lists microphones; `--calibrate` measures your voice again (do this if you move the microphone or change its gain).
5. **Ctrl+Alt+M** mutes it (a low beep), and again to listen (a high beep). Change the key in `listener.ini`, which the program writes next to itself on first run with every setting explained.

**Good to know**

- **Discord** means everything Discord plays: voices, and also its pings, soundboard and streams.
- **Speakers:** with the game on speakers, you only count when you are louder at the microphone than the game is. Headphones avoid this.
- **The Discord part needs Windows 11.** Microsoft documents the feature it uses from Windows build 20348, which is newer than any Windows 10. It has only been run on one Windows 11 PC. On an older Windows the detector says it could not listen to Discord and carries on with the microphone.
- **It presses no keys and moves nothing.** The detector does not send input to the game, so your key bindings, a gamepad and whatever you are doing in the game at the time are not touched. The noise reaches the creature directly through the game's own `AISoundDispatcher` hearing pipeline once `hook/xinput1_3.dll` is compiled and installed.
- **Run the detector and the game the same way** if you can (both normally). Mixing "run as administrator" for one and not the other is allowed for in the code but has not been tried.

## Compatibility

- **Other behaviour-tree mods:** the mod adds nodes to four of the creature's trees and changes no existing node. If another mod has reshaped the spots it adds to, the installer stops and writes nothing. Edits another tool makes elsewhere in those trees are kept, on install and on uninstall.
- **Difficulty mods:** the mod replaces one difficulty file (`NOVICE.BML` by default) and leaves the others alone.
- **OpenCAGE:** safe to use alongside. Its Behaviour Tree editor shows the mod's nodes and keeps them when you save.
- **Survivor Mode:** untested. The behaviours run only where the game itself is running on the Real Xeno difficulty.
- **Saves:** your existing saves are untouched. Uninstalling returns a Real Xeno save to normal Novice behaviour.

## Files

| Path | What it is |
|---|---|
| `Install` / `Uninstall` / `Check My Game` `.bat` | double-click launchers |
| `real_xeno.py` | the installer: `install`, `uninstall`, `status`, `diagnose`, `selftest`, `export-trees` |
| `trees/*.xml` | the behaviour fragments, readable XML with comments |
| `config/real_xeno.json` | all tuning |
| `lib/` | file reader/writer, behaviour-tree patcher and checker, difficulty builder, text editor |
| `docs/DESIGN.md` | how it works, node by node, and the reasoning |
| `CHANGELOG.md` | what changed since 1.0 |
| `listener/ClaudeIsListening.exe` | Hush: the 64-bit microphone and Discord detector (built for `2.0.0`) |
| `hook/xinput1_3.dll` | Hush (alpha): the 32-bit game hook (installed next to `AI.exe` by `Install Real Xeno.bat`) |
| `listener/src`, `listener/test`, `hook/` | Hush (alpha): source, build scripts and tests for the detector and the game hook |

No Creative Assembly files ship in this package. The installer edits your own copy of the game.

## What has and hasn't been tested

- **Checked against a real install.** `Check My Game.bat` was run on a real copy of the game (86 behaviour trees). From its report:
  - the game's behaviour file, alien configs and difficulty files all read correctly, and the behaviour file re-writes byte for byte
  - all five places the mod adds to were found, and the game's own flank chance is 20% as expected
  - the real difficulty files have the layout the mod expects: Hard is the root, Nightmare is built on Hard
  - the real menu entries were found (`AI_UI_MENU_DIFF_NOVICE` and its description)
  - a full dry run of the install passed every check
- **Tested on a stand-in game folder** built from the 26 real creature trees, the 13 real alien config files, and the real difficulty values and menu entries from that report:
  - installing changes nothing except the five additions, one difficulty file and the two menu entries
  - uninstalling puts every file back byte for byte, including after an upgrade from 1.0
  - a write that fails halfway leaves no file half-changed
  - at every intensity, no setting takes any of the 12 real presets further than the game's own difficulties do, unless it leaves the preset a working value
  - the logic of each behaviour was run through a small simulator, including "does nothing on other difficulties" and "stops when you hide"
- **Tested on Windows:** finding the game through Steam, and telling whether the game is running.
- **Hush (alpha), tested outside the game only:**
  - the detector's loudness logic: 66 checks on made-up audio (speech, typing, knocks, shouts, speakers turned up, a fan left running)
  - the detector on a real PC: microphone, Discord and speaker capture
  - the hook against a stand-in for the game: 30 checks, and attaching while other threads run it
  - detector to hook, with real Discord voices: every noise sent was received (in alpha.1; in alpha.2 the two were seen to link, in a silent room)
  - the detector's live screen, mute key and first-run questions have not been tried by a person yet
- **Not tested:** anything in the running game.
- **So, still unconfirmed:**
  - that the difficulty check switches the behaviours on for the right slot only. No tree in the shipped game uses that check, so there is nothing in the game's own files to compare against.
  - that the game accepts the rebuilt difficulty file. Its content is right, but the game's own Easy, Medium, Hard and Nightmare files use a slightly different byte layout from the one the installer writes (the one the game's alien config files use).
  - how the behaviours feel in play; the timings are first guesses

The first two are settled by one short session: see [Is it working?](#is-it-working)

## Credits

- **Matt Filer's OpenCAGE, CathodeLib and AlienBML, and the Brainiac LegendPlugin:** the node vocabulary and file layouts.
- **WRS (xentax):** the binary XML converter this mod's reader/writer follows.
- **zeljkovranjes/aio-twobrains-system-research:** the creature AI research this mod is checked against, and where the hook's attachment point comes from.
- **The "Modding Alien: Isolation" community guide:** how the difficulty files inherit from each other.
- **Creative Assembly:** the creature itself.
