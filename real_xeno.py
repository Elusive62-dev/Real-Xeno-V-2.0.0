#!/usr/bin/env python3
"""
Real Xeno: a difficulty mod for Alien: Isolation.

    python real_xeno.py install   [--game DIR] [--slot NOVICE] [--intensity 1.0] [--dry-run]
    python real_xeno.py uninstall [--game DIR] [--force]
    python real_xeno.py status    [--game DIR]
    python real_xeno.py diagnose  [--game DIR] [--out FILE]
    python real_xeno.py selftest  [--game DIR]
    python real_xeno.py export-trees OUT_DIR [--game DIR]

Takes over one of the game's five difficulty slots (NOVICE by default), renames
it "Real Xeno" in the menu, and adds predator behaviours to the creature's
behaviour trees. Every new behaviour is gated on that slot, so the other four
difficulties play exactly as they do in the unmodded game.

Every file it changes is backed up first. 'uninstall' puts the originals back.
"""
from __future__ import annotations

import argparse
import copy
import datetime as _dt
import hashlib
import io
import json
import os
import re
import shutil
import sys
import tempfile
import xml.etree.ElementTree as ET
from contextlib import redirect_stdout
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "lib"))

import bml          # noqa: E402
import bt           # noqa: E402
import difficulty   # noqa: E402
import textdb       # noqa: E402

VERSION = "2.0.0"
REVISION_NAME = "Hush"  # the same revision as the detector and hook (listener/src/shared.h)
BACKUP_DIR = "REAL_XENO_BACKUP"
MANIFEST = "manifest.json"
DIR_REL = "DATA/BINARY_BEHAVIOR/_DIRECTORY_CONTENTS.BML"
DIFF_DIR = "DATA/DIFFICULTYSETTINGS"
TEXT_DIR = "DATA/TEXT"
HOOK_REL = "xinput1_3.dll"
HOOK_SRC = "hook/xinput1_3.dll"
EDITOR_SCRATCH = "data/behavior/"       # OpenCAGE's editor rewrites this folder every time it opens
EDITOR_MARKER = "DATA/BEHAVIOR/NOT_WRITTEN_TO_GAME.txt"

SLOTS = ["NOVICE", "EASY", "MEDIUM", "HARD", "IRON"]
# words that stand for each slot inside a text key
SLOT_TOKENS = {
    "NOVICE": ["NOVICE"],
    "EASY": ["EASY"],
    "MEDIUM": ["MEDIUM", "NORMAL"],
    "HARD": ["HARD"],
    "IRON": ["IRON", "NIGHTMARE"],
}

DEFAULTS = {
    "slot": "NOVICE",
    "intensity": 1.0,
    "menu_name": "Real Xeno",
    "menu_description": "",
    "base": "auto",
    # where the creature's own settings start: "base" (same file as everything else), "auto" (Nightmare when the
    # game has it) or a file name. A config written for an older version has no such key and keeps "base".
    "creature_start": "base",
    "creature_start_sections": ["Alien/AlienConfig"],
    "creature_start_keep": [],
    "follow_game_direction": True,
    "keep_sign": [],
    "difficulty_deltas": {},
    "floors": {},
    "slot_display_names": {"NOVICE": ["Novice"], "EASY": ["Easy"], "MEDIUM": ["Medium", "Normal"],
                           "HARD": ["Hard"], "IRON": ["Nightmare"]},
    "behaviour": {
        "watcher": {"enabled": True, "min_distance_m": 6, "max_distance_m": 16, "break_distance_m": 3,
                    "stare_seconds": 2.5, "creep_stop_distance_m": 4, "second_stare_seconds": 1.5,
                    "cooldown_seconds": 45},
        "drop_and_vanish": {"enabled": True, "min_distance_m": 5, "max_distance_m": 14, "pause_seconds": 1.5,
                            "chance_percent": 40, "retry_seconds": 60, "cooldown_seconds": 150},
        "ceiling_trap": {"enabled": True},
        "flank": {"enabled": True, "chance_percent": 60},
    },
    "hush": {"install_hook": True},
}
VENT_RETRY_SECONDS = 8      # how long Drop and Vanish waits before looking for a usable vent again
MAX_FLANK_PERCENT = 95


# ---------------------------------------------------------------------------
# small utilities
# ---------------------------------------------------------------------------

def say(msg: str = "") -> None:
    print(msg, flush=True)


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def ci_path(root: Path, rel: str) -> Path:
    """Resolve a relative path case-insensitively (Windows is anyway; Linux test rigs are not)."""
    cur = root
    for part in Path(rel).parts:
        cand = cur / part
        if not cand.exists() and cur.is_dir():
            for c in cur.iterdir():
                if c.name.lower() == part.lower():
                    cand = c
                    break
        cur = cand
    return cur


def rel_of(game: Path, p: Path) -> str:
    return p.relative_to(game).as_posix()


def atomic_write(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".cis_", dir=str(path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        os.replace(tmp, path)
    except BaseException:
        if os.path.exists(tmp):
            os.remove(tmp)
        raise


def tree_xml_bytes(behavior: ET.Element) -> bytes:
    """One <Behavior> as a stand-alone XML file, laid out like OpenCAGE's editor writes them."""
    b = copy.deepcopy(behavior)
    ET.indent(b, space="  ")
    body = ET.tostring(b, encoding="unicode")
    text = '<?xml version="1.0" encoding="utf-8"?>\r\n' + body.replace("\n", "\r\n") + "\r\n"
    return b"\xef\xbb\xbf" + text.encode("utf-8")


def exe_in_use(exe: Path) -> bool:
    """True if a running process has this exact exe file loaded.

    Asking Windows for a process called AI.exe is not enough: Microsoft Office runs its own ai.exe.
    A loaded exe cannot be opened for writing (a sharing violation), which is specific to this file.
    The open changes nothing."""
    if os.name != "nt" or not exe.is_file():
        return False
    try:
        import ctypes
        from ctypes import wintypes
        k32 = ctypes.WinDLL("kernel32", use_last_error=True)
        k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                    wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
        k32.CreateFileW.restype = wintypes.HANDLE
        k32.CloseHandle.argtypes = [wintypes.HANDLE]
        # GENERIC_WRITE, share read+delete, OPEN_EXISTING
        h = k32.CreateFileW(str(exe), 0x40000000, 0x1 | 0x4, None, 3, 0x80, None)
        if h is None or h == wintypes.HANDLE(-1).value:
            return ctypes.get_last_error() == 32          # ERROR_SHARING_VIOLATION
        k32.CloseHandle(h)
        return False
    except Exception:                                      # noqa: BLE001 - a failed check must never block an install
        return False


def game_is_running(game: Path) -> bool:
    return exe_in_use(ci_path(game, "AI.exe"))


# ---------------------------------------------------------------------------
# game discovery
# ---------------------------------------------------------------------------

def steam_libraries() -> List[Path]:
    libs: List[Path] = []
    roots: List[Path] = []
    try:
        import winreg  # type: ignore
        for hive, key in ((winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam"),
                          (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam")):
            try:
                with winreg.OpenKey(hive, key) as k:
                    for val in ("SteamPath", "InstallPath"):
                        try:
                            roots.append(Path(winreg.QueryValueEx(k, val)[0]))
                        except OSError:
                            pass
            except OSError:
                pass
    except ImportError:
        roots.append(Path.home() / ".steam" / "steam")
    for r in roots:
        libs.append(r)
        vdf = r / "steamapps" / "libraryfolders.vdf"
        if vdf.exists():
            for m in re.finditer(r'"path"\s+"([^"]+)"', vdf.read_text(encoding="utf-8", errors="ignore")):
                libs.append(Path(m.group(1).replace("\\\\", "\\")))
    seen, unique = set(), []
    for lib in libs:                       # the registry and the library file name the same folders several times
        key = os.path.normcase(os.path.normpath(str(lib)))
        if key not in seen:
            seen.add(key)
            unique.append(lib)
    return unique


def looks_like_game(c: Path) -> bool:
    return (c / "DATA").is_dir() and ci_path(c, DIR_REL).is_file()


def find_game(explicit: Optional[str]) -> Path:
    cands: List[Path] = []
    if explicit:
        cands.append(Path(explicit))
    else:
        cands.append(Path.cwd())
        for lib in steam_libraries():
            cands.append(lib / "steamapps" / "common" / "Alien Isolation")
        for drive in "CDEFGH":
            cands += [Path(f"{drive}:/GOG Games/Alien Isolation"),
                      Path(f"{drive}:/Program Files/Epic Games/AlienIsolation"),
                      Path(f"{drive}:/Games/Alien Isolation")]
    for c in cands:
        try:
            if looks_like_game(c):
                return c.resolve()
        except OSError:
            continue
    if explicit:
        raise SystemExit(f"'{explicit}' does not look like an Alien: Isolation install "
                         f"(no {DIR_REL} inside it).")
    raise SystemExit("Could not find Alien: Isolation. Run again with --game \"<install folder>\".")


# ---------------------------------------------------------------------------
# what the mod has installed, and the originals it kept
# ---------------------------------------------------------------------------

class Store:
    """The backup folder inside the game: a manifest plus the original of every file the mod changed."""

    def __init__(self, game: Path):
        self.game = game
        self.dir = game / BACKUP_DIR
        self.manifest: Optional[dict] = None
        p = self.dir / MANIFEST
        if p.exists():
            try:
                self.manifest = json.loads(p.read_text(encoding="utf-8"))
            except (OSError, ValueError):
                raise SystemExit(f"{p} can't be read. Restore the game with Steam's 'Verify integrity of game "
                                 f"files', delete the {BACKUP_DIR} folder, then install again.")

    def entries(self) -> List[dict]:
        return list((self.manifest or {}).get("files", []))

    def entry(self, rel: str) -> Optional[dict]:
        for f in self.entries():
            if f["path"].lower() == rel.lower():
                return f
        return None

    def current(self, rel: str) -> Optional[bytes]:
        p = ci_path(self.game, rel)
        return p.read_bytes() if p.is_file() else None

    def state(self, rel: str) -> str:
        """untracked / written (as the mod left it) / original / changed (by something else) / missing"""
        e = self.entry(rel)
        cur = self.current(rel)
        if e is None:
            return "untracked" if cur is not None else "missing"
        if cur is None:
            return "missing"
        h = sha256(cur)
        if h == e.get("written_sha256"):
            return "written"
        if e.get("original_sha256") and h == e["original_sha256"]:
            return "original"
        return "changed"

    def backup(self, rel: str) -> bytes:
        e = self.entry(rel)
        p = self.dir / e["backup"]
        data = p.read_bytes() if p.is_file() else None
        if data is None or sha256(data) != e.get("original_sha256"):
            raise SystemExit(f"The backup of {rel} is missing or damaged. Restore the game with Steam's 'Verify "
                             f"integrity of game files', delete the {BACKUP_DIR} folder, then install again.")
        return data

    def vanilla(self, rel: str, force: bool) -> bytes:
        """The unmodded contents of a difficulty or text file."""
        st = self.state(rel)
        if st in ("untracked", "original"):
            return self.current(rel)
        if st in ("written", "missing") and self.entry(rel) is not None:
            return self.backup(rel)
        if st == "changed" and force:
            return self.backup(rel)
        if st == "changed":
            raise SystemExit(f"{rel} has been changed by something else since Real Xeno was installed "
                             f"(another mod, or a game update). Run again with --force to rebuild it from the "
                             f"original the mod backed up, which drops that other change.")
        raise SystemExit(f"{rel} is missing from the game.")

    def behaviour_source(self) -> Tuple[bytes, str]:
        """The behaviour directory to patch, and where it came from: 'game', 'backup' or 'edited'.

        If another tool has edited the file since the mod's backup was taken, the file as it is now is
        the starting point (the mod's old nodes are stripped out of it), so those edits are kept."""
        st = self.state(DIR_REL)
        e = self.entry(DIR_REL)
        if st == "missing":
            raise SystemExit(f"{DIR_REL} is missing. Verify the game files in Steam.")
        if st in ("untracked", "original"):
            return self.current(DIR_REL), "game"
        if st == "written" and e.get("built_from") != "edited":
            return self.backup(DIR_REL), "backup"
        return self.current(DIR_REL), "edited"


# ---------------------------------------------------------------------------
# configuration
# ---------------------------------------------------------------------------

def merge_config(user: dict) -> Tuple[dict, List[str]]:
    notes: List[str] = []

    def merge(base, over, path=""):
        out = copy.deepcopy(base)
        for k, v in over.items():
            if k.startswith("_"):
                continue
            if k not in base and path not in ("difficulty_deltas", "floors", "slot_display_names") \
               and not path.startswith("difficulty_deltas"):
                notes.append(f"config: '{(path + '/' + k).lstrip('/')}' is not a setting this version uses: ignored")
                continue
            if isinstance(v, dict) and isinstance(base.get(k), dict):
                out[k] = merge(base[k], v, (path + "/" + k).lstrip("/"))
            else:
                out[k] = v
        return out
    cfg = merge(DEFAULTS, user)
    names = cfg["slot_display_names"]
    for s in SLOTS:                       # v1.0 configs held one name per slot
        v = names.get(s, DEFAULTS["slot_display_names"][s])
        names[s] = [v] if isinstance(v, str) else list(v)
    return cfg, notes


def check_config(cfg: dict, slot: str, intensity: float) -> List[str]:
    bad: List[str] = []

    def num(section: str, key: str, lo: float, hi: float) -> float:
        v = cfg["behaviour"][section].get(key)
        if not isinstance(v, (int, float)) or isinstance(v, bool) or not lo <= v <= hi:
            bad.append(f"behaviour/{section}/{key} must be a number from {lo} to {hi} (it is {v!r})")
            return lo
        return float(v)

    if slot not in SLOTS:
        bad.append(f"slot must be one of {', '.join(SLOTS)}")
    if not 0.25 <= intensity <= 2.0:
        bad.append(f"intensity must be from 0.25 to 2.0 (it is {intensity})")
    name = cfg["menu_name"]
    if not isinstance(name, str) or not 1 <= len(name.strip()) <= 32 or re.search(r"[{}\[\]\r\n]", name):
        bad.append("menu_name must be 1 to 32 characters with no brackets, braces or line breaks")
    if re.search(r"[{}\r\n]", str(cfg["menu_description"])):
        bad.append("menu_description may not contain braces or line breaks")
    if str(cfg["base"]).upper() not in ("AUTO", "HARD", "IRON"):
        bad.append("base must be auto, HARD or IRON")
    if str(cfg["creature_start"]).upper() not in ("BASE", "AUTO", "HARD", "IRON"):
        bad.append("creature_start must be base, auto, HARD or IRON")
    for name in ("creature_start_keep", "creature_start_sections"):
        if not isinstance(cfg[name], list) or not all(isinstance(x, str) and x for x in cfg[name]):
            bad.append(f"{name} must be a list of names")

    brk = num("watcher", "break_distance_m", 1, 10)
    stop = num("watcher", "creep_stop_distance_m", 1, 20)
    lo = num("watcher", "min_distance_m", 2, 30)
    hi = num("watcher", "max_distance_m", 4, 40)
    if not brk < stop < lo < hi:
        bad.append("watcher distances must run break_distance < creep_stop_distance < min_distance < max_distance")
    num("watcher", "stare_seconds", 0.2, 10)
    num("watcher", "second_stare_seconds", 0.2, 10)
    num("watcher", "cooldown_seconds", 5, 3600)
    dlo = num("drop_and_vanish", "min_distance_m", 2, 30)
    dhi = num("drop_and_vanish", "max_distance_m", 4, 40)
    if not dlo < dhi:
        bad.append("drop_and_vanish min_distance must be less than max_distance")
    num("drop_and_vanish", "pause_seconds", 0.2, 10)
    num("drop_and_vanish", "chance_percent", 1, 99)
    num("drop_and_vanish", "retry_seconds", 10, 3600)
    num("drop_and_vanish", "cooldown_seconds", 10, 3600)
    num("flank", "chance_percent", 0, MAX_FLANK_PERCENT)
    for path, values in cfg["difficulty_deltas"].items():
        if not isinstance(values, dict):
            bad.append(f"difficulty_deltas/{path} must be a group of settings")
    return bad


def fragment_maker(cfg: dict, intensity: float, gate: str, vocab: bt.Vocabulary,
                   log: List[str]) -> bt.FragmentMaker:
    """Turns the config into rendered, localised fragments for the patcher."""
    behaviour = cfg["behaviour"]

    def scaled_time(seconds: float) -> str:
        return bt.fmt(round(seconds / intensity, 1))

    def make(ins: bt.Insertion, anchor: bt.Anchor) -> Optional[ET.Element]:
        b = behaviour[ins.key]
        if not b.get("enabled", True):
            return None
        params: Dict[str, str] = {"DIFFICULTY": gate}
        if ins.key == "watcher":
            params.update(
                WATCH_MIN_DIST=bt.fmt(b["min_distance_m"]), WATCH_MAX_DIST=bt.fmt(b["max_distance_m"]),
                WATCH_BREAK_DIST=bt.fmt(b["break_distance_m"]), WATCH_LOS_DIST=bt.fmt(b["max_distance_m"] + 4),
                WATCH_STARE=bt.fmt(b["stare_seconds"]), WATCH_CREEP_STOP=bt.fmt(b["creep_stop_distance_m"]),
                WATCH_STARE_2=bt.fmt(b["second_stare_seconds"]), WATCH_COOLDOWN=scaled_time(b["cooldown_seconds"]))
            fname = "REAL_XENO_WATCHER.xml"
        elif ins.key == "drop_and_vanish":
            chance = int(min(99, max(1, bt.half_up(b["chance_percent"] * intensity))))
            params.update(
                DROP_MIN_DIST=bt.fmt(b["min_distance_m"]), DROP_MAX_DIST=bt.fmt(b["max_distance_m"]),
                DROP_PAUSE=bt.fmt(b["pause_seconds"]), DROP_CHANCE=str(chance), DROP_NOT_CHANCE=str(100 - chance),
                DROP_RETRY=scaled_time(b["retry_seconds"]), DROP_VENT_RETRY=str(VENT_RETRY_SECONDS),
                DROP_COOLDOWN=scaled_time(b["cooldown_seconds"]))
            fname = "REAL_XENO_DROP_AND_VANISH.xml"
        elif ins.key == "ceiling_trap":
            fname = "REAL_XENO_CEILING_TRAP.xml"
        elif ins.key == "flank":
            vanilla = int(anchor.info["vanilla_chance"])
            overall = min(MAX_FLANK_PERCENT, b["chance_percent"] * intensity)
            extra = bt.flank_extra_percent(overall, vanilla)
            if extra is None:
                log.append(f"{ins.tree}: flank chance {bt.fmt(overall)}% is not above the game's own "
                           f"{vanilla}%, so nothing is added here")
                return None
            reached = vanilla + (100 - vanilla) * extra / 100.0
            ability = str(anchor.info["ability"])
            params.update(
                FLANK_NAME=bt.PREFIX + ins.slot.upper(), FLANK_ABILITY=vocab.resolve("AlienAction", ability),
                FLANK_EXTRA=str(extra), FLANK_NOT_EXTRA=str(100 - extra),
                FLANK_VANILLA=str(vanilla), FLANK_OVERALL=str(bt.half_up(reached)))
            log.append(f"{ins.tree}: the game rolls {vanilla}% for this flank; a second roll of {extra}% "
                       f"brings it to about {bt.half_up(reached)}%")
            fname = "REAL_XENO_FLANK.xml"
        else:
            raise bt.PatchError(f"no fragment for '{ins.key}'")
        frag = bt.render_fragment(HERE / "trees" / fname, params)
        bt.localise(frag, vocab)
        return frag
    return make


# ---------------------------------------------------------------------------
# the three parts of the mod. Each returns ({relative path: new bytes}, log, facts)
# ---------------------------------------------------------------------------

class Job:
    def __init__(self, game: Path, cfg: dict, slot: str, intensity: float, store: Store, force: bool,
                 gate_override: Optional[str] = None, text_keys: Optional[List[str]] = None,
                 no_hook: bool = False):
        self.game, self.cfg, self.slot, self.intensity = game, cfg, slot, intensity
        self.store, self.force = store, force
        self.gate_override, self.text_keys, self.no_hook = gate_override, text_keys or [], no_hook


def roundtrip(raw: bytes) -> Tuple[bool, bool]:
    """(reads back with identical content, re-encodes byte-for-byte) for a BML file."""
    doc, decl, origin = bml.load_bytes(raw)
    again = bml.dump_bytes(doc, decl, origin)
    same = bml.element_signature(bml.load_bytes(again)[0]) == bml.element_signature(doc)
    return same, again == raw


def build_behaviour(job: Job) -> Tuple[Dict[str, bytes], List[str], dict]:
    log: List[str] = []
    raw, source = job.store.behaviour_source()
    try:
        same, _ = roundtrip(raw)
    except bml.BMLError as e:
        raise SystemExit(f"{DIR_REL} could not be read ({e}). Nothing was written.")
    if not same:
        raise SystemExit(f"{DIR_REL} does not read back exactly. Nothing was written.")

    doc, decl, origin = bml.load_bytes(raw)
    try:
        files_before = bt.dir_files(doc)
        trees = bt.dir_trees(doc)
        log += bt.strip_all(trees)
        if source == "edited":
            log.append("this file has been edited by another tool since the mod's backup was taken: "
                       "those edits are kept, and uninstalling will take the mod's nodes out rather than "
                       "restoring the backup")
        before = {name: bt.signature(tree) for name, tree in trees.items()}
        vocab = bt.Vocabulary(trees)

        gate = vocab.resolve("Difficulty", job.slot)
        if job.gate_override:
            if not bt.ENUM_RE.match(job.gate_override) or bt.enum_name(job.gate_override) != job.slot:
                raise SystemExit(f"--difficulty-enum must look like {job.slot}:<number>")
            gate = job.gate_override
            vocab.enum_by_attr.setdefault("Difficulty", {})[job.slot] = gate
            log.append(f"difficulty check set by --difficulty-enum: {gate}")
        elif job.slot in vocab.enum_by_attr.get("Difficulty", {}):
            log.append(f"difficulty check written the way the game's own trees write it: {gate}")

        log += bt.patch_trees(trees, fragment_maker(job.cfg, job.intensity, gate, vocab, log))
        problems = bt.validate(trees, vocab, gate)
        problems += bt.additions_only(before, files_before, trees, bt.dir_files(doc))
    except bt.PatchError as e:
        raise SystemExit(f"The creature's behaviour trees are not laid out the way this mod expects:\n  {e}\n"
                         f"Another behaviour mod may have changed them. Nothing was written.")
    if problems:
        raise SystemExit("Behaviour tree checks failed, nothing was written:\n  " + "\n  ".join(problems))

    new = bml.dump_bytes(doc, decl, origin)
    if bml.element_signature(bml.load_bytes(new)[0]) != bml.element_signature(doc):
        raise SystemExit("Internal error: the patched behaviour directory does not read back as written. "
                         "Nothing was written.")
    added = bt.summary(trees)
    count = sum(len(v) for v in added.values())
    log.append(f"behaviour directory: {len(raw):,} -> {len(new):,} bytes, {count} insertions in "
               f"{len(added)} of {len(trees)} trees, every vanilla node unchanged, all checks passed")
    if ci_path(job.game, EDITOR_MARKER).is_file():
        log.append("WARNING: OpenCAGE's behaviour tree editor has unsaved trees waiting in DATA/BEHAVIOR. If you "
                   "choose to keep them next time it opens and then save, the mod's nodes will be overwritten: "
                   "run this installer again afterwards.")
    return {rel_of(job.game, ci_path(job.game, DIR_REL)): new}, log, {"built_from": source, "insertions": count}


def difficulty_files(game: Path) -> Dict[str, Path]:
    folder = ci_path(game, DIFF_DIR)
    if not folder.is_dir():
        raise SystemExit(f"{DIFF_DIR} not found.")
    # only the five difficulty files: the folder also holds an index (DIFFICULTYSETTINGS.BML)
    return {p.stem.upper(): p for p in sorted(folder.iterdir())
            if p.suffix.lower() == ".bml" and p.stem.upper() in SLOTS}


def difficulty_index(game: Path) -> List[Tuple[str, str]]:
    """(ID, name) rows of the game's difficulty index, in file order. Empty if it can't be read."""
    path = ci_path(game, DIFF_DIR + "/DIFFICULTYSETTINGS.BML")
    try:
        doc = bml.load_bytes(path.read_bytes())[0]
    except (OSError, bml.BMLError):
        return []
    return [((row.findtext("ID") or "?").strip(), (row.findtext("Name") or "?").strip())
            for row in doc.iter("DifficultySetting")]


def difficulty_loader(job: Job, files: Dict[str, Path]) -> Tuple[difficulty.Loader, Dict[str, tuple]]:
    cache: Dict[str, Optional[ET.Element]] = {}
    extras: Dict[str, tuple] = {}

    def load(name: str) -> Optional[ET.Element]:
        key = name.upper()
        if key not in cache:
            cache[key] = None
            if key in files:
                data = job.store.vanilla(rel_of(job.game, files[key]), job.force)
                try:
                    doc, decl, origin = bml.load_bytes(data)
                except bml.BMLError as e:
                    raise SystemExit(f"{files[key].name} could not be read ({e}). Nothing was written.")
                cache[key] = doc
                extras[key] = (decl, origin)
        return cache[key]
    return load, extras


PRESET_DIR = "DATA/ALIENCONFIGS"
ALIEN_SECTION = "Alien/AlienConfig"
KILLTRAP_KEY = "backstage_area_sweep_killtrap_time_modifier"
ROLE_TIMEOUT_KEY = "backstage_area_sweep_role_timeout_modifier"


def alien_presets(game: Path) -> Tuple[Optional[difficulty.Presets], str]:
    """The game's alien-config presets as a table, or (None, why not). Read only; the mod never writes them."""
    folder = ci_path(game, PRESET_DIR)
    if not folder.is_dir():
        return None, f"{PRESET_DIR} not found"
    docs: Dict[str, ET.Element] = {}
    for p in sorted(folder.iterdir()):
        if p.suffix.lower() != ".bml":
            continue
        try:
            docs[p.stem] = bml.load_bytes(p.read_bytes())[0]
        except (bml.BMLError, OSError) as e:
            return None, f"{p.name} could not be read ({e})"
    table = difficulty.preset_table(docs)
    if not table:
        return None, f"no presets found in {PRESET_DIR}"
    return table, f"{len({p for v in table.values() for p in v})} presets"


def build_difficulty(job: Job) -> Tuple[Dict[str, bytes], List[str], dict]:
    files = difficulty_files(job.game)
    slot = job.slot
    base = str(job.cfg["base"]).upper()
    if base == "AUTO":
        base = "IRON" if slot == "IRON" else "HARD"
    for need in {slot, base, "HARD"}:
        if need not in files:
            raise SystemExit(f"Expected {need}.BML in {DIFF_DIR} (found: {', '.join(sorted(files))}).")
    load, extras = difficulty_loader(job, files)

    deps = difficulty.dependants(slot, list(files), load)
    if deps:
        nice = ", ".join(difficulty.NICE.get(d, d) for d in deps)
        raise SystemExit(f"The {difficulty.NICE[slot]} slot can't be used: the game builds {nice} on top of it, so "
                         f"replacing it would change {'that difficulty' if len(deps) == 1 else 'those difficulties'} "
                         f"too. Use NOVICE or IRON (Nightmare).")
    if slot in difficulty.chain(base, load)[1:]:
        raise SystemExit(f"{base} is itself built on {slot}, so it can't be the starting point for that slot.")

    presets, preset_note = alien_presets(job.game)
    trap_on = bool(job.cfg["behaviour"]["ceiling_trap"].get("enabled", True))
    pins = {}
    if trap_on:
        # The trap timer only matters once the mod switches the trap branch on, so the shipped game never
        # exercised a modifier on it. Zero means every preset's own timing, "never" included, applies as authored.
        pins = {ALIEN_SECTION: {KILLTRAP_KEY: (0.0, "each preset's own trap timing, and its 'never', applies as authored")}}
    start = str(job.cfg["creature_start"]).upper()
    if start == "AUTO":
        start = "IRON" if "IRON" in files else base
    if start == "BASE" or start not in files or slot in difficulty.chain(start, load):
        start = base
    doc, dlog, stats = difficulty.build(base, load, files, job.cfg["difficulty_deltas"], job.intensity,
                                        job.cfg["floors"], bool(job.cfg["follow_game_direction"]),
                                        set(job.cfg["keep_sign"]), presets, pins,
                                        {sec: start for sec in job.cfg["creature_start_sections"]},
                                        job.cfg["creature_start_keep"])
    # A copy of the root file would be a second root. The shipped pattern for a full file is Nightmare's:
    # it names Hard as its template and states its values. Every value here is stated, so nothing changes
    # in what the file says, only in how closely it follows what the game is known to load.
    tmpl = doc.find("Template_Name")
    if tmpl is not None and not (tmpl.text or "").strip() and not difficulty.template_name(load(base)):
        tmpl.text = base
    load(slot)
    decl = extras[slot][0]                     # keep the slot file's own XML declaration
    origin = extras[base][1]                   # ...and the base file's layout for everything copied from it
    # the copy made inside build() holds new elements, so map them back to the base's by position
    origin = _carry_origin(load(base), doc, origin)
    data = bml.dump_bytes(doc, decl, origin)
    if bml.element_signature(bml.load_bytes(data)[0]) != bml.element_signature(doc):
        raise SystemExit("Internal error: the new difficulty file does not read back as written. Nothing was written.")

    order = " -> ".join(difficulty.NICE.get(n, n) for n in difficulty.chain(base, load))
    head = [f"{slot}.BML rebuilt from {difficulty.NICE.get(base, base)} (inherits: {order}); "
            + (f"{stats['started']} creature settings taken from {difficulty.NICE.get(start, start)}, " if start != base else "")
            + f"{stats['changed']} settings changed, {stats['skipped']} left alone"]
    if stats["flipped"]:
        head.append(f"NOTE: {stats['flipped']} setting(s) were pointed the other way to match how the game's own "
                    f"files make things harder. They are marked below.")
    if stats["changed"] and stats["found"] == 0:
        head.append("WARNING: none of these settings has a value in the game's files, so every change starts from 0. "
                    "The file's layout may differ from what OpenCAGE's difficulty editor expects. Run "
                    "'diagnose' and check the difficulty section before relying on this.")
    tail: List[str] = []
    if presets is None:
        head.append(f"WARNING: the changes could not be checked against the game's alien-config presets ({preset_note}).")
    else:
        head.append(f"every change checked against the game's {preset_note}"
                    + (f"; {stats['limited']} held back to protect a preset (marked below)" if stats["limited"] else ""))
        if trap_on:
            sec = difficulty.find_path(doc, ALIEN_SECTION)
            def final(key: str) -> float:
                el = sec.find(key) if sec is not None else None
                try:
                    return float(el.text) if el is not None and el.text else (difficulty.value(base, ALIEN_SECTION, key, load) or 0.0)
                except ValueError:
                    return 0.0
            window = difficulty.trap_window(presets, final(ROLE_TIMEOUT_KEY), final(KILLTRAP_KEY))
            if window:
                tail.append("Ceiling Trap, by alien-config preset (the level scripts choose the preset):")
                tail += ["  " + w for w in window]
    return {rel_of(job.game, files[slot]): data}, head + ["  " + line for line in dlog] + tail, stats


def _carry_origin(base: ET.Element, clone: ET.Element, origin: bml.Origin) -> bml.Origin:
    """Give a deep copy of a document the original nodes of the document it was copied from."""
    out: bml.Origin = {}

    def walk(a: ET.Element, b: ET.Element) -> None:
        src = origin.get(id(a))
        if src is not None:
            out[id(b)] = src
        for x, y in zip(list(a), list(b)):     # build() only appends, so shared children line up
            if x.tag == y.tag:
                walk(x, y)
    walk(base, clone)
    return out


def english_entries(job: Job) -> Tuple[Optional[Path], List[Tuple[str, str]]]:
    root = ci_path(job.game, TEXT_DIR)
    eng = next((d for d in sorted(root.iterdir()) if d.is_dir() and d.name.upper() == "ENGLISH"), None) \
        if root.is_dir() else None
    entries: List[Tuple[str, str]] = []
    if eng is not None:
        for p in sorted(eng.iterdir()):
            if p.suffix.lower() == ".txt":
                text, _, _ = textdb.decode(job.store.vanilla(rel_of(job.game, p), job.force))
                entries += [(e.key, e.value) for e in textdb.parse(text)]
    return eng, entries


def build_text(job: Job) -> Tuple[Dict[str, bytes], List[str], dict]:
    out: Dict[str, bytes] = {}
    log: List[str] = []
    cfg, slot = job.cfg, job.slot
    eng, entries = english_entries(job)
    shown = " / ".join(cfg["slot_display_names"][slot])
    if eng is None:
        return out, [f"{TEXT_DIR}/ENGLISH not found: the slot keeps the name {shown} in the menu."], {"renamed": 0}

    name_keys, desc_keys, notes = textdb.find_menu_keys(entries, slot, SLOT_TOKENS, cfg["slot_display_names"])
    log += notes
    if job.text_keys:
        known = {k.upper(): k for k, _ in entries}
        missing = [k for k in job.text_keys if k.upper() not in known]
        if missing:
            raise SystemExit(f"--text-key: no such entry in {TEXT_DIR}/ENGLISH: {', '.join(missing)}")
        name_keys = {known[k.upper()] for k in job.text_keys}
        desc_keys = {k for k in desc_keys if any(k.upper().startswith(n.upper()) for n in name_keys)}
    if not name_keys:
        return out, log + [
            f"Could not find the menu entry that reads \"{shown}\" in {TEXT_DIR}/ENGLISH, so the slot keeps that "
            f"name in the menu. Everything else still works on that slot. Run 'diagnose' to list the candidates, "
            f"then install again with --text-key <KEY>."], {"renamed": 0}

    if desc_keys and cfg["menu_description"]:
        # the menu has room for what the game's own descriptions need, and no promise of more
        theirs = dict(entries)
        own = [len(theirs[k].strip()) for s in SLOTS
               for k in textdb.find_menu_keys(entries, s, SLOT_TOKENS, cfg["slot_display_names"])[1] if k in theirs]
        if own and len(cfg["menu_description"]) > max(own):
            log.append(f"NOTE: menu_description is {len(cfg['menu_description'])} characters; the game's own "
                       f"descriptions are {max(own)} at most, so it may not fit the menu.")

    for lang in sorted(ci_path(job.game, TEXT_DIR).iterdir()):
        if not lang.is_dir():
            continue
        for p in sorted(lang.iterdir()):
            if p.suffix.lower() != ".txt":
                continue
            rel = rel_of(job.game, p)
            text, codec, bom = textdb.decode(job.store.vanilla(rel, job.force))
            changes = {k: cfg["menu_name"] for k in name_keys}
            if lang.name.upper() == "ENGLISH" and cfg["menu_description"]:
                changes.update({k: cfg["menu_description"] for k in desc_keys})
            new, changed = textdb.replace_values(text, changes)
            if changed:
                try:
                    out[rel] = textdb.encode(new, codec, bom)
                except UnicodeEncodeError:
                    log.append(f"{rel}: skipped (the new text can't be written in this file's encoding)")
                    continue
                log.append(f"{rel}: {', '.join(changed)}")
    return out, log, {"renamed": len(name_keys), "name_keys": sorted(name_keys), "desc_keys": sorted(desc_keys)}


def _is_x86_pe(data: bytes) -> bool:
    """True if `data` is a 32-bit x86 Windows PE image (AI.exe is 32-bit)."""
    if len(data) < 0x40 or data[:2] != b"MZ":
        return False
    pe_off = int.from_bytes(data[0x3C:0x40], "little")
    if pe_off + 6 > len(data) or data[pe_off:pe_off + 4] != b"PE\0\0":
        return False
    machine = int.from_bytes(data[pe_off + 4:pe_off + 6], "little")
    return machine == 0x014C  # IMAGE_FILE_MACHINE_I386


def build_hook(job: Job) -> Tuple[Dict[str, bytes], List[str], dict]:
    """Install the Hush game hook (xinput1_3.dll) when shipped, refusing to clobber another mod's DLL."""
    log: List[str] = []
    if job.no_hook or not job.cfg.get("hush", {}).get("install_hook", True):
        return {}, ["skipped (--no-hook or disabled in config)"], {"hook": "disabled"}

    src = HERE / HOOK_SRC
    existing = ci_path(job.game, HOOK_REL)
    rel = rel_of(job.game, existing) if existing.is_file() else HOOK_REL
    st = job.store.state(rel)

    if not src.is_file():
        log.append(f"not included in this alpha package ({HOOK_SRC} absent): skipped")
        if existing.is_file() and st == "untracked":
            log.append(f"NOTE: your game folder already has an {existing.name} from another tool; "
                       f"installing the hook in a future release will require --force or --no-hook.")
        return {}, log, {"hook": "absent"}

    data = src.read_bytes()
    if not _is_x86_pe(data):
        raise SystemExit(f"{HOOK_SRC} is not a 32-bit Windows DLL. Nothing was written.")

    if st in ("untracked", "changed", "original") and existing.is_file():
        if not job.force:
            raise SystemExit(
                f"{existing.name} already exists in {job.game} and was not installed by Real Xeno "
                f"(another controller mod or overlay?). Nothing was written.\n"
                f"  - To install the difficulty mod without the Hush hook: run again with --no-hook\n"
                f"  - To back up the existing {existing.name} and replace it: run again with --force")
        log.append(f"{rel}: replacing existing file (--force; original backed up and restored on uninstall)")
    elif st == "written":
        log.append(f"{rel}: updating existing Real Xeno hook ({len(data):,} bytes)")
    else:
        log.append(f"{rel}: installing Hush hook ({len(data):,} bytes, removed on uninstall)")
    return {rel: data}, log, {"hook": "install", "size": len(data)}


BUILDERS: List[Tuple[str, Callable[[Job], Tuple[Dict[str, bytes], List[str], dict]]]] = [
    ("Behaviour trees", build_behaviour),
    ("Difficulty", build_difficulty),
    ("Menu text", build_text),
    ("Hush hook", build_hook),
]


# ---------------------------------------------------------------------------
# install
# ---------------------------------------------------------------------------

def load_job(a, game: Path) -> Tuple[Job, List[str]]:
    try:
        user = json.loads(Path(a.config).read_text(encoding="utf-8-sig"))
    except (OSError, ValueError) as e:
        raise SystemExit(f"The config file can't be read: {e}")
    cfg, notes = merge_config(user)
    slot = (getattr(a, "slot", None) or cfg["slot"]).upper()
    cli_intensity = getattr(a, "intensity", None)
    intensity = float(cli_intensity if cli_intensity is not None else cfg["intensity"])
    bad = check_config(cfg, slot, intensity)
    if bad:
        raise SystemExit("The config has problems:\n  " + "\n  ".join(bad))
    job = Job(game, cfg, slot, intensity, Store(game), getattr(a, "force", False),
              getattr(a, "difficulty_enum", None), getattr(a, "text_key", None),
              getattr(a, "no_hook", False))
    return job, notes


def cmd_install(a) -> None:
    game = find_game(a.game)
    legacy_backup = game / "CLAUDE_IS_SAFE_BACKUP"
    if legacy_backup.is_dir() and not (game / BACKUP_DIR).is_dir():
        raise SystemExit(
            "An earlier pre-rename install (CLAUDE_IS_SAFE_BACKUP) is still in this game folder. "
            "Uninstall it first (or verify game files in Steam), then run Install Real Xeno.bat."
        )
    job, notes = load_job(a, game)
    store, cfg, slot = job.store, job.cfg, job.slot
    old = store.manifest

    say(f"Real Xeno {VERSION} \"{REVISION_NAME}\"")
    say(f"  game      : {game}")
    say(f"  slot      : {difficulty.NICE[slot]} -> \"{cfg['menu_name']}\"")
    say(f"  intensity : {job.intensity}")
    mode = "dry run (nothing is written)" if a.dry_run else "install"
    if old:
        mode += f" over version {old.get('version', '?')}"
        if old.get("slot") and old["slot"] != slot:
            mode += f", moving from the {difficulty.NICE.get(old['slot'], old['slot'])} slot"
    say(f"  mode      : {mode}")
    for n in notes:
        say(f"  {n}")
    say()
    if not a.dry_run and game_is_running(game) and not a.force:
        raise SystemExit("Alien: Isolation is running. Close the game, then run this again.")

    outputs: Dict[str, bytes] = {}
    facts: Dict[str, dict] = {}
    for title, build in BUILDERS:
        files, log, info = build(job)
        outputs.update(files)
        facts[title] = info
        say(f"[{title}]")
        for line in log:
            say(f"  {line}")
        say()

    if a.dry_run:
        say(f"Dry run: {len(outputs)} file(s) would be written. Nothing was changed.")
        if a.out:
            for rel, data in outputs.items():
                atomic_write(Path(a.out) / rel, data)
            say(f"Patched copies written to {a.out} for inspection.")
        return

    bdir = store.dir
    meta: Dict[str, dict] = {e["path"].lower(): dict(e) for e in store.entries()}
    stale = [e for key, e in meta.items() if key not in {r.lower() for r in outputs}]
    # decide what happens to files an earlier install changed and this one does not, while the manifest still knows them
    stale_plan: List[Tuple[dict, Optional[bytes], str]] = []
    for e in stale:
        st = store.state(e["path"])
        if st == "written" and e.get("original_sha256"):
            stale_plan.append((e, store.backup(e["path"]), "put back to the original"))
        elif st == "written":
            stale_plan.append((e, None, "removed (the mod created it)"))
        else:
            stale_plan.append((e, b"", "left as it is" if st != "original" else "already the original"))

    def write_manifest(state: str) -> None:
        bdir.mkdir(exist_ok=True)
        m = {"mod": "Real Xeno", "version": VERSION, "slot": slot, "intensity": job.intensity, "state": state,
             "installed_utc": _dt.datetime.now(_dt.timezone.utc).isoformat(timespec="seconds"),
             "insertions": facts["Behaviour trees"].get("insertions"),
             "files": sorted(meta.values(), key=lambda f: f["path"].lower())}
        tmp = bdir / (MANIFEST + ".tmp")
        tmp.write_text(json.dumps(m, indent=2), encoding="utf-8")
        os.replace(tmp, bdir / MANIFEST)

    # 1) back up every original and record the plan BEFORE touching any game file
    previous: Dict[str, Optional[bytes]] = {}
    for rel, data in outputs.items():
        key = rel.lower()
        target = game / rel
        previous[rel] = target.read_bytes() if target.is_file() else None
        if key not in meta:
            orig = None
            if previous[rel] is not None:
                (bdir / rel).parent.mkdir(parents=True, exist_ok=True)
                (bdir / rel).write_bytes(previous[rel])
                orig = sha256(previous[rel])
            meta[key] = {"path": rel, "backup": rel, "original_sha256": orig}
        meta[key]["written_sha256"] = sha256(data)
        if key == DIR_REL.lower():
            src = facts["Behaviour trees"]["built_from"]
            meta[key]["built_from"] = "edited" if src == "edited" else "original"
    write_manifest("installing")

    # 2) write; on any failure put every file back exactly as it was a moment ago
    written: List[str] = []
    try:
        for rel, data in outputs.items():
            atomic_write(game / rel, data)
            written.append(rel)
        for e, data, _ in stale_plan:
            if data is None:
                (game / e["path"]).unlink(missing_ok=True)
            elif data:
                atomic_write(game / e["path"], data)
    except OSError as err:
        for rel in written:
            if previous[rel] is None:
                (game / rel).unlink(missing_ok=True)
            else:
                atomic_write(game / rel, previous[rel])
        if old is None:
            shutil.rmtree(bdir, ignore_errors=True)
        else:
            (bdir / MANIFEST).write_text(json.dumps(old, indent=2), encoding="utf-8")
        raise SystemExit(f"Could not write {err.filename}: {err.strerror}. Every file was put back as it was. "
                         f"Close the game and OpenCAGE, or run as administrator, and try again.")

    # 3) forget the files this version no longer changes
    for e, _, what in stale_plan:
        meta.pop(e["path"].lower(), None)
        b = bdir / e["backup"]
        if b.is_file():
            b.unlink()
        say(f"  no longer changed by the mod: {e['path']} ({what})")
    write_manifest("installed")
    say(f"Installed. {len(outputs)} file(s) written, originals kept in {bdir}.")
    say(f"Start a new game (or load a save) on \"{cfg['menu_name']}\". The other difficulties are unchanged.")


# ---------------------------------------------------------------------------
# uninstall
# ---------------------------------------------------------------------------

def strip_in_place(raw: bytes) -> Tuple[Optional[bytes], int]:
    """The behaviour directory with the mod's nodes taken out (None if there were none)."""
    doc, decl, origin = bml.load_bytes(raw)
    trees = bt.dir_trees(doc)
    n = sum(bt.strip_claude(t) for t in trees.values())
    if n == 0:
        return None, 0
    return bml.dump_bytes(doc, decl, origin), n


def gate_count(raw: bytes) -> int:
    """How many difficulty checks a behaviour directory holds (the shipped creature trees hold none)."""
    doc = bml.load_bytes(raw)[0]
    return sum(1 for n in doc.iter("Node") if n.get("Class") == bt.GAME_IS_DIFFICULTY)


def cmd_uninstall(a) -> None:
    game = find_game(a.game)
    store = Store(game)
    if not store.manifest:
        raise SystemExit("Real Xeno is not installed here (no backup manifest found).")
    if game_is_running(game) and not a.force:
        raise SystemExit("Alien: Isolation is running. Close the game, then run this again.")

    plan: List[Tuple[str, Optional[bytes], str]] = []       # (path, new bytes or None to delete, what)
    blocked: List[str] = []
    for e in store.entries():
        rel, st = e["path"], store.state(e["path"])
        scratch = rel.lower().startswith(EDITOR_SCRATCH)
        if rel.lower() == DIR_REL.lower():
            if st == "written" and e.get("built_from") != "edited":
                plan.append((rel, store.backup(rel), "restored"))
            elif st in ("written", "changed") and a.force:
                plan.append((rel, store.backup(rel), "restored over another tool's edits"))
            elif st in ("written", "changed"):
                # another tool has edited this file: take out only what is ours
                try:
                    cur = store.current(rel)
                    data, n = strip_in_place(cur)
                    left = gate_count(data if data is not None else cur) - gate_count(store.backup(rel))
                except (bml.BMLError, bt.PatchError) as err:
                    raise SystemExit(f"{rel} could not be read ({err}). Use Steam's 'Verify integrity of game files'.")
                if left > 0:
                    raise SystemExit(
                        f"{rel} was re-saved by another tool, and {left} of the mod's nodes in it can no longer be "
                        f"told apart from that tool's own (their names are gone). Nothing was changed. Run "
                        f"'uninstall --force' to put back the original file the mod backed up; that also drops the "
                        f"other tool's edits to the behaviour trees.")
                if data is not None:
                    plan.append((rel, data, f"{n} mod node(s) taken out, other tools' edits kept"))
            elif st == "missing":
                plan.append((rel, store.backup(rel), "restored (it had gone missing)"))
        elif st == "written":
            if e.get("original_sha256"):
                plan.append((rel, store.backup(rel), "restored"))
            else:
                plan.append((rel, None, "removed"))
        elif st == "missing" and e.get("original_sha256") and not scratch:
            plan.append((rel, store.backup(rel), "restored (it had gone missing)"))
        elif st == "changed" and not scratch:
            if a.force:
                if e.get("original_sha256"):
                    plan.append((rel, store.backup(rel), "restored over another change"))
                else:
                    plan.append((rel, None, "removed over another change"))
            else:
                blocked.append(rel)
    if blocked:
        raise SystemExit("These files were changed by something else after Real Xeno was installed:\n  " +
                         "\n  ".join(blocked) + "\nNothing was changed. Run again with --force to put the mod's "
                         "backed-up originals over them, or use Steam's 'Verify integrity of game files'.")
    for rel, data, what in plan:
        if data is None:
            (game / rel).unlink(missing_ok=True)
        else:
            atomic_write(game / rel, data)
        say(f"  {what}: {rel}")
    shutil.rmtree(store.dir)
    say("Uninstalled. Real Xeno is gone from the game files.")


# ---------------------------------------------------------------------------
# status / selftest / diagnose / export
# ---------------------------------------------------------------------------

def read_trees(game: Path) -> Dict[str, ET.Element]:
    raw = ci_path(game, DIR_REL).read_bytes()
    return bt.dir_trees(bml.load_bytes(raw)[0])


def cmd_status(a) -> None:
    game = find_game(a.game)
    store = Store(game)
    m = store.manifest
    say(f"game: {game}")
    if not m:
        say("Real Xeno: not installed")
        return
    say(f"Real Xeno {m.get('version')} on the {difficulty.NICE.get(m.get('slot'), m.get('slot'))} slot "
        f"(intensity {m.get('intensity')}), installed {m.get('installed_utc')}")
    if m.get("state") != "installed":
        say("  The last install did not finish. Run the installer again.")
    words = {"written": "OK", "original": "BACK TO ORIGINAL (game update or verify?)",
             "changed": "CHANGED BY SOMETHING ELSE", "missing": "MISSING"}
    for e in store.entries():
        say(f"  {words.get(store.state(e['path']), '?'):42s} {e['path']}")
    try:
        trees = read_trees(game)
    except (OSError, bml.BMLError, bt.PatchError) as err:
        say(f"  behaviour directory could not be read: {err}")
        return
    found = bt.summary(trees)
    count = sum(len(v) for v in found.values())
    if not count:
        say("  The mod's behaviours are NOT in the game files. Run the installer again.")
        return
    say(f"  {count} insertions active, checked on difficulty {', '.join(sorted(bt.gate_values(trees)))}:")
    for tree, names in sorted(found.items()):
        say(f"    {tree}: {', '.join(names)}")
    if m.get("insertions") and m["insertions"] != count:
        say(f"  (the installer put in {m['insertions']}: something has removed or renamed some since)")


def bml_report(game: Path, rels: List[str], detail: bool = False) -> Tuple[List[str], bool]:
    lines, ok = [], True
    for rel in rels:
        p = ci_path(game, rel)
        if not p.is_file():
            continue
        raw = p.read_bytes()
        try:
            same, exact = roundtrip(raw)
        except bml.BMLError as e:
            lines.append(f"  FAIL  {rel}: {e}")
            ok = False
            continue
        if not same:
            ok = False
        lines.append(f"  {'ok  ' if same else 'FAIL'}  {rel}: {'byte-identical' if exact else 'same content, different byte layout' if same else 'content changes on re-writing'}")
        if same and not exact and detail:
            lines += layout_detail(raw)
    return lines, ok


def layout_detail(raw: bytes) -> List[str]:
    """Where a file's own byte layout departs from the one this tool writes (for the diagnostics report)."""
    doc, decl, origin = bml.load_bytes(raw)
    again = bml.dump_bytes(doc, decl, origin)
    first = next((i for i, (a, b) in enumerate(zip(raw, again)) if a != b), min(len(raw), len(again)))
    lo = max(0, first - 16)
    return [f"          file {len(raw):,} bytes, re-written {len(again):,} bytes, first difference at byte {first:,}",
            f"          header: {raw[:24].hex(' ')}",
            f"          file      @{lo:,}: {raw[lo:lo + 40].hex(' ')}",
            f"          re-written @{lo:,}: {again[lo:lo + 40].hex(' ')}"]


def game_bmls(game: Path) -> List[str]:
    rels = [DIR_REL]
    for folder in (DIFF_DIR, "DATA/ALIENCONFIGS"):
        f = ci_path(game, folder)
        if f.is_dir():
            rels += [rel_of(game, p) for p in sorted(f.iterdir()) if p.suffix.lower() == ".bml"]
    return rels


def cmd_selftest(a) -> None:
    """Prove the BML reader/writer understands this install's files. Writes nothing."""
    game = find_game(a.game)
    lines, ok = bml_report(game, game_bmls(game))
    say(f"game: {game}")
    say(f"{len(lines)} BML files read and re-written in memory:")
    for line in lines:
        say(line)
    trees = read_trees(game)
    probs = bt.validate(trees, bt.Vocabulary(trees))
    say(f"behaviour directory: {len(trees)} trees, {'no problems' if not probs else 'PROBLEMS'}")
    for p in probs:
        say(f"  {p}")
    if not ok or probs:
        raise SystemExit(1)
    say("Self-test passed.")


def cmd_diagnose(a) -> None:
    """Everything needed to check the mod against this install, in one text file. Writes nothing to the game."""
    game = find_game(a.game)
    out: List[str] = []
    add = out.append
    add(f"Real Xeno {VERSION} \"{REVISION_NAME}\" diagnostics, {_dt.datetime.now(_dt.timezone.utc).isoformat(timespec='seconds')}")
    add(f"python {sys.version.split()[0]} on {sys.platform}")
    add(f"game folder: {game}")
    exe = ci_path(game, "AI.exe")
    if exe.is_file():
        add(f"AI.exe: {exe.stat().st_size:,} bytes, sha256 {sha256(exe.read_bytes())[:16]}")
    store = Store(game)
    add(f"installed: {json.dumps({k: v for k, v in (store.manifest or {}).items() if k != 'files'}) if store.manifest else 'no'}")

    add("\n== 1. BML files read and re-written in memory ==")
    lines, _ = bml_report(game, game_bmls(game), detail=True)
    out.extend(lines)

    add("\n== 2. Behaviour trees ==")
    try:
        trees = read_trees(game)
        add(f"{len(trees)} trees: {', '.join(trees)}")
        clean = {k: copy.deepcopy(v) for k, v in trees.items()}
        bt.strip_all(clean)
        vocab = bt.Vocabulary(clean)
        add(f"mod nodes present now: {bt.summary(trees) or 'none'}")
        used = sorted(vocab.values.get(("ConditionGameIsDifficulty", "Difficulty"), set()))
        add(f"the game's own trees use ConditionGameIsDifficulty with: {used or 'never'}")
        for attr, names in bt.NOVEL_ENUMS.items():
            for name in names:
                own = vocab.enum_by_attr.get(attr, {}).get(name)
                add(f"  {attr} {name}: {'game files write ' + own if own else 'not in the game files, engine pairing ' + vocab.resolve(attr, name)}")
        for ins in bt.INSERTIONS:
            try:
                anchor = ins.find(clean[ins.tree], ins.tree)
                nodes = anchor.conn.findall("Node")
                add(f"\n  [{ins.slot}] goes into {ins.tree}, {ins.where}; facts {anchor.info}")
                for i in (anchor.index - 1, anchor.index):
                    if 0 <= i < len(nodes):
                        add(f"    {'node before' if i < anchor.index else 'node after '}:")
                        out.extend("      " + line for line in bt.outline(nodes[i])[:14])
            except (bt.PatchError, KeyError) as e:
                add(f"\n  [{ins.slot}] ANCHOR NOT FOUND: {e}")
    except (OSError, bml.BMLError, bt.PatchError) as e:
        add(f"could not read the behaviour directory: {e}")

    add("\n== 3. Difficulty files ==")
    try:
        job, notes = load_job(a, game)
        out.extend(notes)
        files = difficulty_files(game)
        load, _ = difficulty_loader(job, files)
        index = difficulty_index(game)
        add("the game's index (ID: name): " + (", ".join(f"{i}: {n}" for i, n in index) or "not readable"))
        add("the mod's own slot file is shown as it was before the mod changed it")
        for name in files:
            doc = load(name)
            add(f"\n--- {name}.BML (inherits: {' -> '.join(difficulty.chain(name, load))}) ---")
            shown = copy.deepcopy(doc)
            ET.indent(shown, space="  ")
            out.extend(ET.tostring(shown, encoding="unicode").splitlines())
    except SystemExit as e:
        add(f"could not read the difficulty files: {e}")
        job = None

    add("\n--- alien-config presets (what the difficulty modifiers are added to) ---")
    presets, preset_note = alien_presets(game)
    if presets is None:
        add(f"not available: {preset_note}")
    else:
        names = sorted({p for v in presets.values() for p in v})
        add("presets: " + ", ".join(names))
        for setting in sorted(presets):
            add(f"  {setting}: " + ", ".join(f"{p}={bt.fmt(v)}" for p, v in sorted(presets[setting].items())))

    add("\n== 4. Menu text (English) ==")
    if job is not None:
        try:
            eng, entries = english_entries(job)
            names = {n.lower() for ns in job.cfg["slot_display_names"].values() for n in ns}
            add(f"folder: {eng}")
            for k, v in entries:
                if "DIFF" in k.upper() or v.strip().lower() in names:
                    add(f"  [{k}] = {v.strip()[:140]!r}")
            for s in SLOTS:
                nk, dk, _ = textdb.find_menu_keys(entries, s, SLOT_TOKENS, job.cfg["slot_display_names"])
                add(f"  {s}: name keys {sorted(nk) or 'NOT FOUND'}; description keys {sorted(dk) or 'none'}")
        except SystemExit as e:
            add(f"could not read the text files: {e}")

    add("\n== 5. What installing would do (dry run) ==")
    if job is not None:
        for title, build in BUILDERS:
            add(f"[{title}]")
            buf = io.StringIO()
            try:
                with redirect_stdout(buf):
                    files_out, log, _ = build(job)
                out.extend("  " + line for line in log)
                add(f"  -> would write: {', '.join(files_out) or 'nothing'}")
            except SystemExit as e:
                add(f"  WOULD STOP: {e}")

    report = "\n".join(out) + "\n"
    target = Path(a.out) if a.out else Path.cwd() / "real_xeno_diagnostics.txt"
    target.write_text(report, encoding="utf-8")
    say(f"Diagnostics written to {target} ({len(out)} lines). Nothing in the game folder was changed.")


def cmd_export(a) -> None:
    game = find_game(a.game)
    trees = read_trees(game)
    out = Path(a.out_dir)
    out.mkdir(parents=True, exist_ok=True)
    for name, beh in trees.items():
        (out / f"{name}.xml").write_bytes(tree_xml_bytes(beh))
    say(f"Exported {len(trees)} behaviour trees to {out}")


def main(argv=None) -> None:
    sys.setrecursionlimit(max(sys.getrecursionlimit(), 5000))
    for stream in (sys.stdout, sys.stderr):        # a Windows console that can't show a character must not stop an install
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")
    ap = argparse.ArgumentParser(prog="real_xeno", description="Real Xeno: Alien: Isolation difficulty mod")
    sub = ap.add_subparsers(dest="cmd", required=True)
    default_config = str(HERE / "config" / "real_xeno.json")

    def common(p, config=False):
        p.add_argument("--game", help="Alien: Isolation install folder (found through Steam if left out)")
        if config:
            p.add_argument("--config", default=default_config)
            p.add_argument("--slot", choices=SLOTS, type=str.upper, help="difficulty slot to take over")
            p.add_argument("--intensity", type=float, help="0.25 to 2.0; overrides the config")
            p.add_argument("--difficulty-enum", help="advanced: the exact value for the difficulty check, e.g. NOVICE:4")
            p.add_argument("--text-key", action="append", help="menu text entry to rename (repeatable), if it isn't found automatically")
            p.add_argument("--force", action="store_true", help="rebuild files another tool has changed from the mod's backups")
            p.add_argument("--no-hook", action="store_true", help="do not install the Hush game hook (xinput1_3.dll)")

    p = sub.add_parser("install", help="install, reinstall or update the mod")
    common(p, config=True)
    p.add_argument("--dry-run", action="store_true", help="show everything it would do, write nothing")
    p.add_argument("--out", help="with --dry-run, write the patched files here for inspection")
    p.set_defaults(fn=cmd_install)
    p = sub.add_parser("uninstall", help="take the mod out and restore the original game files")
    common(p)
    p.add_argument("--force", action="store_true")
    p.set_defaults(fn=cmd_uninstall)
    p = sub.add_parser("status", help="show what is installed")
    common(p)
    p.set_defaults(fn=cmd_status)
    p = sub.add_parser("diagnose", help="write one text file describing this install (changes nothing)")
    common(p, config=True)
    p.add_argument("--out", help="where to write the report (default: real_xeno_diagnostics.txt here)")
    p.set_defaults(fn=cmd_diagnose)
    p = sub.add_parser("selftest", help="check this install's files can be read and re-written exactly (changes nothing)")
    common(p)
    p.set_defaults(fn=cmd_selftest)
    p = sub.add_parser("export-trees", help="dump the game's behaviour trees as XML")
    p.add_argument("out_dir")
    common(p)
    p.set_defaults(fn=cmd_export)
    a = ap.parse_args(argv)
    a.fn(a)


if __name__ == "__main__":
    main()
