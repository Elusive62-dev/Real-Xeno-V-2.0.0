"""
Builds the Real Xeno difficulty file from one of the game's own.

Difficulty files live in DATA/DIFFICULTYSETTINGS/<NAME>.BML. Their XML is
(element paths as OpenCAGE's difficulty editor reads them):

    <DifficultySetting>
      <Template_Name>...</Template_Name>
      <Alien><AlienConfig> ..._modifier values, Vent_Attract_Time_* </AlienConfig></Alien>
      <NPC_Generic><ALIEN|ANDROID|...><Senses>..</Senses><General>..</General></...></NPC_Generic>
      <ViewconeSets>...</ViewconeSets>
    </DifficultySetting>

A file names another as its Template_Name and inherits whatever it leaves out.
In the shipped game Hard is the root: Medium is built on Hard and Easy on
Medium. A "_modifier" is added on top of whichever alien config a level has
switched to; for the senses, a negative modifier means shorter range or slower
reaction.

The mod does not trust its own guess about which way is "harder" for a
setting. Where the game's own files show a direction (Nightmare against Hard,
or Hard against the easier files), the mod's change is pointed the same way.

Nor does it trust the engine to tidy up after it. The alien configs
(DATA/ALIENCONFIGS) are presets the level scripts switch between; some are
special-purpose, with very small values (a 1 m vent sweep for a scripted
close hold) or with -1 meaning "never". One modifier lands on all of them, so
every modifier the mod changes is checked against every preset first
(`guard`). A value is allowed if the game's own difficulty files already use
one at least as far out (the shipped game runs every preset with it), or if it
leaves every preset with a positive value. Otherwise it is held back, and a
setting some preset switches off with -1 is not moved outside the game's own
range at all.

The creature's section can start from a different file than the rest
(`section_from`): the Novice slot is rebuilt from Hard, but the creature's
settings start from Nightmare, the hardest tuning the game ships.
"""
from __future__ import annotations

import copy
import math
import xml.etree.ElementTree as ET
from typing import Callable, Dict, Iterable, List, Optional, Set, Tuple

from bt import fmt

Loader = Callable[[str], Optional[ET.Element]]
LADDER = ["NOVICE", "EASY", "MEDIUM", "HARD", "IRON"]
NICE = {"NOVICE": "Novice", "EASY": "Easy", "MEDIUM": "Medium", "HARD": "Hard", "IRON": "Nightmare"}

# Counts, not times or distances: always written as whole numbers.
INTEGER_KEYS = {"max_menaces_modifier"}


class DifficultyError(Exception):
    pass


# Added on top of the active preset like the "_modifier" keys, despite the name: in the game's files Hard
# carries 0 for both, Nightmare -10 / -20 and Medium +10 / +20, against preset values of 20 to 180 seconds.
ADDITIVE_NAMES = {"vent_attract_time_min", "vent_attract_time_max"}


def is_modifier(key: str) -> bool:
    # "mofisier" is the game's own spelling of one key
    low = key.lower()
    return low.endswith(("_modifier", "_mofisier")) or low in ADDITIVE_NAMES


def template_name(doc: ET.Element) -> Optional[str]:
    t = doc.find(".//Template_Name")
    if t is None or t.text is None:
        return None
    return t.text.strip() or None


def find_path(doc: ET.Element, path: str) -> Optional[ET.Element]:
    hit = doc.find(path)
    return hit if hit is not None else doc.find(".//" + path)


def ensure_path(doc: ET.Element, path: str) -> ET.Element:
    hit = find_path(doc, path)
    if hit is not None:
        return hit
    cur = doc
    for part in path.split("/"):
        nxt = cur.find(part)
        if nxt is None:
            nxt = ET.SubElement(cur, part)
        cur = nxt
    return cur


def chain(name: str, load: Loader) -> List[str]:
    """The file itself, then each template it inherits from, in order."""
    out: List[str] = []
    cur: Optional[str] = name
    while cur and cur.upper() not in out:
        doc = load(cur)
        if doc is None:
            break
        out.append(cur.upper())
        cur = template_name(doc)
    return out


def raw_value(name: str, path: str, key: str, load: Loader) -> Tuple[Optional[str], Optional[str]]:
    """(text, file it came from) for a setting, looked up through the template chain."""
    for n in chain(name, load):
        sec = find_path(load(n), path)
        el = sec.find(key) if sec is not None else None
        if el is not None and el.text is not None and el.text.strip() != "":
            return el.text.strip(), n
    return None, None


def value(name: str, path: str, key: str, load: Loader) -> Optional[float]:
    """A setting's number. A modifier nobody sets is 0 (it adds nothing); anything else unset is unknown."""
    raw, _ = raw_value(name, path, key, load)
    if raw is None:
        return 0.0 if is_modifier(key) else None
    try:
        return float(raw)
    except ValueError:
        return None


def game_direction(path: str, key: str, load: Loader, have: Iterable[str]) -> Tuple[int, str]:
    """Which way the game itself moves a setting to make things harder: (+1 / -1 / 0, evidence)."""
    have = {h.upper() for h in have}
    hard = value("HARD", path, key, load) if "HARD" in have else None
    if hard is None:
        return 0, ""
    if "IRON" in have:
        iron = value("IRON", path, key, load)
        if iron is not None and iron != hard:
            return (1 if iron > hard else -1), f"Nightmare {fmt(iron)} against Hard {fmt(hard)}"
    for easier in ("MEDIUM", "EASY", "NOVICE"):
        if easier in have:
            v = value(easier, path, key, load)
            if v is not None and v != hard:
                return (1 if hard > v else -1), f"Hard {fmt(hard)} against {NICE[easier]} {fmt(v)}"
    return 0, ""


def dependants(slot: str, names: List[str], load: Loader) -> List[str]:
    """Other difficulty files that inherit from `slot`, directly or through another file."""
    slot = slot.upper()
    return sorted(n.upper() for n in names if n.upper() != slot and slot in chain(n, load)[1:])


# ---------------------------------------------------------------------------
# the alien-config presets, and keeping modifiers inside what they can take
# ---------------------------------------------------------------------------

Presets = Dict[str, Dict[str, float]]      # setting name (lower case) -> {preset name: value}
PRESET_SECTIONS = ("AreaSweep", "BackstageAreaSweep")
BACKSTAGE_PREFIX = "backstage_area_sweep_"


def preset_table(docs: Dict[str, ET.Element]) -> Presets:
    """Every preset's value for every setting, gaps filled from the preset it is built on."""
    docs = {name.upper(): doc for name, doc in docs.items()
            if doc is not None and any(doc.find(sec) is not None for sec in PRESET_SECTIONS)}

    def own(doc: ET.Element) -> Dict[str, float]:
        out: Dict[str, float] = {}
        for sec in PRESET_SECTIONS:
            for el in (doc.find(sec) if doc.find(sec) is not None else []):
                try:
                    out[el.tag.lower()] = float((el.text or "").strip())
                except ValueError:
                    pass
        return out

    table: Presets = {}
    for name in docs:
        seen: List[str] = []
        merged: Dict[str, float] = {}
        cur: Optional[str] = name
        while cur and cur in docs and cur not in seen:
            seen.append(cur)
            for k, v in own(docs[cur]).items():
                merged.setdefault(k, v)
            cur = (template_name(docs[cur]) or "").upper() or None
        for k, v in merged.items():
            table.setdefault(k, {})[name] = v
    return table


def preset_settings(key: str, table: Presets) -> List[str]:
    """The preset settings a difficulty modifier lands on ('..role_timeout_modifier' lands on both
    role_timeout_min and role_timeout_max)."""
    low = key.lower()
    for suffix in ("_modifier", "_mofisier"):
        if low.endswith(suffix):
            low = low[:-len(suffix)]
            break
    else:
        if low not in ADDITIVE_NAMES:
            return []
        return [low] if low in table else []
    if low.startswith(BACKSTAGE_PREFIX):
        low = low[len(BACKSTAGE_PREFIX):]
    return [n for n in (low, low + "_min", low + "_max") if n in table]


def precedent(path: str, key: str, load: Loader, have: Iterable[str]) -> Optional[Tuple[float, float]]:
    """The lowest and highest value the game's own difficulty files give a setting."""
    vals = [v for v in (value(n, path, key, load) for n in have if n.upper() in LADDER and load(n) is not None)
            if v is not None]
    return (min(vals), max(vals)) if vals else None


def guard(key: str, cur: float, new: float, table: Presets,
          shipped: Optional[Tuple[float, float]] = None) -> Tuple[float, str]:
    """Keep a modifier inside what every preset can take. Returns (value to write, note or '').

    shipped: the range the game's own difficulty files use for this key. Anything inside it is allowed:
    the game already runs every preset with those values.
    """
    names = preset_settings(key, table)
    if not names or new == cur:
        return new, ""
    if shipped is not None and shipped[0] <= new <= shipped[1]:
        return new, ""
    off = sorted({p for n in names for p, v in table[n].items() if v < 0})
    if off:
        return cur, (f"   LEFT at {fmt(cur)}: preset {', '.join(off)} switches this off with -1, and no shipped "
                     f"difficulty goes as far as {fmt(new)}")
    lowest, where = min((v, p) for n in names for p, v in table[n].items())
    floor_limit = (0.0 if lowest == 0 else 1.0) - lowest    # below this, the smallest preset has nothing left
    limit = floor_limit if shipped is None else min(floor_limit, shipped[0])   # a shipped difficulty may go lower
    if new < limit and new < cur:
        kept = min(cur, limit)
        if key in INTEGER_KEYS and kept != cur:
            kept = float(math.ceil(kept))
        why = f"preset {where} is only {fmt(lowest)}"
        if limit < floor_limit:
            why += f", and no shipped difficulty goes below {fmt(limit)}"
        return kept, f"   LIMITED to {fmt(kept)} (asked for {fmt(new)}): {why}"
    return new, ""


def _swap_token(key: str, old: str, new: str) -> Optional[str]:
    """'..._min_...' -> '..._max_...', keeping the key's own capitals (Vent_Attract_Time_Min -> ..._Max)."""
    parts = key.split("_")
    if old not in [p.lower() for p in parts]:
        return None

    def like(p: str) -> str:
        return new.upper() if p.isupper() else new.capitalize() if p[:1].isupper() else new
    return "_".join(like(p) if p.lower() == old else p for p in parts)


def order_problems(written: Dict[str, float], base_of: Callable[[str], float],
                   table: Presets) -> List[Tuple[str, str, str]]:
    """(min key, max key, preset) wherever the written modifiers would put a preset's minimum above
    its maximum. A key of a pair that was not written counts with the base file's value."""
    pairs: Set[Tuple[str, str]] = set()
    for k in written:
        up, down = _swap_token(k, "min", "max"), _swap_token(k, "max", "min")
        if up:
            pairs.add((k, up))
        elif down:
            pairs.add((down, k))
    out = []
    for kmin, kmax in sorted(pairs):
        nmin, nmax = preset_settings(kmin, table), preset_settings(kmax, table)
        if len(nmin) != 1 or len(nmax) != 1:
            continue
        bmin, bmax = base_of(kmin), base_of(kmax)
        fmin, fmax = written.get(kmin, bmin), written.get(kmax, bmax)
        for preset, vmin in sorted(table[nmin[0]].items()):
            vmax = table[nmax[0]].get(preset)
            if vmax is None or vmin < 0 or vmax < 0:
                continue
            if vmin + fmin > vmax + fmax and not vmin + bmin > vmax + bmax:
                out.append((kmin, kmax, preset))
                break
    return out


def trap_window(table: Presets, role_modifier: float, killtrap_modifier: float) -> List[str]:
    """For each preset: when a ceiling trap may be set, against how long a vent phase lasts."""
    lines = []
    presets = sorted(set(table.get("killtrap_time", {})) | set(table.get("role_timeout_min", {})))
    for p in presets:
        trap = table.get("killtrap_time", {}).get(p)
        lo, hi = table.get("role_timeout_min", {}).get(p), table.get("role_timeout_max", {}).get(p)
        if trap is None or lo is None or hi is None:
            continue
        if trap < 0:
            lines.append(f"{p}: no traps (the preset switches them off)")
            continue
        t = trap + killtrap_modifier
        if lo < 0 or hi < 0:
            lines.append(f"{p}: a trap may be set {fmt(t)} s into a vent phase; the phase lasts until a script ends it")
            continue
        a, b = lo + role_modifier, hi + role_modifier
        chance = "always" if t <= a else "never" if t >= b else f"in about {round((b - t) / (b - a) * 100)}% of vent phases"
        lines.append(f"{p}: a trap may be set {fmt(t)} s into a vent phase that lasts {fmt(a)}-{fmt(b)} s: reached {chance}")
    return lines


def start_section(doc: ET.Element, base_name: str, path: str, src_name: str, load: Loader,
                  skip_prefixes: Iterable[str] = ()) -> List[Tuple[str, float, float]]:
    """Give one section of `doc` (a copy of the base file) the values another file has for it.

    Returns [(key, base value, new value)] for the settings that differ. Keys starting with one of
    skip_prefixes keep the base file's value.
    """
    skip = tuple(p.lower() for p in skip_prefixes)
    keys: List[str] = []
    for n in chain(src_name, load):
        sec = find_path(load(n), path)
        for el in (sec if sec is not None else []):
            if el.tag not in keys and len(el) == 0:
                keys.append(el.tag)
    out = []
    for key in keys:
        if skip and key.lower().startswith(skip):
            continue
        theirs, ours = value(src_name, path, key, load), value(base_name, path, key, load)
        if theirs is None or theirs == ours:
            continue
        _write(doc, path, key, theirs)
        out.append((key, ours if ours is not None else 0.0, theirs))
    return out


def build(base_name: str, load: Loader, have: Iterable[str], deltas: Dict[str, Dict[str, float]],
          intensity: float, floors: Dict[str, float], follow_game: bool,
          keep_sign: Set[str], presets: Optional[Presets] = None,
          pins: Optional[Dict[str, Dict[str, Tuple[float, str]]]] = None,
          section_from: Optional[Dict[str, str]] = None, section_skip: Iterable[str] = ()
          ) -> Tuple[ET.Element, List[str], Dict[str, int]]:
    """A copy of the base difficulty with the deltas applied. Returns (document, log, counters).

    presets:      the alien-config table to check every modifier against (None: no check possible).
    pins:         {section: {key: (value, reason)}} written exactly, whatever the base file or the deltas say.
    section_from: {section: file} sections that start from another file's values before the deltas are added.
    section_skip: key prefixes that stay at the base file's values in those sections.
    """
    base = load(base_name)
    if base is None:
        raise DifficultyError(f"{base_name}.BML could not be read")
    doc = copy.deepcopy(base)
    log: List[str] = []
    stats = {"changed": 0, "found": 0, "assumed_zero": 0, "skipped": 0, "flipped": 0, "confirmed": 0,
             "limited": 0, "pinned": 0, "started": 0}
    have = list(have)
    pins = pins or {}
    skip = tuple(p.lower() for p in section_skip)
    starts: Dict[str, str] = {}
    for path, src in (section_from or {}).items():
        src = src.upper()
        if src == base_name.upper() or load(src) is None or find_path(base, path) is None:
            continue
        moved = start_section(doc, base_name, path, src, load, skip)
        starts[path] = src
        stats["started"] += len(moved)
        log.append(f"{path}: starts from {NICE.get(src, src)}'s values, not {NICE.get(base_name.upper(), base_name)}'s "
                   f"({len(moved)} settings differ)")
        for key, ours, theirs in moved:
            log.append(f"{path}/{key}: {fmt(ours)} -> {fmt(theirs)}   as {NICE.get(src, src)}")

    def start_of(path: str, key: str) -> str:
        """The file a setting's starting value comes from."""
        if path in starts and not (skip and key.lower().startswith(skip)):
            return starts[path]
        return base_name

    written: Dict[str, Dict[str, Tuple[float, float]]] = {}     # section -> key -> (start value, written value)
    for path, values in deltas.items():
        if not isinstance(values, dict):
            continue
        # never invent a section: if none of the game's files has it, the game has no such group
        if not any(find_path(load(n), path) is not None for n in have if load(n) is not None):
            log.append(f"{path}: left alone (none of the game's difficulty files has this section)")
            stats["skipped"] += len(values)
            continue
        for key, delta in values.items():
            if key.startswith("_") or key in pins.get(path, {}):
                continue
            try:
                delta = float(delta)
            except (TypeError, ValueError):
                log.append(f"{path}/{key}: skipped, '{delta}' in the config is not a number")
                stats["skipped"] += 1
                continue
            origin_file = start_of(path, key)
            raw, source = raw_value(origin_file, path, key, load)
            if raw is None and not is_modifier(key):
                log.append(f"{path}/{key}: left alone (the game's files give it no value to start from)")
                stats["skipped"] += 1
                continue
            try:
                cur = float(raw) if raw is not None else 0.0
            except ValueError:
                log.append(f"{path}/{key}: left alone ('{raw}' is not a number)")
                stats["skipped"] += 1
                continue

            note = ""
            step = delta * intensity
            if follow_game and step != 0 and key not in keep_sign:
                direction, evidence = game_direction(path, key, load, have)
                if direction and (step > 0) != (direction > 0):
                    step = -step
                    stats["flipped"] += 1
                    note = f"   DIRECTION REVERSED to match the game ({evidence})"
                elif direction:
                    stats["confirmed"] += 1
                    note = f"   direction matches the game ({evidence})"
            new = cur + step
            if key in INTEGER_KEYS:
                new = int(math.floor(new + 0.5))
            if key in floors:
                floor = float(floors[key])
                if cur < floor:
                    # the game's own value is already under the floor, so the floor was written for a
                    # different kind of number than this file holds: do not guess, leave it alone
                    new = cur
                    note = f"   the game's own value is already below the floor of {fmt(floor)}"
                else:
                    new = max(new, floor)
            if presets is not None and is_modifier(key) and "alienconfig" in path.lower():
                new, limited = guard(key, cur, float(new), presets, precedent(path, key, load, have))
                if limited:
                    stats["limited"] += 1
                    note = limited
            if raw is None:
                origin = "not set, counted as 0"
            else:
                origin = NICE.get(source, source)
            if new == cur:
                stats["skipped"] += 1
                log.append(f"{path}/{key}: {fmt(cur)} ({origin}), not changed{note}")
                continue
            _write(doc, path, key, new)
            written.setdefault(path, {})[key] = (cur, float(new))
            stats["assumed_zero" if raw is None else "found"] += 1
            stats["changed"] += 1
            log.append(f"{path}/{key}: {fmt(cur)} ({origin}) -> {fmt(new)}{note}")

    # a minimum must not end up above its maximum in any preset: if it would, both go back
    if presets is not None:
        for path, keys in written.items():
            if "alienconfig" not in path.lower():
                continue
            base_of = lambda k, path=path: value(start_of(path, k), path, k, load) or 0.0
            for kmin, kmax, preset in order_problems({k: v[1] for k, v in keys.items()}, base_of, presets):
                for k in (kmin, kmax):
                    if k in keys:
                        _write(doc, path, k, keys[k][0])
                        stats["changed"] -= 1
                        stats["skipped"] += 1
                stats["limited"] += 1
                log.append(f"{path}/{kmin} and {kmax}: both put back to their starting values "
                           f"(together they would put preset {preset}'s minimum above its maximum)")

    for path, keys in pins.items():
        if not any(find_path(load(n), path) is not None for n in have if load(n) is not None):
            continue
        for key, (val, why) in keys.items():
            was = value(start_of(path, key), path, key, load)
            _write(doc, path, key, float(val))
            stats["pinned"] += 1
            shown = fmt(float(val)) if was == float(val) else f"{fmt(was) if was is not None else 'not set'} -> {fmt(float(val))}"
            log.append(f"{path}/{key}: {shown}   SET EXACTLY: {why}")
    return doc, log, stats


def _write(doc: ET.Element, path: str, key: str, val: float) -> None:
    sec = ensure_path(doc, path)
    el = sec.find(key)
    if el is None:
        el = ET.SubElement(sec, key)
    el.text = fmt(val)
