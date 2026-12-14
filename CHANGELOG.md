# Changelog

## 2.0.0 "Hush"

Full rename of the mod package to **Real Xeno** (Version `2.0.0`) across launchers, scripts, config, behaviour-tree fragments, backup directory, hook log, shared-memory object, and documentation, with both native binaries rebuilt and verified on Windows.

### Changed

- **Renamed files and launchers:** `Install Real Xeno.bat`, `Uninstall Real Xeno.bat`, `real_xeno.py`, `config/real_xeno.json`, `trees/REAL_XENO_*.xml`, `REAL_XENO_BACKUP`, `real_xeno_diagnostics.txt`, `real_xeno_hook.log`, and shared-memory name `Local\RealXeno.Noise.v2`.
- **Rebuilt native binaries (`2.0.0 "Hush"`):** both `hook/xinput1_3.dll` (32-bit) and `listener/ClaudeIsListening.exe` (64-bit) compiled cleanly with MinGW-w64 GCC 16.2.0 (`-Wall`, zero warnings) using `Local\RealXeno.Noise.v2` and `real_xeno_hook.log`.
- **Safe upgrade guard:** `real_xeno.py install` detects any pre-rename `CLAUDE_IS_SAFE_BACKUP` folder and prompts to uninstall it first so already-modded files are never backed up as vanilla.

## 2.0.0-alpha.7 "Hush"

First complete, ready-to-install build of **Hush**: compiles both native binaries with MinGW-w64 GCC 16.2.0 (`-Wall`, zero warnings) and ships them inside the package alongside full native Windows test verification.

### Added / Built

- **Compiled `hook/xinput1_3.dll` (32-bit x86, 67,584 bytes):** includes the `alpha.4`–`alpha.6` hook hardening and full `game_make_noise()` implementation (`HEARD_MOVEMENT` `0.35` / `0.75` / `1.00` + `HEARD_COMBAT` `1.00`). Statically linked against standard Windows system DLLs only (`bcrypt.dll`, `KERNEL32.dll`, `msvcrt.dll`), exports all 11 XInput ordinals (`@2–@8`, `@100–@103`). Automatically installed and backed up by `Install Real Xeno.bat`.
- **Compiled `listener/ClaudeIsListening.exe` (64-bit x64, 400,384 bytes):** rebuilt with all `alpha.4`–`alpha.7` DSP, speaker-guard, calibration, elevation-IPC, and UI fixes, reporting `2.0.0-alpha.7 "Hush"`. Statically linked against standard Windows system DLLs only.

### Tested on Windows

- **Listener DSP core (`listener/test/test_core.cpp`):** all loudness-core tests passed (71 `CHECK` assertions, including `BleedGuard`+`Floor`, rising-sound snap, and `Detector::reset()`).
- **Hook stand-in (`hook/test/hosttest.cpp`):** all 30 checks passed on Windows (real `xinput1_3.dll` pass-through, 1,000 detoured calls, GPR + SSE preservation, shared-memory handshake, loudest-wins, stale drop, future-clock tolerance), plus `--race` (3 concurrent threads, ~44M calls across hot-patch attach, zero crashes).
- **Release hook DLL smoke test:** verified `hook/xinput1_3.dll` loads cleanly, logs `2.0.0-alpha.7 "Hush" loaded`, and cleanly disables itself on a non-matching `AI.exe` SHA-256.
- **Generated x86 assembly & PE audit:** verified GCC 16.2.0 `__thiscall` register/stack layout for `game_make_noise()` matches `AI.exe` (`+0x000468b0`, `+0x000574d0`, `+0x00046850`, `+0x001772f0`), and `real_xeno.py install --dry-run` confirmed clean installation of `xinput1_3.dll` alongside `Real Xeno`.
- **Not yet tested:** live gameplay inside `AI.exe` (in-game loudness feel and runtime verification).

## 2.0.0-alpha.6 "Hush"

Implements `game_make_noise()` in `hook/src/game.cpp` using the exact sound-message pipeline reverse-engineered from `AI.exe` (Steam 17 Feb 2015, SHA-256 `dde66521...`) and Creative Assembly's built-in console Kinect noise detector (`+0x00282d90`). **Build & playtest still pending:** no C++ compiler was available on the build machine, so `hook/xinput1_3.dll` (`hook/build.sh`) and `listener/ClaudeIsListening.exe` (`listener/build.sh`) still need compiling with MinGW-w64 before live in-game testing.

### Added / Changed

- **Implemented `game_make_noise()` (`hook/src/game.cpp`):**
  - Verifies the non-relocated prologue bytes of all four sound-pipeline functions (`+0x000468b0`, `+0x000574d0` skipping ASLR-relocated SEH bytes `3..6`, `+0x00046850`, `+0x001772f0`) in `game_install()` before attaching the detour, and computes every address relative to `g_game_base` (ASLR-safe).
  - Applies the same runtime guards as Creative Assembly's console noise detector (`WorldServices` / `CharacterManager` / `AISoundDispatcher` non-null, `char_mgr[+0x9d5c] == 0`, `player_count > 0`, `player[+0x32c] != 4`, finite position & time).
  - Maps Hush levels `1..4` using verified `THE_PLAYER.BML` footstep (`0.20–0.60`), console Kinect (`0.75` / `1.00`), and combat-sound (`1.00`) values:
    - Level 1 (`soft`): `HEARD_MOVEMENT` (`0`), `0.35f`, `flags = {1, 0, 0, 0, 0, 0}` (quiet step, occluded, backstage ignores)
    - Level 2 (`talking`): `HEARD_MOVEMENT` (`0`), `0.75f`, `flags = {1, 0, 0, 0, 0, 0}` (exact CA Kinect level 1)
    - Level 3 (`loud`): `HEARD_MOVEMENT` (`0`), `1.00f`, `flags = {0, 0, 0, 0, 0, 0}` (exact CA Kinect level 2, audible to backstage alien overhead)
    - Level 4 (`shout`): `HEARD_COMBAT` (`1`), `1.00f` (exact gunshot/heavy-impact path, pulls backstage alien down from vents)
- **Proved attachment safety in `AI.exe` (`docs/DESIGN.md` 11.4):** traced the AI tick (`+0x003d4f30`) confirming menu/pause/loading guards, AI critical section (`+0x134a7ec`), `MENACE_FIXED_UPDATE` (`+0x002fbeb0`), console Kinect (`+0x00282d90`), and same-frame sound-message consumption (`+0x003c2450`).
- **Packaging hygiene:** removed stale `__pycache__` and `real_xeno_diagnostics.txt` from the package; synchronized version to `2.0.0-alpha.6 "Hush"`.

## 2.0.0-alpha.5 "Hush"

Follow-up adjustments from Claude Fable 5.2's review of the `alpha.4` changes, plus safe installer handling for `xinput1_3.dll` (ready for when the hook DLL ships). **Still an alpha:** `game_make_noise()` is not wired to `AI.exe` yet, and `listener/ClaudeIsListening.exe` must be rebuilt with MinGW-w64 (`listener/build.sh`) to include the `alpha.4`/`alpha.5` C++ fixes.

### Changed / Fixed

- **Removed `fninit` from `cis_detour_stub` (`hook/src/game.cpp`):** keeps the game's own x87 FPU control word intact for when `game_make_noise()` calls back into `AI.exe` (`fxsave`/`fxrstor` already preserves full FPU/SSE state).
- **Restored `BleedGuard`'s 60 s ring (`WINDOW = 3000` in `listener/src/noisecore.h`):** prevents long stretches of continuous speech from dragging up the 10th percentile and suppressing your voice.
- **Discord unsupported-OS backoff (`listener/src/listener.cpp`):** retries 3 times with backoff (2 s, 4 s) before stopping on unsupported-OS HRESULTs, avoiding false stops on a single transient error while still eliminating infinite Win10 flicker.
- **Safe `xinput1_3.dll` installer & uninstaller (`real_xeno.py`):**
  - Installs `hook/xinput1_3.dll` when shipped (verifying it is a valid 32-bit x86 PE DLL).
  - Refuses to overwrite an existing `xinput1_3.dll` from another tool unless `--force` is passed (backing it up into `REAL_XENO_BACKUP` and restoring it on uninstall), and adds `--no-hook` / `hush.install_hook` to opt out.
  - Fixes an edge case in `uninstall --force` for mod-created files with no original backup (`original_sha256: None`).

## 2.0.0-alpha.4 "Hush"

Fixes all 13 issues found in the code audit of `alpha.2` / `alpha.3` across `listener/src/` and `hook/src/`. **Still an alpha:** `game_make_noise()` is not wired to `AI.exe` yet, and `listener/ClaudeIsListening.exe` must be rebuilt with MinGW-w64 (`listener/build.sh`) to include the C++ fixes below.

### Fixed: detector and DSP (`listener/`)

- **`BleedGuard` no longer poisons `Floor` on speakers:** speaker-suppressed blocks are skipped by `Floor` instead of feeding `-200 dB` into its 5th-percentile ring, so steady fans stay ignored while playing on speakers.
- **No dropped rising sounds on hard suppression:** `Detector` now tracks withheld levels (`held_`) and emits them if a sound snaps abruptly to silence before a higher band finishes filling.
- **Faster physical speaker-knob adaptation:** `BleedGuard`'s sliding ring shortened from 60 s (`3000` blocks) to 15 s (`750` blocks).
- **Clean first-run calibration and exit:** `g_publish` is disabled during first-run calibration and `on_noise()` ignores unpublished events; `calibrate_source()` uses an interruptible console wait instead of raw `getchar()` so `Ctrl+C` and closing the window exit cleanly without hanging or continuing to Step 2.
- **No Windows 10 Discord retry thrash:** permanent OS-unsupported errors stop retrying instead of flashing `ST_STARTING` / `ST_ERROR` every 2 s.
- **Clean mute / unmute transitions:** `Detector` pauses while muted and calls `meter.reset()` + `det.reset()` on unmute (with a 300 ms beep settle).
- **Console sizing & wide UTF-8 names:** `draw()` uses visible window width (`srWindow`) and never clamps wider than the console; `fit()` counts CJK/emoji code points as 2 columns.
- **Session-relative `game used` counter:** `SharedOut` records the existing `hook_heard` baseline on restart so `"Sent 0, game used 0"` stays in sync.

### Fixed: hook and shared memory (`hook/`, `listener/src/shared.h`)

- **Atomic 64-bit accesses on 32-bit x86:** added `cis_load64`, `cis_load_u64`, and `cis_store_u64` in `shared.h` and applied them across `hook.cpp` and `listener.cpp`; `heartbeat_thread` uses signed age math.
- **Cross-elevation IPC:** `user_only_descriptor()` adds explicit `S:(ML;;NW;;;ME)` and `hook.cpp` opens the mapping with `FILE_MAP_READ | FILE_MAP_WRITE` instead of `FILE_MAP_ALL_ACCESS`.
- **No pinned stale mapping:** `open_shared()` closes `g_map` if `MapViewOfFile` or magic/version validation fails.
- **`DllMain` hygiene & memory:** moved log rotation and initial logging out of `DllMain` into `start_thread()`, closed all `CreateThread` handles, and replaced the permanent 1 MB static SHA-256 buffer with a freed 64 KB heap buffer.
- **XInput proxy:** thread-safe sentinel caching for missing exports, plus forwarding undocumented XInput 1.3 ordinals `@100–@103` (`XInputGetStateEx`, etc.) only against matching XInput versions.
- **Detour hardening:** `cis_detour_stub` executes `fninit` after `fxsave`; `freeze_others()` breaks early once a prologue conflict is found; `game_install_at()` uses an atomic 8-byte `InterlockedExchange64` store on 8-byte-aligned targets.

### Added

- Regression tests in `listener/test/test_core.cpp` for `BleedGuard`+`Floor`, rising-level hard-snap drop, `Detector::reset()`, and 15 s physical knob adaptation.

## 2.0.0-alpha.3 "Hush"

- Renamed the in-game difficulty menu entry from **Real Xeno** to **Real Xeno** (and updated `menu_description` to fit the new name, 67 characters).
- All behaviour trees, difficulty tuning, backup/uninstall IDs, and the prebuilt `listener/ClaudeIsListening.exe` binary (still reports `2.0.0-alpha.2` until rebuilt) are unchanged from `2.0.0-alpha.2`.

## 2.0.0-alpha.2 "Hush"

The detector and hook checked against the review of the other microphone build (1.3), point by point. Four of its findings applied here too and are fixed. **Still an alpha: the creature cannot hear you yet.** The difficulty mod is unchanged from 1.2.1.

### Fixed

- **A louder noise could be lost to a quieter one.** The microphone and Discord report on their own, and the game takes one noise per AI update. If a shout and then a soft sound arrived between two updates, the soft one replaced the shout. Now a noise the game has not taken yet is only replaced by a louder one. The hook tells the detector what it has taken.
- **A noise that never lets up was reported for ever.** A fan or a heater loud enough to count gave a noise every second for as long as it ran (300 in five minutes, on made-up audio). The detector now treats what the quietest twentieth of the last ten seconds reached as the room, and a sound has to stand 5 dB clear of it. A new steady noise stops counting after about ten seconds; talking over it still counts; speech itself never becomes "the room". `ignore_steady=0` in `listener.ini` turns this off.
- **Detector run as administrator, game not.** Windows would then have stopped the hook writing its side of the shared memory, and the two would never have linked, with nothing to say why. The memory is now opened to your user by name. Not tried with a real administrator window.
- **A muted microphone looked like a quiet room.** The screen now says the microphone is sending silence when it has for five seconds.
- **The README said the Discord part needs Windows 10 version 2004.** Microsoft documents it from build 20348, which means Windows 11. Corrected, in the README and in the program's own message.

### Changed

- The shared memory has a new layout and a new name, so a detector and a hook from different revisions do not link at all, instead of misreading each other.
- `docs/DESIGN.md` has a section on Hush.

### Tested

- Detector logic: 66 checks. Hook against a stand-in game: 30 checks, using the detector's own hand-over code. Mod: 42 tests.

## 2.0.0-alpha.1 "Hush"

The first revision with a name, and the first with parts that are programs, not only edits to the game's data. Branched from 1.2.1.

**An alpha: the creature cannot hear you yet.** The difficulty mod itself is exactly as in 1.2.1: the installer writes the same files, and its 42 tests pass.

### Added

- **`listener/ClaudeIsListening.exe`, the microphone and Discord detector.** Measures loudness against your own calibrated speaking voice and reports soft, talking, loud or shout. Ignores keyboard and mouse clicks. A speaker guard learns how much of the PC's sound reaches the microphone and ignores it, and learns again when you change the volume or switch between speakers and headphones. Mute key with a beep. `listener.ini` is written on first run with every setting explained. Measures only: no recording, no files of audio, no network code.
- **Source for the game hook** (`hook/`), which passes the detector's noises into the game through its controller library. It switches itself off on any copy of the game other than the one it was written for.
- **One revision across the package.** The installer, the detector and the hook all report `2.0.0-alpha.1 "Hush"`, and the build scripts refuse to build if they disagree.

### Not in this revision

- **The call that makes the game treat a noise as Ripley's.** Nothing reaches the creature until it exists.
- **The hook's program file, and installing it.** It has only been run against a stand-in for the game, so it stays out of the package.
- **Loudness matched to the game's own sounds.** The four levels are set against your voice; what each is worth in the game is still to be measured.

### Tested

- Detector logic: 50 checks. Hook against a stand-in game: 24 checks, plus attaching while other threads are running the function. Detector to hook with real Discord voices: 5 noises sent, 5 received.

## 1.2.1

Documentation only. The installer and the files it writes are unchanged.

- **The README now says plainly that the mod is active only on Real Xeno.** Its slot section described what carries over from the difficulty Real Xeno replaces, and read as if the mod also ran on Novice and Nightmare. It doesn't: the slot it takes stops being that difficulty, and the other four are untouched.
- **Novice's "generous pickups" claim was unverified when written.** The game's patch notes do credit Novice with more resources, but whether that survives the mod's change is an inference. It is now marked as unconfirmed, as are Nightmare's handicaps on the Nightmare slot.

## 1.2.0

The first version checked against a real install: `Check My Game.bat` was run on a real copy of the game and its report used to correct the mod. Still not run in the game itself.

### What the real files showed

- **Good news:** the game's files read correctly, all five places the mod adds to were found, the difficulty files have the layout assumed, and a full dry run passed every check.
- **1.1 was softer than Nightmare.** It built the creature's settings up from Hard and, after its own safety limits, ended below Nightmare on seven of them (sweep duration, both near-target minimums, both vent sweep distances, both vent attract times).
- **Vent attract time was skipped entirely.** 1.1 took it for an absolute time; in the real files it is added to the preset like the other settings.
- **The safety limits were stricter than the game.** Nightmare itself takes some presets below zero, which 1.1's guard refused to do.
- **One direction was wrong.** The menace "deemed time" goes up as the game gets harder. The installer already turned it round from the game's files; the config now says it outright.

### Changed

- **The creature starts from Nightmare's tuning**, then goes further. People and androids are still as on Hard, and the objective exclusion radii stay as on Hard.
- **Preset guard:** a value one of the game's own difficulties already uses is allowed. Anything further still has to leave every preset a working value.
- **Vent attract time** follows Nightmare and goes no further, because the Crew Expendable vent sequence depends on it.
- **Menu description shortened** to 70 characters, the length of the game's own longest. The installer warns if yours is longer.
- **Menu text matching is stricter.** A description entry must be the name entry's key plus one marker word. The looser 1.1 rule would also have matched achievement text on the Hard slot (which the installer refuses anyway).
- **Nightmare slot:** its description entry (`..._DIFF_DESC_EXPERT`) is now found.

### Fixed

- The difficulty index file was listed as if it were a sixth difficulty.
- A config written for 1.1 keeps 1.1's starting point, so its changes are not stacked on Nightmare's.

### Added

- `creature_start`, `creature_start_sections` and `creature_start_keep` in the config.
- The diagnostics report shows the game's difficulty index and, where a file's byte layout differs from the one the installer writes, where it differs.
- Tests on the real difficulty values and menu entries (42 tests in all).

## 1.1.0

A full review of 1.0. It found real bugs, so this is a fix release first and a tuning release second. Neither version has been run in the game yet.

### Fixed: behaviours that did not work as described

- **Hiding did not protect you.** The Watcher and Drop and Vanish checked the creature's own "hiding" flag, not the player's. They now use the node the game itself uses for this.
- **It's Behind You probably did nothing.** 1.0 armed the vent flank before the game's own roll, which then overwrote it. 1.1 adds a second roll directly after the game's roll, in both places the game makes it.
- **The drop chance may not have applied.** 1.0 used a percentage node on its own; the game only ever uses it inside a percentage selector. 1.1 uses the game's construct.
- **Drop and Vanish turned to face you**, which made being spotted close to certain. It now pauses without turning.
- **The Watcher cancelled the director's retreat order.** It no longer touches the withdraw state.
- **The Watcher ignored the vanilla response's own guards** (its delay timer and the attack ban). It now checks both.

### Fixed: difficulty file

- **Changes could break the game's special-purpose presets.** One difficulty file sits on top of all twelve alien-config presets. 1.0's changes could push a scripted close hold's 1 m vent sweep below zero, take a 5-second sweep to a negative number, and add to settings that some presets switch off with −1. Every change is now checked against every preset in your game before it is written.
- **The trap timer is left exactly as each preset sets it**, including "never" in the close scripted holds.
- **Settings Hard does not define are no longer treated as 0** when they are not modifiers, and sections your game does not have are no longer created.
- **Direction is read from the game.** Where the game's own files show which way is harder for a setting, the mod follows them.
- **A floor can no longer raise a value.**

### Fixed: installer

- **Wrong difficulty names.** 1.0 called Easy and Hard "Low" and "High", so the menu rename could only work on Novice.
- **1.0 recommended the Hard slot.** Medium and Easy are built on Hard, so that would have changed them too. Only Novice and Nightmare can be used now, and the installer checks the real inheritance chain.
- **False "game is running".** The check matched Microsoft Office's `ai.exe`. It now tests the game's own `AI.exe`.
- **Rewritten files lost their original byte layout.** Untouched parts of a file now stay byte for byte.
- **1.0 patched OpenCAGE's scratch copies** in `DATA/BEHAVIOR`, which the editor regenerates on every open. Removed; an upgrade from 1.0 cleans this up.

### Added

- **`Check My Game.bat`**: writes one report of what the mod finds in your game and what installing would do. Changes nothing.
- **Preset guard and Ceiling Trap timing report** in the install log.
- **Stricter pre-write checks**: enum values are checked per node and attribute, mod nodes may only take a fixed list of actions, and the patch is proven to be additions only.
- **Safer install and uninstall**: checksummed backups, rollback if a write fails, other tools' tree edits are kept, moving between slots without uninstalling, upgrade from 1.0 in place.
- **`retry_seconds`** for Drop and Vanish, and **`flank/chance_percent`** as an overall chance.
- **41 automated tests**, including a small behaviour-tree interpreter and 22 deliberate-mistake cases.

### Changed defaults

- Flank chance: about 60% overall (the game's own is 20%).
- Drop and Vanish: 40% per opportunity, 1.5 s pause, 60 s wait after a "no".
- Creature hearing: +5 m (was +3).
- Removed to protect presets: changes to the vent-phase timeout, vent sweep minimum distance, near-target minimum radius and trap timer. Sweep duration and vent sweep maximum distance changes halved.

## 1.0.0

First version.
