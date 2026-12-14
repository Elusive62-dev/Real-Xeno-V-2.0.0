# Real Xeno: design notes (v1.2)

How the mod works, why each choice was made, what is proven and what is not.

## 1. The creature's AI, as far as this mod touches it

- **Two layers.** A director (the "menace manager") paces encounters. A behaviour tree, `alien_behave` plus 25 subtrees, decides what the creature does from its own senses.
- **Frontstage and backstage.** Frontstage is on the floor, hunting. Backstage is in the vents, repositioning.
- **Presets and difficulty files.** Level scripts switch the creature between alien-config presets (`DATA/ALIENCONFIGS`: `DEFAULT`, `MILD`, `INTENSE`, `BACKSTAGEHOLD`…). A difficulty file (`DATA/DIFFICULTYSETTINGS`) adds its `_modifier` values on top of whichever preset is active.
- **Abilities.** `ConditionAlienIsAllowed` (`WILL_FLANK`, `WILL_FLANK_FROM_THREAT_AWARE`, `WILL_KILLTRAP`…) checks abilities the game grants as the campaign goes on.
- **Trees are compiled.** They are authored as Brainiac Designer XML with LegendPlugin node classes, and shipped inside `DATA/BINARY_BEHAVIOR/_DIRECTORY_CONTENTS.BML` as `<DIR><File name="x.bml"><Behavior>…`. A level loads its trees by position, so the list and order of trees must never change.

## 2. Why the mod takes over a slot

The engine has five difficulty values: `EASY=0, MEDIUM=1, HARD=2, IRON=3, NOVICE=4` (CathodeLib `DIFFICULTY_SETTING_TYPE`). A sixth menu entry would need changes to the executable and the menus, so the mod takes over one slot.

| Slot | Menu name | Can the mod use it? |
|---|---|---|
| NOVICE | Novice | Yes (default). Novice's settings file is replaced. Anything the game decides from the slot itself, outside that file, should stay; the patch notes credit Novice with more resources and ammunition, which would carry over. Unconfirmed. |
| IRON | Nightmare | Yes. Starts from Nightmare's settings file. Nightmare's handicaps (motion tracker, HUD, map, resources) are not in that file, so they should stay. Unconfirmed. |
| EASY, MEDIUM, HARD | Easy, Medium, Hard | No. In the real files Novice is built on Easy, Easy on Medium, and Medium and Nightmare on Hard, so replacing one changes the others. The installer checks the real `Template_Name` chain and refuses any slot another file inherits from. |

Whichever slot is used stops being itself while the mod is installed: its menu entry, its settings file and the creature behaviour on it all become Real Xeno. The other four slots are untouched, and every node the mod adds checks the slot first (section 3).

The game's own index (`DIFFICULTYSETTINGS.BML`) numbers the files 0 HARD, 1 MEDIUM, 2 EASY, 3 NOVICE, 4 IRON. That is load order, each file after the one it is built on. It is not the engine's difficulty enum above.

## 3. The gate

`ConditionGameIsDifficulty(Difficulty)` is a LegendPlugin node the shipped creature trees never use. Every node the mod adds sits behind it. On any other difficulty the gate fails and the tree carries on exactly as it would unmodded.

This is the one thing the whole mod rests on that cannot be proven without the game. A real install confirms the gap: none of its 86 trees uses this node. See section 9.

## 4. The five insertions

Additions only. No vanilla node is changed, moved or removed. Each addition is a node named `REAL_XENO_*`, so it can be found and taken out again.

| Addition | Tree | Where |
|---|---|---|
| Watcher | `alien_behave` | before the vanilla suspect-target response |
| Drop and Vanish | `alien_behave` | before the vanilla backstage stalk |
| Ceiling Trap | `alien_backstage_stalk` | before the debug-only "killtraps to end backstage" branch |
| It's Behind You | `alien_threat_aware` | directly after the vanilla flank roll |
| It's Behind You | `alien_attack_core` | directly after the vanilla flank roll |

Cutscenes, scripted withdrawals, damage, despawn and attack branches all sit above the two `alien_behave` additions, so they always win.

### 4.1 Watcher

- **Starts only if all of these hold:** suspect-target motivation; its own cooldown is over; the vanilla response's own delay timer and the attack ban are over; the creature is not in a vent; the target is the player; the player is not hiding and not in a vent; sight is above LOWER but no sense is fully ACTIVATED; the player is between 6 m and 16 m away with a clear line.
- **Then:** stare 2.5 s, creep at `Slow` to 4 m, stare 1.5 s. A stateless sequence re-checks every tick: still suspicious, nothing fully sensed, player not hiding or in a vent, further than 3 m, still in line of sight.
- **Ends:** any check failing drops it, and the vanilla tree takes over on the same tick.
- **v1.0 errors fixed:** the hiding check read the creature's own flag instead of the player's (`ConditionTargetLogicCharacterFlags` is the node the game uses); it also set `NOT_WITHDRAWING`, which cancels the director's order to retreat.

### 4.2 Ceiling Trap

- **What the game already has:** in `alien_backstage_stalk`, "trap timer over → `WILL_KILLTRAP` → `ActionBackstageAreaSweep(ALLOW_KILLTRAP)`". It sits behind `ConditionDebugMenuLinkTest("killtraps to end backstage", DefaultBehaviour=False)`, so it never runs in the shipped game.
- **What the mod adds:** the same chain, node for node, behind the difficulty gate, with two extra guards in front: the scripted vent hold (`LOCK_BACKSTAGE_STALK`) and the level scripts' own `BLOCK_AMBUSH_AND_KILLTRAPS` flag.
- **Timing:** the tree starts the trap timer from the active preset's `killtrap_time` when a vent phase begins. `DEFAULT` is 40 s; the two close-hold presets use −1, meaning never. See 6.4 for why the mod pins the modifier on this to zero.
- **Not the same as the retail ambush.** `ActionPerformAmbush` is a separate system and is untouched.

### 4.3 Drop and Vanish

- **Starts only if:** backstage-stalk motivation; own cooldown over; actually backstage; attack ban and the game's flank cooldown over; `WILL_FLANK` unlocked; no scripted vent hold; no trap being set; target is the player, not hiding, not in a vent, 5–14 m away by route.
- **Then:** lock the best flank vents (the game's own decorator). No usable vent: wait 8 s and stop. Roll 40%: on "no", wait 60 s. On "yes", start the 150 s cooldown, come down through the flank vent nearest the player, pause 1.5 s without turning, go back up through the nearest vent.
- **If it senses you while down:** the hold fails and the vanilla tree hunts you.
- **v1.0 errors fixed:** the roll used a bare `DecoratorPercentage`, which the game only ever uses under a `SelectorPercentage`; and the creature turned to face the player while down, which made detection close to certain.

### 4.4 It's Behind You

- **What the game does:** as the creature starts to face you down (threat-aware) or chase you (attack core), one `SelectorPercentage` roll arms a vent flank 20% of the time and clears the flag the other 80%.
- **What the mod adds:** a second roll, directly after that one, under the same two conditions (ability allowed, flank cooldown over). A "yes" arms the flank; a "no" leaves the vanilla result. For an overall chance of P the second roll is (P − 20) / 80, so 60% overall is a 50% second roll. The vanilla chance is read from the user's own tree, not assumed.
- **v1.0 error fixed:** v1.0 set the flag before the threat-aware tree ran, where the vanilla roll overwrites it. It probably did nothing. The v1.0 notes also said the game only flanks "in a few scripted places", which was wrong.

## 5. Checks before anything is written (`lib/bt.py`)

- **Vocabulary.** Every node class, attribute and enum value in a fragment must already be used, on the same class and attribute, in the user's own trees. The exceptions are listed in one table (`ALLOWED_EXTRA`): the difficulty gate, two private cooldown timers, and `BLOCK_AMBUSH_AND_KILLTRAPS`.
- **What mod nodes may do.** A fixed list of ten actions. They may start only their two private timers and may set only the flank flag.
- **Private timers.** `RESPONSE_TO_BACKSTAGE_ALIEN_TIMEOUT_TIMER` and `OBSERVE_TARGET_TIMER` belong to human behaviours; nothing in the creature's trees reads or starts them.
- **Shape rules.** Percentage decorators only under a percentage selector, summing to 100. A fragment placed in a sequence must always succeed.
- **Additions only.** After patching, the mod's nodes are taken out of a copy and every tree is compared with the original. Any difference stops the install.
- **Anchors.** All five places are found before anything is changed. One missing or doubled anchor stops the install with the trees untouched.
- **Mutation tests.** 22 deliberate mistakes, including both v1.0 logic bugs, are each rejected.

### Enum names and numbers

Enum attributes are written `NAME:number`. In the 26 shipped creature trees, 52 of the 108 enum names carry a number that differs from the engine's own (CathodeLib): 17 of 19 character flags, 18 of 33 branch types. `PLAYER_HIDING` is 8 in the trees and 13 in the engine. The shipped numbers look like the enums as they stood when each tree was last saved, and the game works, so the game must be resolving the name. OpenCAGE's editor also re-saves trees with the engine's numbers.

For a name the user's files already use, the mod copies their exact string; a real install has both private timers in its trees, so those are copied. For `NOVICE` and `BLOCK_AMBUSH_AND_KILLTRAPS`, which no shipped tree uses, it writes the engine's pairing. `NOVICE` is 4 in the engine's enum under either reading.

## 6. The difficulty file (`lib/difficulty.py`)

### 6.1 Starting point and direction

- The new file is a copy of Hard (or Nightmare, on the Nightmare slot), so people and androids are as on Hard. It names Hard as its template and states every value, which is how Nightmare's own file is built; Hard stays the only root.
- **The creature starts from Nightmare.** Its own sections (`Alien/AlienConfig` and the standard view cone) take Nightmare's values first. 1.1 started them from Hard and ended up softer than Nightmare on several settings. The objective exclusion radii are the exception: they stay as on Hard.
- The config's changes are added on top.
- **Direction is taken from the game, not guessed.** Where the game's own files move a setting between an easier and a harder difficulty, the mod's change is pointed the same way, and the log says so. On the real files this caught one wrong guess: `meance_deemed_time` goes up as the game gets harder, not down. The keys in `keep_sign` are design choices and are never turned.
- A section none of the game's files has is not created. A non-modifier setting with no starting value is left alone.

### 6.2 What the real files hold

From a real install (Hard is 0 for every creature setting):

| Setting | Novice | Easy | Medium | Nightmare |
|---|---|---|---|---|
| menace cool-down / gauge decrease time | +9 | +6 | +3 | −3 |
| menace deemed time | −15 | −10 | −5 | 0 |
| max menaces | −3 | −2 | −1 | +1 |
| gauge seconds to fill | (Easy's) | −1.5 | −0.75 | 0 |
| increase sweep duration | (Easy's) | +20 | +10 | −10 |
| near-target and near-objective radius, min / max | +12 / +15 | +10 / +10 | +5 / +5 | −5 / 0 |
| vent-phase timeout | +60 | +40 | +20 | 0 |
| vent sweep distance, min / max | 0 / +10 | 0 | 0 | −5 / −10 |
| trap timer | −5 | 0 | 0 | 0 |
| vent attract time, min / max | +30 / +80 | +20 / +60 | +10 / +20 | −10 / −20 |

Two things follow.

- **`Vent_Attract_Time_Min/Max` are added to the preset** like the `_modifier` keys, despite the name. They feed the timer after which the creature comes for a player who is in the vents with it.
- **The shipped game already takes presets below zero.** Nightmare's −10 on the vent sweep maximum takes the close scripted hold's 5 m to −5, and its −10 on sweep duration takes a preset of 5 to −5. So the engine copes with those sums.

### 6.3 The preset guard

One modifier lands on all twelve presets, and some presets are built for a single scripted moment:

| Preset | Notable values |
|---|---|
| `BACKSTAGEHOLD`, `BACKSTAGEHOLD_MILD` | vent-phase timeout −1 (never times out) |
| `BACSTAGEHOLD_CLOSE`, `BACKSTAGEHOLD_VCLOSE` | trap timer −1 (never trap); `VCLOSE` sweeps 1–5 m |
| `CREWEXPENDABLE_VENT` | sweep duration 5 (default 50); vent attract 20–30 s |
| `DEFAULT`, `INTENSE` | near-target exclusion minimum 0 |

Before a creature setting is written it is checked against every preset in the user's game:

- **Inside the shipped range: allowed.** If the game's own five files already use a value at least that far out, the shipped game runs every preset with it.
- **Outside it: only if every preset keeps a working value.** A downward change is limited so the smallest preset value stays at 1 or more (or at 0 if it is already 0).
- **Switched off stays off.** A setting some preset holds at −1 is not moved outside the shipped range at all.
- **Minimum stays under maximum.** If a pair of changes would cross in a preset where the starting values do not, both go back.
- **The game's own values are not "repaired".**

1.1's version of this guard had no shipped-range rule, because the real files were not available. It was stricter than the game itself.

### 6.4 The trap timer

The trap timer's modifier is written as exactly 0 when the Ceiling Trap is on, the same as Hard and Nightmare. The tree starts `BACKSTAGE_STALK_PICK_KILLTRAP_TIMER` with `Time="-1"`, the same convention it uses for the vent-phase timeout, the ambush timeout and the vent attract timer, all of which take their length from the preset.

The install log prints, per preset, when a trap may be set against how long a vent phase lasts. On the real presets: `DEFAULT` 40 s into a 45–60 s phase (always reached), `INTENSE` 40 s into 25–40 s (never), the close holds never.

One oddity: the real Novice file carries −5 on this timer. Under the reading above that would make traps come sooner on the easiest difficulty. The shipped game never runs the branch that reads the timer, so it may be a leftover.

### 6.5 Current values (Hard is 0; "N" is Nightmare's value)

| Setting | N | Real Xeno | Intent |
|---|---|---|---|
| menace cool-down time | −3 | −6 | comes back sooner |
| menace gauge decrease time | −3 | −5 | pressure lingers |
| menace deemed time | 0 | +5 | each close pass lasts longer |
| max menaces | +1 | +2 | one more close pass |
| menace gauge seconds to fill | 0 | +1 | stays near a little longer |
| increase sweep duration | −10 | −10 | as Nightmare (the guard allows no more) |
| near-target exclusion radius, min | −5 | −5 | as Nightmare |
| near-target exclusion radius, max | 0 | −3 | sweeps closer to you |
| near-objective exclusion radius, min | −5 | 0 | as Hard, on purpose |
| vent sweep distance, min / max | −5 / −10 | −5 / −10 | as Nightmare |
| vent idle time, min / max | 0 | +3 / +5 | lingers above you |
| ambush timeout | 0 | +10 | waits longer in ambush |
| vent attract time, min / max | −10 / −20 | −10 / −20 | as Nightmare, and no further: the Crew Expendable vent sequence runs on a 20–30 s preset |
| standard view cone, crouch effect | +0.15 / +0.1 | same | as Nightmare |
| creature senses | 0 | hearing +5 m; footsteps +0.10, torch +0.15, gunfire +0.10, sight +0.05 | punishes noise and light |
| Working Joes | 0 | hearing +2 m, sight +0.05 | slightly sharper |

Not taken from Nightmare: its +25% damage for people and androids. Not touched at all: anything to do with the flamethrower.

The positive sense values are outside what any shipped difficulty uses (the shipped range is −0.8 to 0). They are small, and unproven in play.

## 7. File handling

- **BML (`lib/bml.py`).** Follows the WRS converter and OpenCAGE's AlienBML. The original layout of every untouched node is kept, so a rewritten file differs from the original only where it was edited. All 13 real alien-config files re-encode byte for byte. The installer refuses to write unless the user's own files round-trip first.
- **Text (`lib/textdb.py`).** `[KEY]{value}` entries are edited in place, keeping encoding and BOM. A name entry is accepted if its key holds `DIFF`, or if it belongs to a family of keys that carry the other difficulties' names. Look-alikes are reported and left alone.
- **Backups and uninstall.** Every file is backed up with a checksum before the first write, and the manifest is written first. A failed write rolls back everything. Uninstall restores from backup. If another tool has edited the tree file since install, only the mod's nodes are taken out; if that tool also stripped the node names so they can no longer be told apart, uninstall stops and offers `--force`, which restores the original.
- **OpenCAGE's scratch folder.** The Behaviour Tree editor re-extracts `DATA/BEHAVIOR/*.xml` from the BML every time it opens. v1.0 patched those copies, which was pointless and caused false "changed" errors. 1.1 does not touch them.
- **Is the game running?** A lock test on the game's own `AI.exe`. v1.0 searched the process list for `AI.exe`, which also matches Microsoft Office's `ai.exe`.

## 8. What is proven

**From a real install** (`diagnose` report, 86 trees, Python 3.14):

- the behaviour directory (186,557 bytes), the index and all 13 alien-config files re-encode byte for byte; the four difficulty files the mod does not own read back with identical content
- all five anchors found once each, vanilla flank chance 20 in both places
- both private timers are present in the install's trees with the numbers the mod expected
- the difficulty files have the layout assumed, and the menu entries are `AI_UI_MENU_DIFF_<NAME>` and `AI_UI_MENU_DIFF_DESC_<NAME>` (Nightmare's is `EXPERT`)
- a dry run of 1.1 passed every check, on top of an installed 1.0

**On a stand-in game folder** built from the 26 real creature trees, the 13 real alien-config files, and the real difficulty values and menu entries from that report (42 tests):

- install adds five nodes, rewrites one difficulty file and two menu entries, and changes nothing else; uninstall restores every file byte for byte
- each behaviour's logic, run through a small tree interpreter: does nothing on other difficulties, and stops on each single guard
- on the real values, nothing about the creature is softer than Nightmare, and no preset is taken further than the shipped game takes it unless it keeps a working value, at any intensity, including with a deliberately rough config
- upgrade from the real 1.0 package gives the same files as a clean install, on the real values too
- on Windows: finding the game through Steam and the running-game check

## 9. What is not proven

Nothing has been run in the game.

1. **The gate in the engine.** That `ConditionGameIsDifficulty` works in a creature tree. No shipped tree uses it. If the name is wrong for a build, `--difficulty-enum` overrides it.
2. **That the game accepts the rebuilt difficulty file.** The real Easy, Medium, Hard and Nightmare files use a byte layout this tool does not reproduce exactly; it writes the layout the alien-config files and the behaviour directory use, which the game also reads. The next `diagnose` report prints where the two layouts differ.
3. **Engine-side behaviour of the vent moves.** Whether `ActionMoveToFrontStageViaFlankedVentClosestToPlayer` works from a general backstage state, and how long a trap is held.
4. **Feel.** Every time, distance and chance is a first guess.

All four need play. 1 and 2 show within minutes: the game loads on the slot, and the creature stares before it approaches.

## 10. Later ideas

- Ceiling-crawl set pieces: authored animations triggered from level scripts at chosen corridors.
- Sound stingers near vents while the creature is backstage close by.
- The retail tree `alien_backstage_ambush` as a true backstage ambush role.

## 11. Hush: letting the creature hear the room (alpha)

Sections 1 to 10 describe the difficulty mod. This one describes the microphone and Discord work added in revision 2.0.0-alpha. Nothing in it changes the behaviour trees, the difficulty file or the installer.

### 11.1 The route, and why not key presses

A noise in the room has to become something the creature's hearing can pick up. There are two ways to do that from outside the game:

- **Press keys for the player** (a jump, a sprint step) so Ripley makes a noise herself. It needs no knowledge of the game's code, but it moves the player, lets go of keys the player is holding, depends on default key bindings, and happens in menus and at terminals as well as in play.
- **Give the game a noise directly**, the way its own scripts do when a gun fires or something falls. Ripley does not move and the player's controls are never touched. It needs code inside the game, and the address of the game's own noise call.

Hush takes the second route. It is the harder one, and it is not finished: see 11.5.

### 11.2 The detector (`listener/`)

A separate 64-bit program. It opens three streams: the microphone, Discord's own output (Windows' per-process loopback), and the PC's whole output. The last is only measured so that the first can be corrected for it. Each stream is reduced to a loudness figure straight away; no audio is kept.

- **Loudness** is measured in 5 ms slices after a 100 Hz high-pass. Four slices make a 20 ms block, and the level used is the average of the last 160 ms.
- **Levels** are set against the player's own calibrated speaking voice, not against full scale: soft from 8 dB under it, talking from 3 dB under, loud from 8 dB over, shout from 16 dB over. Vocal effort rises about 6 dB a step, which is where those figures come from. They are a starting point, not measurements against the game.
- **A sound has to last.** It must hold its level for 80 to 250 ms, and must really have been present for 80 ms of the last 160 (30 ms for a shout). That is what tells a word from a key click.
- **One report per sound**, at its loudest level, then again once a second while it continues, like footsteps. A louder level is reported at once.
- **The speaker guard** learns how far below the PC's output the microphone hears it, and treats a microphone level that the output explains as silence. It learns again whenever the volume, the mute or the output device changes.
- **The room's steady noise** (11.2a below) is left out.

**11.2a The room.** A fan is not the player making a noise, but it can be loud enough to count. The detector keeps ten seconds of 20 ms block levels and takes the level a twentieth of them fall below as "the room now". A sound must be 5 dB above that. Speech is quiet for far more than a twentieth of the time, even when fast, so it never becomes the room. Single blocks are used, not the 160 ms average, because the average hides the short gaps inside speech.

### 11.3 The hand-over

80 bytes of shared memory, `Local\RealXeno.Noise.v2`: the latest noise (level, source, when), a mute flag, a heartbeat from each side, and counters. No audio.

- **Whole or not at all.** A counter is odd while a noise is being written and even when it is whole. The hook ignores an odd count and re-reads if the count moved.
- **Loudest wins.** The hook writes back the count of the last noise it took. Until it has, the detector only writes a new noise if it is louder than the one waiting.
- **Nothing old.** A noise not taken within 500 ms is dropped, so a pause or a loading screen does not release a queue of old noises. Nothing counts while muted, or if the detector's heartbeat stops.
- The writing half lives in `listener/src/shared.h` so that the hook's tests run the code the detector runs.

### 11.4 The hook (`hook/`)

The game is a 32-bit program (`AI.exe`, Steam 17 Feb 2015, `DYNAMIC_BASE` / ASLR enabled) and loads `xinput1_3.dll` from its own folder before Windows' copy. The hook is a DLL of that name. It passes every controller call straight to the real one, found by name (plus XInput 1.3 undocumented ordinals `@100–@103` only against a matching real XInput DLL).

- **One build only.** It compares the SHA-256 of `AI.exe` with the build it was written for (`dde66521798aae8c39ed4e7a3400f561fcecfff83619d1426b9e0cedf5819a90`) and verifies the non-relocated prologue bytes of all four sound-pipeline functions before patching anything.
- **Where it attaches — proven from `AI.exe`.** The first seven bytes of `MENACE_FIXED_UPDATE` (`+0x002fbeb0`) are replaced with a jump to the hook; the original seven run from a copy afterwards. Every other thread is stopped for that instant, and the patch is written atomically on the 8-byte-aligned target. All general registers, EFLAGS, and the full x87/SSE state (`fxsave`/`fxrstor`, keeping the game's x87 control word intact) are saved and restored around the hook's code.
  - Disassembly of the main AI simulation tick (`+0x003d4f30`) confirms that it returns early in menus, pause, and loading screens (`[+0x1358910]`, `[+0x135890c]`, `[+0x12f194c]->+0x4 & 0x179ff`), acquires the AI critical section (`+0x134a7ec`), calls `+0x00334690` → `+0x003342a0` → `MENACE_FIXED_UPDATE` (`+0x002fbeb0`), immediately afterwards calls Creative Assembly's own built-in console Kinect noise detector (`+0x00282d90`, `"NoiseTracking"`), and then immediately consumes queued sound messages via `+0x003c2450` before releasing the critical section.
  - Because `MENACE_FIXED_UPDATE` runs on the same thread, under the same lock, and in the same pre-consume phase as `+0x00282d90`, noises emitted from the hook are processed on that exact frame. (Note: `MENACE_FIXED_UPDATE` ticks only while a level with the alien is live; in human/android-only segments without an alien, the hook stays idle as `waiting for a level`.)
- **How `game_make_noise()` emits sound into `AI.exe`.** Every address is computed from `g_game_base + RVA`:
  - Reads `WorldServices = *(base + 0x012f0c88)`, `CharacterManager = *(world + 0x08)`, `AISoundDispatcher = *(world + 0x18)`, and `game_time = (float)(*(double*)(base + 0x012410a8))`.
  - Applies the exact same runtime guards as Creative Assembly's console noise detector (`+0x00282db6` / `+0x00282dc6`): aborts if `char_mgr[+0x9d5c] != 0`, `player_count == 0`, `players[0] == nullptr`, `player[+0x32c] == 4` (dead/disabled), or coordinates/time are non-finite.
  - Reads Ripley's world position from `player + 0x70` (`float[3]`) and 8-byte entity ID from `player + 0x54` (identical to `+0x0037a2f0`).
  - **Levels 1–3 (`HEARD_MOVEMENT`, `msg_type = 0`):** constructs a 60-byte `ExtSoundMessage` via `+0x000468b0` (`__thiscall`, `ret 0x1c`) and broadcasts it to `AISoundDispatcher` via `+0x000574d0` (`__thiscall`, `ret 0x08`, `replace_existing = 0`), which copies the message onto the dispatcher's allocator.
  - **Level 4 (`HEARD_COMBAT`, `msg_type = 1`):** constructs a 52-byte `BaseSoundMessage` via `+0x00046850` (`__thiscall`, `ret 0x14`) and broadcasts it via `+0x001772f0` (`__thiscall`, `ret 0x08`, `replace_existing = 0`), matching the exact gunshot/heavy-impact path (`+0x00178136`).
- **Loudness mapping** (calibrated against `DATA/CHR_INFO/ATTRIBUTES/THE_PLAYER.BML` footsteps `0.20–0.60`, `ALIEN.BML` hearing distance `50 m` + Real Xeno `+5 m`, and Creative Assembly's console Kinect values `0.75` and `1.00` at `+0x00282ef5` / `+0x00282eff`):
  - **1 (`soft`):** `HEARD_MOVEMENT`, `0.35f`, `flags = {1, 0, 0, 0, 0, 0}` — between a crouched (`0.20`) and walking (`~0.40`) footstep; `SndNodeNetwork` wall/door occluded; backstage alien ignores.
  - **2 (`talking`):** `HEARD_MOVEMENT`, `0.75f`, `flags = {1, 0, 0, 0, 0, 0}` — exact match to Creative Assembly's console Kinect level 1; wall/door occluded; backstage alien ignores.
  - **3 (`loud`):** `HEARD_MOVEMENT`, `1.00f`, `flags = {0, 0, 0, 0, 0, 0}` — exact match to Creative Assembly's console Kinect level 2, with `flags[0] = 0` so a backstage alien directly overhead in the vents can also hear it (still wall/door occluded with vent attenuation).
  - **4 (`shout`):** `HEARD_COMBAT`, `1.00f` — exact match to a gunshot/heavy impact (`Weapon_Sound_Sense`, `activation_scalar = 3.0`), bypasses `SndNodeNetwork` occlusion and pulls a backstage alien down from the vents.

### 11.5 Build status & remaining verification

1. **Compiled binaries (`2.0.0`):** both `hook/xinput1_3.dll` (32-bit, 67,584 B) and `listener/ClaudeIsListening.exe` (64-bit, 400,384 B) are compiled with MinGW-w64 GCC 16.2.0 (`-Wall`, zero warnings), statically linked against Windows system DLLs only, and verified against `listener/test/test_core.cpp` (71 checks), `hook/test/hosttest.cpp` (30 checks + 3-thread attach race), release SHA-256 guard smoke test, and generated x86 `__thiscall` assembly inspection.
2. **Installer integration:** `real_xeno.py` (`build_hook`) verifies the 32-bit PE header of `hook/xinput1_3.dll`, refuses to overwrite an existing foreign `xinput1_3.dll` without `--force`, supports `--no-hook`, and backs up / removes `xinput1_3.dll` cleanly on uninstall.
3. **Remaining — live in-game playtesting:** all RVAs, prologues, calling conventions, struct layouts, and loudness constants are verified directly against `AI.exe` and the game's `.BML` attribute tables, and the binaries pass all off-game tests on Windows, but the compiled DLL has not yet been loaded into a live `AI.exe` gameplay session to confirm runtime stability and tune the four loudness values (`0.35` / `0.75` / `1.00` / combat `1.00`) by feel.

