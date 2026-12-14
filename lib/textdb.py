"""
Minimal, in-place editor for Alien: Isolation localisation files
(DATA/TEXT/<LANGUAGE>/*.TXT).

Format (as read by CathodeLib's TextDB):  [KEY] then {value}, repeated.
A value may contain one level of nested {braces}. Files are usually UTF-16 LE
with a BOM. This editor only rewrites the characters inside the braces of the
entries it changes, so everything else in the file stays byte-for-byte as it was.
"""
from __future__ import annotations

import re
from dataclasses import dataclass
from typing import Dict, Iterable, List, Set, Tuple


@dataclass
class Entry:
    key: str
    value: str
    start: int  # index of first value char (after '{')
    end: int    # index of closing '}'


def decode(data: bytes) -> Tuple[str, str, bytes]:
    """Return (text, codec, bom)."""
    if data.startswith(b"\xff\xfe"):
        return data[2:].decode("utf-16-le"), "utf-16-le", b"\xff\xfe"
    if data.startswith(b"\xfe\xff"):
        return data[2:].decode("utf-16-be"), "utf-16-be", b"\xfe\xff"
    if data.startswith(b"\xef\xbb\xbf"):
        return data[3:].decode("utf-8"), "utf-8", b"\xef\xbb\xbf"
    try:
        return data.decode("utf-8"), "utf-8", b""
    except UnicodeDecodeError:
        return data.decode("cp1252"), "cp1252", b""


def parse(text: str) -> List[Entry]:
    entries: List[Entry] = []
    state = "none"
    key_chars: List[str] = []
    key = ""
    vstart = 0
    nested = False
    for i, ch in enumerate(text):
        if state == "id":
            if ch == "]":
                key = "".join(key_chars)
                key_chars = []
                state = "none"
            else:
                key_chars.append(ch)
            continue
        if state == "value":
            if ch == "{":
                nested = True
            elif ch == "}":
                if nested:
                    nested = False
                else:
                    entries.append(Entry(key, text[vstart:i], vstart, i))
                    state = "none"
            continue
        # state == none
        if ch == "[":
            state = "id"
            key_chars = []
        elif ch == "{":
            state = "value"
            vstart = i + 1
            nested = False
    return entries


def replace_values(text: str, changes: Dict[str, str]) -> Tuple[str, List[str]]:
    """Replace the values of the given keys. Returns (new_text, changed_keys)."""
    entries = [e for e in parse(text) if e.key in changes]
    out = text
    changed = []
    for e in sorted(entries, key=lambda e: e.start, reverse=True):
        new = changes[e.key]
        if "{" in new or "}" in new:
            raise ValueError("replacement text may not contain braces")
        if e.value != new:
            out = out[:e.start] + new + out[e.end:]
            changed.append(e.key)
    return out, sorted(changed)


def encode(text: str, codec: str, bom: bytes) -> bytes:
    return bom + text.encode(codec)


# ---------------------------------------------------------------------------
# Finding the difficulty menu entries
# ---------------------------------------------------------------------------
# The game's key names for the difficulty menu are not documented, so they are
# recognised by what they are rather than by a hard-coded name: an entry whose
# English text is exactly the difficulty's name, and that either has DIFF in
# its key or belongs to a family (the same key with the other difficulties'
# names in it holds the other difficulties' names).



DESCRIPTION_WORDS = {"DESC", "DESCRIPTION", "INFO", "TOOLTIP"}


def segments(key: str) -> List[str]:
    return [s for s in re.split(r"[^A-Z0-9]+", key.upper()) if s]


def find_menu_keys(entries: Iterable[Tuple[str, str]], slot: str, tokens: Dict[str, List[str]],
                   names: Dict[str, List[str]]) -> Tuple[Set[str], Set[str], List[str]]:
    """Return (name keys, description keys, notes) for a difficulty slot.

    entries: (key, English value) pairs.  tokens: words that stand for each slot inside a key.
    names: the English menu names each slot may have.
    """
    values: Dict[str, str] = {}
    for k, v in entries:
        values.setdefault(k, v)
    upper = {k.upper(): k for k in values}
    want = {n.lower() for n in names[slot]}
    all_names = {n.lower() for ns in names.values() for n in ns}
    notes: List[str] = []
    name_keys: Set[str] = set()

    def family_size(key: str) -> int:
        """How many other difficulties have a sibling key holding their own name."""
        found = 0
        ku = key.upper()
        for tok in tokens[slot]:
            if tok not in segments(ku):
                continue
            for other, other_tokens in tokens.items():
                if other == slot:
                    continue
                for ot in other_tokens:
                    sib = re.sub(r"(?<![A-Z0-9])" + re.escape(tok) + r"(?![A-Z0-9])", ot, ku)
                    real = upper.get(sib)
                    if real and values[real].strip().lower() in {n.lower() for n in names[other]}:
                        found += 1
                        break
        return found

    for k, v in values.items():
        if v.strip().lower() not in want:
            continue
        fam = family_size(k)
        if "DIFF" in k.upper() or fam >= 2:
            name_keys.add(k)
        else:
            notes.append(f"'{k}' also reads \"{v.strip()}\" but does not look like the difficulty menu entry: left alone")

    # A description entry is a name entry's key with one marker word added and nothing else:
    # AI_UI_MENU_DIFF_NOVICE -> AI_UI_MENU_DIFF_DESC_NOVICE. Anything looser also catches achievement
    # text and variants such as ..._DESC_HARD_B.
    desc_keys: Set[str] = set()
    name_segments = [segments(nk) for nk in name_keys]
    for k, v in values.items():
        text = v.strip()
        if k in name_keys or not text or text.lower() in all_names:
            continue
        segs = segments(k)
        for i, word in enumerate(segs):
            if word in DESCRIPTION_WORDS and (segs[:i] + segs[i + 1:]) in name_segments:
                desc_keys.add(k)
                break
    return name_keys, desc_keys, notes
