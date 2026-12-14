"""
Alien: Isolation binary XML (BML) reader/writer.

A Python port of the BML converter by WRS (xentax.com), as shipped inside
OpenCAGE's ConfigEditor ("BML Scripts/BML.cs" and "AlienString.cs"). That
converter is what OpenCAGE used for years to write the DIFFICULTYSETTINGS and
behaviour-tree BML files the game loads, so the layout written here matches it.

Layout (all little-endian):
    0x00  "xml\\0"
    0x04  u32 block1   (end of node blob + 1; pool 1 starts at block1 + 1)
    0x08  u32 block2   (pool 2 start)
    0x0C  u32 block3   (end of pool 2; file is block3 + 1 bytes)
    0x10  node blob, nodes stored breadth-first (level order)
    pool 1: NUL-terminated names / attribute names / attribute values
    pool 2: NUL-terminated inner text and line endings

Node record:
    u32 text_offset
    u32 flags  (bits 0-7 attribute count, 8-10 info, 11-31 child count)
    (u32 name_offset, u32 value_offset) * attribute count
    info 0     : u32 child_offset
    info 1     : u32 end_offset, u32 child_offset
    info 2 / 6 : u32 end_offset, [u32 child_offset if children]
    info 3 / 7 : u32 inner_offset, u32 end2_offset, [u32 child_offset if children]
"""
from __future__ import annotations

import struct
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

# Every byte maps to exactly one character and back, so strings this module does
# not change are written out byte-for-byte as they were read, whatever code page
# the file was authored in. (Everything the mod adds is plain ASCII.)
ENCODING = "latin-1"
MAX_DEPTH = 400      # retail behaviour trees nest about 50 deep
MAGIC = b"xml\0"
HEADER_SIZE = 16
CRLF = "\r\n"


class BMLError(Exception):
    pass


@dataclass
class Node:
    text: str
    attributes: List[Tuple[str, str]] = field(default_factory=list)
    children: List["Node"] = field(default_factory=list)
    inner: Optional[str] = None
    end: Optional[str] = None
    end2: Optional[str] = None
    info: int = 0
    depth: int = 0
    offset: int = 0

    # ---- size / flags -------------------------------------------------
    def size(self) -> int:
        s = 4 + 4 + 8 * len(self.attributes)
        if self.info == 0:
            s += 4
        elif self.info == 1:
            s += 8
        elif self.info in (2, 6):
            s += 4 + (4 if self.children else 0)
        elif self.info in (3, 7):
            s += 8 + (4 if self.children else 0)
        else:
            raise BMLError(f"unsupported node info {self.info}")
        return s

    def fixup(self, last_child: bool) -> None:
        if len(self.attributes) > 0xFF:
            raise BMLError(f"<{self.text}> has more than 255 attributes")
        if self.text == "?xml":
            if not self.attributes:
                self.info = 0
            else:
                if self.end is None:
                    self.end = CRLF
                self.info = 1
        elif self.inner is not None:
            self.info = 3 if last_child else 7
            if self.end2 is None:
                self.end2 = CRLF
        else:
            self.info = 2 if last_child else 6
            if self.end is None:
                self.end = CRLF


# ---------------------------------------------------------------------------
# Reading
# ---------------------------------------------------------------------------

def _cstr(data: bytes, off: int) -> str:
    if not 0 <= off < len(data):
        raise BMLError(f"string offset {off} out of range")
    end = data.find(b"\0", off)
    if end < 0:
        raise BMLError(f"unterminated string at {off}")
    return data[off:end].decode(ENCODING)


def _read_node(data: bytes, pos: int, depth: int) -> Tuple[Node, int, int]:
    u32 = lambda p: struct.unpack_from("<I", data, p)[0]
    text = _cstr(data, u32(pos)); pos += 4
    flags = u32(pos); pos += 4
    n_attr = flags & 0xFF
    info = (flags >> 8) & 0x7
    n_children = (flags >> 11) & 0x1FFFFF
    node = Node(text=text, info=info, depth=depth)
    for _ in range(n_attr):
        node.attributes.append((_cstr(data, u32(pos)), _cstr(data, u32(pos + 4))))
        pos += 8
    child_offset = 0
    if info == 0:
        child_offset = u32(pos); pos += 4
    elif info == 1:
        node.end = _cstr(data, u32(pos)); child_offset = u32(pos + 4); pos += 8
    elif info in (2, 6):
        node.end = _cstr(data, u32(pos)); pos += 4
        if n_children:
            child_offset = u32(pos); pos += 4
    elif info in (3, 7):
        node.inner = _cstr(data, u32(pos)); node.end2 = _cstr(data, u32(pos + 4)); pos += 8
        if n_children:
            child_offset = u32(pos); pos += 4
    else:
        raise BMLError(f"unsupported node info {info} at {pos}")
    node.offset = child_offset
    return node, pos, n_children


def _read_wrapper(data: bytes, pos: int, depth: int) -> Tuple[Node, int]:
    if depth > MAX_DEPTH:
        raise BMLError("BML nests deeper than any real file (corrupt child offsets?)")
    node, after, n_children = _read_node(data, pos, depth)
    if node.offset != 0 and n_children:
        if not HEADER_SIZE <= node.offset < len(data):
            raise BMLError(f"child offset {node.offset} out of range")
        cpos = node.offset
        for _ in range(n_children):
            child, cpos = _read_wrapper(data, cpos, depth + 1)
            node.children.append(child)
    return node, after


def read_bml(data: bytes) -> Node:
    if len(data) < HEADER_SIZE + 12 or data[:4] != MAGIC:
        raise BMLError("not a BML file (bad magic)")
    b1, b2, b3 = struct.unpack_from("<III", data, 4)
    if not (b1 < b2 < b3 < len(data)):
        raise BMLError("corrupt BML header")
    try:
        root, pos, n_children = _read_node(data, HEADER_SIZE, 0)
        if root.text != "?xml" or n_children < 1:
            raise BMLError("BML root is not an XML declaration")
        doc, _ = _read_wrapper(data, pos, 1)
    except (struct.error, RecursionError) as e:
        raise BMLError(f"corrupt BML ({e})") from None
    root.children = [doc]
    return root


# ---------------------------------------------------------------------------
# Writing
# ---------------------------------------------------------------------------

def _fixup_all(node: Node, last: bool, depth: int) -> None:
    node.depth = depth
    node.fixup(last)
    # Retail files written by Creative Assembly's tools store the document
    # element with info 1 (end + child offset) rather than the converter's 2.
    # Both decode identically; matching retail makes untouched files
    # round-trip byte-for-byte.
    if depth == 1 and node.inner is None:
        node.info = 1
        if node.end is None:
            node.end = CRLF
    for i, c in enumerate(node.children):
        _fixup_all(c, i == len(node.children) - 1, depth + 1)


def _level_order(root: Node) -> List[Node]:
    out, level = [], [root]
    while level:
        out.extend(level)
        level = [c for n in level for c in n.children]
    return out


def _pools(nodes: List[Node]):
    p1, p2 = set(), set()
    for n in nodes:
        p1.add(n.text)
        for k, v in n.attributes:
            p1.add(k); p1.add(v)
        if n.info in (1, 2, 6):
            p2.add(n.end)
        elif n.info in (3, 7):
            p2.add(n.inner); p2.add(n.end2)

    def build(strings):
        offs, blob, cur = {}, bytearray(), 0
        for s in sorted(strings):
            raw = s.encode(ENCODING) + b"\0"
            offs[s] = cur
            blob += raw
            cur += len(raw)
        return offs, bytes(blob)

    return build(p1), build(p2)


def write_bml(root: Node) -> bytes:
    _fixup_all(root, True, 0)
    nodes = _level_order(root)
    node_size = sum(n.size() for n in nodes)
    (o1, p1), (o2, p2) = _pools(nodes)

    block1 = HEADER_SIZE + node_size + 1
    block2 = block1 + 1 + len(p1)
    block3 = block2 + len(p2)
    file_size = block3 + 1
    of1, of2 = block1 + 1, block2

    # child offsets: children of each parent are contiguous in the next level
    pos = HEADER_SIZE
    starts = {}
    for n in nodes:
        starts[id(n)] = pos
        pos += n.size()
    for n in nodes:
        n.offset = starts[id(n.children[0])] if n.children else 0

    out = bytearray(file_size)
    out[0:4] = MAGIC
    struct.pack_into("<III", out, 4, block1, block2, block3)
    w = HEADER_SIZE
    s1 = lambda s: of1 + o1[s]
    s2 = lambda s: of2 + o2[s]
    for n in nodes:
        flags = (len(n.attributes) & 0xFF) | ((n.info & 7) << 8) | ((len(n.children) & 0x1FFFFF) << 11)
        struct.pack_into("<II", out, w, s1(n.text), flags); w += 8
        for k, v in n.attributes:
            struct.pack_into("<II", out, w, s1(k), s1(v)); w += 8
        if n.info == 0:
            struct.pack_into("<I", out, w, n.offset); w += 4
        elif n.info == 1:
            struct.pack_into("<II", out, w, s2(n.end), n.offset); w += 8
        elif n.info in (2, 6):
            struct.pack_into("<I", out, w, s2(n.end)); w += 4
            if n.children:
                struct.pack_into("<I", out, w, n.offset); w += 4
        else:
            struct.pack_into("<II", out, w, s2(n.inner), s2(n.end2)); w += 8
            if n.children:
                struct.pack_into("<I", out, w, n.offset); w += 4
    assert w == HEADER_SIZE + node_size
    out[of1:of1 + len(p1)] = p1
    out[of2:of2 + len(p2)] = p2
    return bytes(out)


# ---------------------------------------------------------------------------
# ElementTree bridge
# ---------------------------------------------------------------------------
# Retail files keep their original indentation in the end / end2 / inner
# strings. `Origin` remembers which Node each element came from, so writing a
# document back reuses those strings: everything that was not changed comes out
# byte-for-byte as it went in, and only new or edited elements differ.

Origin = Dict[int, Node]


def to_element(root: Node, origin: Optional[Origin] = None) -> Tuple[ET.Element, List[Tuple[str, str]]]:
    """Return (document element, xml declaration attributes)."""
    def conv(n: Node) -> ET.Element:
        e = ET.Element(n.text, dict(n.attributes))
        if n.inner is not None and n.inner.strip() != "":
            e.text = n.inner
        if origin is not None:
            origin[id(e)] = n
        for c in n.children:
            e.append(conv(c))
        return e
    return conv(root.children[0]), list(root.attributes)


def from_element(doc: ET.Element, declaration: Optional[List[Tuple[str, str]]] = None,
                 origin: Optional[Origin] = None) -> Node:
    declaration = declaration if declaration is not None else [("version", "1.0"), ("encoding", "utf-8")]

    def conv(e: ET.Element) -> Node:
        n = Node(text=e.tag, attributes=list(e.attrib.items()))
        src = origin.get(id(e)) if origin is not None else None
        if src is not None:
            n.end, n.end2, n.inner = src.end, src.end2, src.inner
        if e.text is not None and e.text.strip() != "":
            n.inner = e.text                       # a (possibly edited) value
            if n.end2 is None:
                n.end2 = CRLF
        elif n.inner is not None and n.inner.strip() != "":
            n.inner = None                         # the value was removed
        for c in e:
            if isinstance(c.tag, str):
                n.children.append(conv(c))
        return n

    root = Node(text="?xml", attributes=list(declaration))
    root.children = [conv(doc)]
    return root


def load_bytes(data: bytes) -> Tuple[ET.Element, List[Tuple[str, str]], Origin]:
    origin: Origin = {}
    doc, decl = to_element(read_bml(data), origin)
    return doc, decl, origin


def dump_bytes(doc: ET.Element, declaration=None, origin: Optional[Origin] = None) -> bytes:
    return write_bml(from_element(doc, declaration, origin))


def load(path) -> Tuple[ET.Element, List[Tuple[str, str]]]:
    with open(path, "rb") as f:
        return to_element(read_bml(f.read()))


def element_signature(e: ET.Element):
    """Order-sensitive structural signature for equality tests."""
    return (e.tag, tuple(e.attrib.items()), (e.text or "").strip(),
            tuple(element_signature(c) for c in e))
