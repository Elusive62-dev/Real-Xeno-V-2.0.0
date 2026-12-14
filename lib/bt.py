"""
Behaviour-tree patching for Real Xeno.

Works on the Brainiac Designer XML that Alien: Isolation's behaviour trees are
authored in, as stored inside DATA/BINARY_BEHAVIOR/_DIRECTORY_CONTENTS.BML:

    <DIR><File name="x.bml"><Behavior> ...tree... </Behavior></File> ...</DIR>

Rules this module keeps:

  * Additions only. No vanilla node is changed, moved or removed, and the list
    of trees and their order never changes (the game loads a level's trees by
    position). `additions_only` proves it after patching.
  * Everything added lives under a node named REAL_XENO_*, so it can
    always be found and stripped again, even after other tools edit the file.
  * Everything added sits behind ConditionGameIsDifficulty.
  * Every node class, attribute and enum value the mod uses must already be
    used the same way by the user's own game files, apart from a short,
    explicit list of exceptions (ALLOWED_EXTRA below).
"""
from __future__ import annotations

import copy
import re
import string
import xml.etree.ElementTree as ET
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Dict, Iterator, List, Optional, Set, Tuple

PREFIX = "REAL_XENO_"
NODES = "LegendPlugin.Nodes."
GAME_IS_DIFFICULTY = NODES + "ConditionGameIsDifficulty"
CONNECTORS = {"GenericChildren", "ConditionTrue", "ConditionFalse"}
ENUM_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*:-?\d+$")
NAME_RE = re.compile(r"^[A-Za-z0-9_]{1,64}$")
FLANK_FLAG = "ALLOW_FLANKED_VENT_ATTACK"

# ---------------------------------------------------------------------------
# Enum values the mod needs that the shipped creature trees never use.
#
# Enum attributes are written "NAME:number". The numbers in the shipped trees
# are authoring-time leftovers: they disagree with the engine's own enums for
# most flags and branch types (PLAYER_HIDING is 8 in the shipped trees and 13
# in the engine), and OpenCAGE's editor re-saves trees with the engine's
# numbers without breaking them. So the game resolves the NAME. For a name the
# user's files already use, the mod copies their exact string; otherwise it
# uses the engine's pairing below (from CathodeLib, what OpenCAGE writes).
# ---------------------------------------------------------------------------
DIFFICULTY_ENUM = {"EASY": 0, "MEDIUM": 1, "HARD": 2, "IRON": 3, "NOVICE": 4}
NOVEL_ENUMS: Dict[str, Dict[str, int]] = {
    "Difficulty": dict(DIFFICULTY_ENUM),
    # Cooldown timers for the mod's own use. Both belong to human behaviours
    # (reacting to a creature in the vents; standing watching someone), so
    # nothing in the creature's AI reads or starts them.
    "TimerType": {"RESPONSE_TO_BACKSTAGE_ALIEN_TIMEOUT_TIMER": 19, "OBSERVE_TARGET_TIMER": 23},
    # The level scripts' own "no ambushes or killtraps here" switch.
    "FlagType": {"BLOCK_AMBUSH_AND_KILLTRAPS": 29},
}
PRIVATE_TIMERS = set(NOVEL_ENUMS["TimerType"])

# (class, attribute) -> enum names the mod may use there although the shipped
# trees never do. Anything not listed must match shipped usage exactly.
ALLOWED_EXTRA: Dict[Tuple[str, str], Set[str]] = {
    ("ConditionGameIsDifficulty", "Difficulty"): set(DIFFICULTY_ENUM),
    ("ConditionHasTimerExpired", "TimerType"): set(PRIVATE_TIMERS),
    ("ActionStartTimer", "TimerType"): set(PRIVATE_TIMERS),
    ("ConditionLogicCharacterFlags", "FlagType"): {"BLOCK_AMBUSH_AND_KILLTRAPS"},
}
NEW_CLASSES = {"ConditionGameIsDifficulty": {"Difficulty"}}

# The only things mod nodes are allowed to DO. Conditions (read-only) are not
# restricted beyond the vocabulary rules.
ALLOWED_ACTIONS = {
    "ActionSuccess", "ActionFail", "ActionStartTimer",
    "ActionIdleTime", "ActionIdleTimeFacingTarget", "ActionMoveToTarget",
    "ActionMoveToFrontStageViaFlankedVentClosestToPlayer", "ActionMoveToBackstageViaVentClosestToAlien",
    "ActionBackstageAreaSweep", "ActionSetLogicCharacterFlags",
}
ALLOWED_DECORATORS = {"DecoratorBranch", "DecoratorLockBestVents", "DecoratorPercentage"}
ALLOWED_COMPOSITES = {"SelectorLinear", "SelectorPercentage", "SequenceLinear", "SequenceStateless"}
TIMER_WRITERS = {"ActionStartTimer", "ActionStartTimerRandom", "ActionExpireTimer", "DecoratorTimer"}
POSITIVE_NUMBERS = {"Time", "Distance", "StoppingDistance"}
NON_NEGATIVE_NUMBERS = {"NoiseTime"}


class PatchError(Exception):
    pass


# ---------------------------------------------------------------------------
# small helpers
# ---------------------------------------------------------------------------

def fmt(x: float) -> str:
    if abs(x - round(x)) < 1e-9:
        return str(int(round(x)))
    return ("%.3f" % x).rstrip("0").rstrip(".")


def half_up(x: float) -> int:
    """Round to the nearest whole number, halves upwards (Python's round() sends 12.5 to 12)."""
    return int(x // 1 + (1 if x % 1 >= 0.5 else 0))


def cls(node: ET.Element) -> str:
    return node.get("Class", "")


def short(node: ET.Element) -> str:
    return cls(node).rsplit(".", 1)[-1]


def enum_name(value: str) -> str:
    return value.split(":", 1)[0]


def connector(node: ET.Element, identifier: str = "GenericChildren") -> Optional[ET.Element]:
    for c in node.findall("Connector"):
        if c.get("Identifier") == identifier:
            return c
    return None


def kids(node: ET.Element, identifier: str = "GenericChildren") -> List[ET.Element]:
    c = connector(node, identifier)
    return c.findall("Node") if c is not None else []


def is_claude(node: ET.Element) -> bool:
    return node.tag == "Node" and node.get("Name", "").startswith(PREFIX)


def claude_roots(tree: ET.Element) -> List[ET.Element]:
    """Outermost REAL_XENO_* nodes, in document order."""
    out: List[ET.Element] = []

    def walk(e: ET.Element) -> None:
        if is_claude(e):
            out.append(e)
            return
        for c in e:
            walk(c)
    walk(tree)
    return out


def strip_claude(tree: ET.Element) -> int:
    """Remove every outermost REAL_XENO_* node. Returns how many."""
    roots = {id(r) for r in claude_roots(tree)}
    removed = 0
    for parent in list(tree.iter()):
        for child in list(parent):
            if id(child) in roots:
                parent.remove(child)
                removed += 1
    return removed


def retail_nodes(tree: ET.Element) -> Iterator[ET.Element]:
    """Every Node that is not part of a Real Xeno subtree."""
    def walk(e: ET.Element) -> Iterator[ET.Element]:
        if is_claude(e):
            return
        if e.tag == "Node":
            yield e
        for c in e:
            yield from walk(c)
    yield from walk(tree)


def signature(e: ET.Element):
    return (e.tag, tuple(sorted(e.attrib.items())), (e.text or "").strip(), tuple(signature(c) for c in e))


# ---------------------------------------------------------------------------
# the behaviour directory
# ---------------------------------------------------------------------------

def dir_files(dir_root: ET.Element) -> List[str]:
    if dir_root.tag != "DIR":
        raise PatchError(f"behaviour directory root is <{dir_root.tag}>, expected <DIR>")
    return [f.get("name", "") for f in dir_root.findall("File")]


def dir_trees(dir_root: ET.Element) -> Dict[str, ET.Element]:
    out: Dict[str, ET.Element] = {}
    for f in dir_root.findall("File"):
        beh = f.find("Behavior")
        if beh is None:
            continue
        key = Path(f.get("name", "")).stem.lower()
        if key in out:
            raise PatchError(f"behaviour directory lists '{key}' twice")
        out[key] = beh
    if dir_root.tag != "DIR" or not out:
        raise PatchError("behaviour directory holds no trees")
    return out


# ---------------------------------------------------------------------------
# vocabulary: how the user's own game files use each node
# ---------------------------------------------------------------------------

class Vocabulary:
    def __init__(self, trees: Dict[str, ET.Element]):
        self.classes: Set[str] = set()
        self.attrs: Dict[str, Set[str]] = {}
        self.values: Dict[Tuple[str, str], Set[str]] = {}
        self.enum_by_attr: Dict[str, Dict[str, str]] = {}
        self.creature_timers: Set[str] = set()
        for name, tree in trees.items():
            for n in retail_nodes(tree):
                c = short(n)
                self.classes.add(c)
                a = self.attrs.setdefault(c, set())
                for k, v in n.attrib.items():
                    if k == "Class":
                        continue
                    a.add(k)
                    self.values.setdefault((c, k), set()).add(v)
                    if ENUM_RE.match(v):
                        self.enum_by_attr.setdefault(k, {}).setdefault(enum_name(v), v)
                        if k == "TimerType" and name.startswith("alien"):
                            self.creature_timers.add(enum_name(v))

    def resolve(self, attr: str, name: str) -> str:
        """The exact string for an enum name: the user's own if their files use it, else the engine's pairing."""
        own = self.enum_by_attr.get(attr, {}).get(name)
        if own:
            return own
        if name in NOVEL_ENUMS.get(attr, {}):
            return f"{name}:{NOVEL_ENUMS[attr][name]}"
        raise PatchError(f"{attr} value {name} is not used by the game's trees and is not a known engine value")

    def is_enum_attr(self, c: str, k: str) -> bool:
        vals = self.values.get((c, k), set())
        return bool(vals) and all(ENUM_RE.match(v) for v in vals)

    def is_bool_attr(self, c: str, k: str) -> bool:
        vals = self.values.get((c, k), set())
        return bool(vals) and vals <= {"True", "False"}


# ---------------------------------------------------------------------------
# fragments
# ---------------------------------------------------------------------------

def render_fragment(path: Path, params: Dict[str, str]) -> ET.Element:
    text = path.read_text(encoding="utf-8")
    try:
        text = string.Template(text).substitute(params)
    except KeyError as e:
        raise PatchError(f"{path.name}: no value for ${e.args[0]}") from None
    root = ET.fromstring(text.encode("utf-8"))
    if root.tag != "Node" or not root.get("Name", "").startswith(PREFIX):
        raise PatchError(f"{path.name}: fragment root must be a Node named {PREFIX}*")
    return root


def localise(frag: ET.Element, vocab: "Vocabulary") -> int:
    """Rewrite every enum string in a fragment to the exact "NAME:number" the user's own files use
    for that name (an install re-saved by OpenCAGE's editor carries different numbers from the
    shipped game). Names their files never use keep the engine pairing. Returns how many changed."""
    changed = 0
    for n in frag.iter("Node"):
        c = short(n)
        for k, v in list(n.attrib.items()):
            if k in ("Class", "Name") or not ENUM_RE.match(v):
                continue
            name = enum_name(v)
            same_class = [x for x in vocab.values.get((c, k), ()) if enum_name(x) == name]
            want = same_class[0] if same_class else vocab.enum_by_attr.get(k, {}).get(name, v)
            if want != v:
                n.set(k, want)
                changed += 1
    return changed


def flank_extra_percent(overall: float, vanilla: int) -> Optional[int]:
    """Chance for the mod's second roll so that vanilla-or-mod comes to `overall` percent."""
    if overall <= vanilla or vanilla >= 100:
        return None
    extra = (overall - vanilla) / (100.0 - vanilla) * 100.0
    return int(min(99, max(1, half_up(extra))))


# ---------------------------------------------------------------------------
# anchors: where each fragment goes
# ---------------------------------------------------------------------------

@dataclass
class Anchor:
    conn: ET.Element          # the connector to insert into
    index: int                # insert before this position
    host: str                 # "selector" or "sequence"
    info: Dict[str, object]   # facts about the spot (e.g. the vanilla flank chance)


def _top_selector(tree: ET.Element, name: str) -> ET.Element:
    root = tree.find("Node")
    sel = kids(root)[0] if root is not None and kids(root) else None
    if sel is None or short(sel) != "SelectorLinear" or connector(sel) is None:
        raise PatchError(f"{name}: top-level selector not found (not the shipped layout)")
    return connector(sel)


def _anchor_motivation_ref(motivation: str, ref: str) -> Callable[[ET.Element, str], Anchor]:
    def find(tree: ET.Element, name: str) -> Anchor:
        top = _top_selector(tree, name)
        hits = []
        for i, ch in enumerate(top.findall("Node")):
            if short(ch) != "ConditionHasMotivation" or enum_name(ch.get("MotivationType", "")) != motivation:
                continue
            t = kids(ch, "ConditionTrue")
            if len(t) == 1 and t[0].get("ReferenceFilename", "").lower() == ref.lower():
                hits.append(i)
        if len(hits) != 1:
            raise PatchError(f"{name}: expected one '{motivation} -> {ref}' branch, found {len(hits)}")
        return Anchor(top, hits[0], "selector", {})
    return find


def _anchor_killtrap_debug(tree: ET.Element, name: str) -> Anchor:
    hits = []
    for node in retail_nodes(tree):
        if short(node) != "SelectorLinear":
            continue
        for i, ch in enumerate(kids(node)):
            if short(ch) == "ConditionDebugMenuLinkTest" and \
               ch.get("In_Game_Menu_Text", "").strip().lower() == "killtraps to end backstage":
                hits.append((connector(node), i))
    if len(hits) != 1:
        raise PatchError(f"{name}: expected one 'killtraps to end backstage' branch, found {len(hits)}")
    return Anchor(hits[0][0], hits[0][1], "selector", {})


def _vanilla_flank_chance(sel: ET.Element) -> Optional[int]:
    """In a vanilla arming selector, the percentage on the branch that sets the flank flag."""
    for sp in sel.iter("Node"):
        if short(sp) != "SelectorPercentage":
            continue
        for dec in kids(sp):
            for act in dec.iter("Node"):
                if short(act) == "ActionSetLogicCharacterFlags" and act.get("Flag") == "True" and \
                   enum_name(act.get("FlagType", "")) == FLANK_FLAG:
                    try:
                        return int(float(dec.get("PercentagePass", "")))
                    except ValueError:
                        return None
    return None


def _anchor_after_flank_roll(ability: str) -> Callable[[ET.Element, str], Anchor]:
    def find(tree: ET.Element, name: str) -> Anchor:
        hits = []
        for seq in retail_nodes(tree):
            if short(seq) != "SequenceLinear":
                continue
            for i, sel in enumerate(kids(seq)):
                if short(sel) != "SelectorLinear" or not kids(sel):
                    continue
                first = kids(sel)[0]
                if short(first) != "ConditionAlienIsAllowed" or enum_name(first.get("AlienAction", "")) != ability:
                    continue
                chance = _vanilla_flank_chance(sel)
                if chance is not None:
                    hits.append((connector(seq), i + 1, chance))
        if len(hits) != 1:
            raise PatchError(f"{name}: expected one vanilla flank roll for {ability}, found {len(hits)}")
        conn, index, chance = hits[0]
        return Anchor(conn, index, "sequence", {"vanilla_chance": chance, "ability": ability})
    return find


@dataclass(frozen=True)
class Insertion:
    key: str            # behaviour key in the config
    slot: str           # unique id of this placement
    tree: str           # tree it goes into (lower-case stem)
    find: Callable[[ET.Element, str], Anchor]
    where: str


INSERTIONS: List[Insertion] = [
    Insertion("watcher", "watcher", "alien_behave",
              _anchor_motivation_ref("SUSPECT_TARGET_RESPONSE_MOTIVATION", "alien_suspect_target_response.xml"),
              "before the vanilla suspect response"),
    Insertion("drop_and_vanish", "drop_and_vanish", "alien_behave",
              _anchor_motivation_ref("BACKSTAGE_STALK_MOTIVATION", "alien_backstage_stalk.xml"),
              "before the vanilla backstage stalk"),
    Insertion("ceiling_trap", "ceiling_trap", "alien_backstage_stalk", _anchor_killtrap_debug,
              "before the debug-only 'killtraps to end backstage' branch"),
    Insertion("flank", "flank_threat_aware", "alien_threat_aware",
              _anchor_after_flank_roll("WILL_FLANK_FROM_THREAT_AWARE"), "after the vanilla flank roll"),
    Insertion("flank", "flank_attack", "alien_attack_core",
              _anchor_after_flank_roll("WILL_FLANK"), "after the vanilla flank roll"),
]
TARGET_TREES = sorted({i.tree for i in INSERTIONS})

# make(insertion, anchor) -> a rendered fragment, or None to leave this one out
FragmentMaker = Callable[[Insertion, Anchor], Optional[ET.Element]]


def strip_all(trees: Dict[str, ET.Element]) -> List[str]:
    """Take every Real Xeno node out of every tree. Returns a log line per tree that had some."""
    log = []
    for name, tree in trees.items():
        n = strip_claude(tree)
        if n:
            log.append(f"{name}: removed {n} Real Xeno node(s) from an earlier install")
    return log


def patch_trees(trees: Dict[str, ET.Element], make: FragmentMaker) -> List[str]:
    """Insert the fragments into trees that hold no Real Xeno nodes yet."""
    log: List[str] = []
    for name in TARGET_TREES:
        if name not in trees:
            raise PatchError(f"tree '{name}' is missing from the behaviour directory")
    if any(claude_roots(t) for t in trees.values()):
        raise PatchError("internal error: trees must be stripped before patching")

    # find every anchor before changing anything, so a failure leaves the trees untouched
    placed: List[Tuple[Insertion, Anchor, ET.Element]] = []
    for ins in INSERTIONS:
        anchor = ins.find(trees[ins.tree], ins.tree)
        frag = make(ins, anchor)
        if frag is None:
            log.append(f"{ins.tree}: {ins.slot} left out")
            continue
        if anchor.host == "sequence":
            last = kids(frag)[-1] if kids(frag) else None
            if short(frag) != "SelectorLinear" or last is None or short(last) != "ActionSuccess":
                raise PatchError(f"{frag.get('Name')}: goes into a sequence, so it must be a selector ending in ActionSuccess")
        placed.append((ins, anchor, frag))

    # insert from the highest position down so earlier positions stay valid
    for ins, anchor, frag in sorted(placed, key=lambda p: p[1].index, reverse=True):
        anchor.conn.insert(anchor.index, copy.deepcopy(frag))
    for ins, anchor, frag in placed:
        log.append(f"{ins.tree}: {frag.get('Name')} {ins.where}")
    return log


def additions_only(before: Dict[str, object], files_before: List[str],
                   trees: Dict[str, ET.Element], files_after: List[str]) -> List[str]:
    """Prove the patch only added nodes: with the mod's nodes taken out again, every tree is as it was."""
    problems = []
    if files_before != files_after:
        problems.append("the list or order of trees in the behaviour directory changed")
    for name, tree in trees.items():
        probe = copy.deepcopy(tree)
        strip_claude(probe)
        if signature(probe) != before.get(name):
            problems.append(f"{name}: a vanilla node was changed")
    return problems


# ---------------------------------------------------------------------------
# validation of everything the mod added
# ---------------------------------------------------------------------------

def _number(v: str) -> Optional[float]:
    try:
        return float(v)
    except ValueError:
        return None


def validate(trees: Dict[str, ET.Element], vocab: Vocabulary, gate_value: Optional[str] = None) -> List[str]:
    """Problems with the mod's nodes and with tree references (empty list = OK)."""
    problems: List[str] = []
    names = set(trees)

    for name, tree in trees.items():
        for n in tree.iter("Node"):
            ref = n.get("ReferenceFilename")
            if ref is not None and Path(ref).stem.lower() not in names:
                problems.append(f"{name}: reference to missing tree {ref}")
        for root in claude_roots(tree):
            problems += _validate_root(root, name, vocab, gate_value)

    for t in PRIVATE_TIMERS:
        if t in vocab.creature_timers:
            problems.append(f"the mod's private timer {t} is already used by one of the creature's own trees")
    return problems


def _validate_root(root: ET.Element, tree: str, vocab: Vocabulary, gate_value: Optional[str]) -> List[str]:
    where = f"{tree}/{root.get('Name')}"
    problems: List[str] = []

    # 1. shape: a named selector whose first child is the difficulty gate; nothing but
    #    ActionSuccess may sit beside the gate, and the gate only has a ConditionTrue side
    top = kids(root)
    if short(root) != "SelectorLinear" or not top or cls(top[0]) != GAME_IS_DIFFICULTY:
        return [f"{where}: must be a SelectorLinear whose first child is ConditionGameIsDifficulty"]
    gate = top[0]
    if [c.get("Identifier") for c in gate.findall("Connector")] != ["ConditionTrue"] or len(kids(gate, "ConditionTrue")) != 1:
        problems.append(f"{where}: the difficulty gate must have exactly one ConditionTrue child")
    if gate_value is not None and gate.get("Difficulty") != gate_value:
        problems.append(f"{where}: gate is {gate.get('Difficulty')}, expected {gate_value}")
    for extra in top[1:]:
        if short(extra) != "ActionSuccess":
            problems.append(f"{where}: {short(extra)} is outside the difficulty gate")
    gates = [n for n in root.iter("Node") if cls(n) == GAME_IS_DIFFICULTY]
    if len(gates) != 1:
        problems.append(f"{where}: expected one difficulty gate, found {len(gates)}")

    # 2. every node
    parents = {c: p for p in root.iter() for c in p}
    for n in root.iter("Node"):
        c = short(n)
        if not cls(n).startswith(NODES):
            problems.append(f"{where}: {cls(n)} is not a LegendPlugin node")
            continue
        for conn in n.findall("Connector"):
            if conn.get("Identifier") not in CONNECTORS:
                problems.append(f"{where}: {c} has an unknown connector {conn.get('Identifier')}")
            if not conn.findall("Node"):
                problems.append(f"{where}: {c} has an empty {conn.get('Identifier')} connector")
        if c not in vocab.classes and c not in NEW_CLASSES:
            problems.append(f"{where}: node class {c} is not used by any of the game's trees")
            continue
        if c.startswith("Action") and c not in ALLOWED_ACTIONS:
            problems.append(f"{where}: {c} is not an action the mod is allowed to take")
        if c.startswith("Decorator") and c not in ALLOWED_DECORATORS:
            problems.append(f"{where}: {c} is not a decorator the mod is allowed to use")
        if c.startswith(("Selector", "Sequence")) and c not in ALLOWED_COMPOSITES:
            problems.append(f"{where}: {c} is not a composite the mod is allowed to use")
        if n.get("ReferenceFilename") is not None:
            problems.append(f"{where}: mod nodes may not reference other trees")
        if "Name" in n.attrib and not NAME_RE.match(n.get("Name", "")):
            problems.append(f"{where}: node name '{n.get('Name')}' is too long or has odd characters")

        allowed_attrs = vocab.attrs.get(c, set()) | NEW_CLASSES.get(c, set())
        for k, v in n.attrib.items():
            if k in ("Class", "Name"):
                continue
            if k not in allowed_attrs:
                problems.append(f"{where}: {c} has no attribute {k} in the game's trees")
                continue
            shipped = vocab.values.get((c, k), set())
            if ENUM_RE.match(v) or vocab.is_enum_attr(c, k) or (c, k) in ALLOWED_EXTRA:
                ok = v in shipped
                if not ok and enum_name(v) in ALLOWED_EXTRA.get((c, k), set()):
                    try:
                        ok = v == vocab.resolve(k, enum_name(v))
                    except PatchError:
                        ok = False
                if not ok:
                    problems.append(f"{where}: {c} {k}=\"{v}\" is not how the game's trees use this node")
            elif vocab.is_bool_attr(c, k):
                if v not in ("True", "False"):
                    problems.append(f"{where}: {c} {k}=\"{v}\" must be True or False")
            elif k in POSITIVE_NUMBERS or k in NON_NEGATIVE_NUMBERS or k == "PercentagePass":
                x = _number(v)
                if x is None or (k in POSITIVE_NUMBERS and x <= 0) or (k in NON_NEGATIVE_NUMBERS and x < 0):
                    problems.append(f"{where}: {c} {k}=\"{v}\" is not a usable number")

        # 3. the mod may read any timer or flag but only write its own timers and the flank flag
        if c in TIMER_WRITERS and enum_name(n.get("TimerType", "")) not in PRIVATE_TIMERS:
            problems.append(f"{where}: {c} writes the game's own timer {n.get('TimerType')}")
        if c == "ActionSetLogicCharacterFlags" and \
           (enum_name(n.get("FlagType", "")) != FLANK_FLAG or n.get("Flag") != "True"):
            problems.append(f"{where}: the only flag the mod may set is {FLANK_FLAG}=True")

        # 4. percentages are only ever used the way the game uses them
        if c == "DecoratorPercentage":
            p = parents.get(parents.get(n))
            if p is None or short(p) != "SelectorPercentage":
                problems.append(f"{where}: DecoratorPercentage must sit directly under a SelectorPercentage")
        if c == "SelectorPercentage":
            ch = kids(n)
            pcts = [_number(x.get("PercentagePass", "")) for x in ch]
            if len(ch) != 2 or any(short(x) != "DecoratorPercentage" for x in ch) or None in pcts or \
               any(p != int(p) or not 1 <= p <= 99 for p in pcts) or sum(pcts) != 100:
                problems.append(f"{where}: SelectorPercentage needs two DecoratorPercentage children that add up to 100")
    return problems


def summary(trees: Dict[str, ET.Element]) -> Dict[str, List[str]]:
    """Per tree, the names of the Real Xeno nodes inserted into it."""
    out: Dict[str, List[str]] = {}
    for name, tree in trees.items():
        roots = [r.get("Name", "") for r in claude_roots(tree)]
        if roots:
            out[name] = roots
    return out


def gate_values(trees: Dict[str, ET.Element]) -> Set[str]:
    return {n.get("Difficulty", "") for t in trees.values() for r in claude_roots(t)
            for n in r.iter("Node") if cls(n) == GAME_IS_DIFFICULTY}


def outline(node: ET.Element, depth: int = 0) -> List[str]:
    """Readable indented listing of a subtree (used by the diagnose command)."""
    lines: List[str] = []
    if node.tag == "Node":
        attrs = " ".join(f"{k}={v}" for k, v in node.attrib.items() if k != "Class")
        lines.append("  " * depth + short(node) + (f" [{attrs}]" if attrs else ""))
        depth += 1
    elif node.tag == "Connector" and node.get("Identifier") != "GenericChildren":
        lines.append("  " * depth + f"<{node.get('Identifier')}>")
    for c in node:
        lines += outline(c, depth)
    return lines
