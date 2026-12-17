"""
lib-spfxd — CLDR collation tailoring builder (used by tools/gen-collation.py).

The root collation (CLDR allkeys) is laid out in a spaced weight space and
represented as ordered node lists, one for primaries, one list of
secondaries per primary and one list of tertiaries per (primary,
secondary).  A tailoring's rules (UTS #35 Part 5 syntax) insert nodes into
those lists; weights for inserted nodes are assigned at the end, spread
evenly over the gap between their fixed neighbours.  Collation elements
are therefore triples of node references while rules are applied and
integers afterwards.

Weight layout (identical for every locale, so root entries are shared):
  primary   32 bits: root regular primaries (i+1) << 15 in sorted order,
            a wide gap after [last regular] (for e.g. 40 000 pinyin-sorted
            Han characters), implicit weights from IMPLICIT_BASE, trailing
            weights (U+FFFD, U+FFFF) at the top
  secondary 16 bits: root value * 64
  tertiary  14 bits: root value * 256; bits 15..14 hold the case of the CE
            (00 lower, 01 mixed, 10 upper), which only [caseFirst upper]
            uses: it orders upper < mixed < lower before the tertiary
            weight, as ICU does (tertiary_key)

Supported syntax: resets (&x, &[before 1|2|3]x, &[last regular],
&[first|last primary ignorable]), relations < << <<< <<<< = and their
star forms, contractions, expansions (/), prefix contexts (|), quoting,
\\u/\\U escapes, comments, and the options [import], [reorder],
[caseFirst upper|off], [strength n]; [optimize], [suppressContractions]
and [normalization] only affect performance and are accepted and ignored
(input is always normalized to NFD).  Quaternary relations (<<<<) are
treated as identical at strength 3; the identical-level code point
comparison then orders them.
"""
import re

from uca import Table, Collator, is_core_han

IMPLICIT_BASE = 0x60000000
TRAILING_BASE = 0x7F000000
UPPER_FLAG = 0x8000
MIXED_FLAG = 0x4000
CASE_MASK = 0xC000
TER_MASK = 0x3FFF
COMMON_SEC = 0x20
COMMON_TER = 0x02


def sec_w(s):
    """Root secondary -> 16-bit weight.  A 32 768-slot gap directly above
    the common weight receives tailored secondaries (as in ICU, a tailored
    secondary difference sorts below every root diacritic), 64 slots sit
    between other root secondaries."""
    if s <= COMMON_SEC:
        return s * 64
    return COMMON_SEC * 64 + 0x8000 + (s - COMMON_SEC) * 64


def ter_w(t):
    """Root tertiary -> 15-bit weight, with an 8 192-slot gap above common."""
    if t <= COMMON_TER:
        return t * 256
    return COMMON_TER * 256 + 0x2000 + (t - COMMON_TER) * 256


def ter_root(w):
    """Inverse of ter_w for root weights (None for tailored weights)."""
    if w <= COMMON_TER * 256:
        return w // 256 if w % 256 == 0 else None
    w -= COMMON_TER * 256 + 0x2000
    return COMMON_TER + w // 256 if w >= 0 and w % 256 == 0 else None
def case_of(text):
    """Case bits of a tailored string: upper if its cased letters are all
    uppercase, mixed if it has both, else lower (ICU's rule)."""
    up = any(c.isupper() for c in text)
    lo = any(c.islower() for c in text)
    return MIXED_FLAG if up and lo else UPPER_FLAG if up else 0


def tertiary_key(t, case_upper):
    """The tertiary weight compared at level 3: without caseFirst the case
    bits are ignored; with [caseFirst upper] upper < mixed < lower."""
    w = t & TER_MASK
    if not case_upper or not w:
        return w
    c = t & CASE_MASK
    return w | ((0 if c == UPPER_FLAG else 1 if c == MIXED_FLAG else 2) << 14)


# UTS #10 tertiary weights that mark uppercase variants
UPPER_TERTIARIES = {0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0E, 0x11, 0x12, 0x1D}


class Node:
    __slots__ = ("weight", "children", "root", "prev", "next")

    def __init__(self, weight=None, root=False):
        self.weight = weight
        self.children = None    # secondaries of a primary, tertiaries of a secondary
        self.root = root
        self.prev = self.next = None   # primary order (a linked list: O(1) inserts)


def link_after(a, n):
    n.prev, n.next = a, a.next
    if a.next:
        a.next.prev = n
    a.next = n


def link_before(b, n):
    n.next, n.prev = b, b.prev
    if b.prev:
        b.prev.next = n
    b.prev = n


def is_lead(p):
    return 0xFB00 <= p <= 0xFBFF


def split_implicit(ces):
    """Yield ('ce', ce) and ('implicit', lead, trail, s, t) items: a lead
    primary (FB00-FBFF) followed by an (x, 0, 0) trail is one implicit
    weight; trail values overlap real primaries numerically."""
    i = 0
    while i < len(ces):
        p, s, t = ces[i]
        if is_lead(p) and i + 1 < len(ces) and ces[i + 1][1] == 0 and ces[i + 1][2] == 0:
            yield ("implicit", p, ces[i + 1][0], s, t)
            i += 2
        else:
            yield ("ce", ces[i])
            i += 1


class Space:
    """Root weights as node lists."""

    def __init__(self, root_table):
        prims = set()
        for ces in root_table.map.values():
            for item in split_implicit(ces):
                if item[0] == "ce" and item[1][0]:
                    prims.add(item[1][0])
        prims = sorted(prims)
        regular = [p for p in prims if p < 0xFB00]
        trailing = [p for p in prims if p >= 0xFB00]
        self.pmap = {}
        self.head = Node(0, True)            # sentinel below every primary
        last = self.head
        for i, p in enumerate(regular):
            n = Node((i + 1) << 15, True)
            self.pmap[p] = n
            link_after(last, n)
            last = n
        self.last_regular = last
        self.implicit_start = Node(IMPLICIT_BASE, True)
        link_after(last, self.implicit_start)
        last = self.implicit_start
        for i, p in enumerate(trailing):
            n = Node(TRAILING_BASE + (i << 16), True)
            self.pmap[p] = n
            link_after(last, n)
            last = n
        self.tail = Node(0xFFFFFFFF, True)   # sentinel above every primary
        link_after(last, self.tail)
        self.ignorable = Node(0, True)       # primary 0
        self.pmap[0] = self.ignorable
        self.implicit_nodes = {}
        # secondaries per primary, tertiaries per (primary, secondary)
        for ces in root_table.map.values():
            for item in split_implicit(ces):
                if item[0] == "ce":
                    self._root_triple(*item[1])
                else:
                    self.implicit_triple(*item[1:])
        self.first_primary_ignorable = None

    def _root_triple(self, p, s, t):
        pn = self.pmap[p]
        if pn.children is None:
            pn.children = []
        sn = next((x for x in pn.children if x.weight == sec_w(s)), None)
        if sn is None:
            sn = Node(sec_w(s), True)
            sn.children = []
            pn.children.append(sn)
            pn.children.sort(key=lambda x: x.weight)
        tw = ter_w(t)
        tn = next((x for x in sn.children if x.weight == tw), None)
        if tn is None:
            tn = Node(tw, True)
            sn.children.append(tn)
            sn.children.sort(key=lambda x: x.weight)
        return pn, sn, tn

    def implicit_triple(self, aaaa, bbbb, s, t):
        pn = self.implicit_node(aaaa, bbbb)
        if pn.children is None:
            pn.children = []
        sn = next((x for x in pn.children if x.weight == sec_w(s)), None)
        if sn is None:
            sn = Node(sec_w(s), True)
            sn.children = []
            pn.children.append(sn)
            pn.children.sort(key=lambda x: x.weight)
        tn = next((x for x in sn.children if x.weight == ter_w(t)), None)
        if tn is None:
            tn = Node(ter_w(t), True)
            sn.children.append(tn)
            sn.children.sort(key=lambda x: x.weight)
        return pn, sn, tn

    def implicit_node(self, aaaa, bbbb):
        """Node for an implicit (lead, trail) primary pair, created on demand
        so that tailorings can reset to implicitly weighted characters."""
        w = IMPLICIT_BASE + ((aaaa - 0xFB00) << 15) + (bbbb & 0x7FFF)
        n = self.implicit_nodes.get(w)
        if n is None:
            n = Node(w, True)
            self.implicit_nodes[w] = n
        return n

    def common(self, pn):
        """The common secondary and tertiary nodes under a primary node."""
        if pn.children is None:
            pn.children = []
        sn = next((x for x in pn.children if x.weight == sec_w(COMMON_SEC)), None)
        if sn is None:
            sn = Node(sec_w(COMMON_SEC), True)
            sn.children = []
            pn.children.append(sn)
            pn.children.sort(key=lambda x: (x.weight is None, x.weight or 0))
        tn = next((x for x in sn.children if x.weight == ter_w(COMMON_TER)), None)
        if tn is None:
            tn = Node(ter_w(COMMON_TER), True)
            sn.children.insert(0, tn)
        return sn, tn


def node_ce(space, ce, key=None):
    """Root (p, s, t) -> node triple.  U+FFFE, the merge separator, gets the
    lowest non-zero secondary and tertiary weights."""
    p, s, t = ce
    if key == (0xFFFE,):
        s, t = 1, 1
    return space._root_triple(p, s, t)


class Builder:
    def __init__(self, ucd, root_table, implicit_ranges, rules_loader):
        self.ucd = ucd
        self.root_table = root_table
        self.implicit_ranges = implicit_ranges
        self.load_rules = rules_loader

    # ------------------------------------------------------------ parsing

    @staticmethod
    def tokenize(rules):
        """Rules -> list of ('reset', before, text) / ('rel', strength, text,
        prefix, extension) / ('opt', text) / ('star', strength, chars)."""
        s = rules
        i, n = 0, len(s)
        toks = []

        def read_text():
            nonlocal i
            out = []
            while i < n:
                c = s[i]
                if c == "'":
                    j = s.index("'", i + 1)
                    if j == i + 1:
                        out.append("'")
                    else:
                        out.append(s[i + 1:j])
                    i = j + 1
                elif c == "\\":
                    if s[i + 1] == "x" and s[i + 2] == "{":
                        j = s.index("}", i)
                        out.append(chr(int(s[i + 3:j], 16)))
                        i = j + 1
                    elif s[i + 1] == "x":
                        out.append(chr(int(s[i + 2:i + 4], 16)))
                        i += 4
                    elif s[i + 1] == "u":
                        out.append(chr(int(s[i + 2:i + 6], 16)))
                        i += 6
                    elif s[i + 1] == "U":
                        out.append(chr(int(s[i + 2:i + 10], 16)))
                        i += 10
                    else:
                        out.append(s[i + 1])
                        i += 2
                elif c.isspace() or c in "&<=|/#[]" or (c == "*" and not out):
                    break
                else:
                    out.append(c)
                    i += 1
            return "".join(out)

        def skip_ws():
            nonlocal i
            while i < n:
                if s[i].isspace():
                    i += 1
                elif s[i] == "#":
                    while i < n and s[i] != "\n":
                        i += 1
                else:
                    break

        while True:
            skip_ws()
            if i >= n:
                break
            c = s[i]
            if c == "[":
                depth, j = 0, i
                while True:
                    if s[j] == "[":
                        depth += 1
                    elif s[j] == "]":
                        depth -= 1
                        if depth == 0:
                            break
                    j += 1
                toks.append(("opt", s[i + 1:j].strip()))
                i = j + 1
            elif c == "&":
                i += 1
                skip_ws()
                before = 0
                special = None
                if s[i] == "[":
                    j = s.index("]", i)
                    inner = s[i + 1:j].strip()
                    i = j + 1
                    m = re.match(r"before\s+(\d)", inner)
                    if m:
                        before = int(m.group(1))
                        skip_ws()
                        if s[i] == "[":
                            j = s.index("]", i)
                            special = s[i + 1:j].strip()
                            i = j + 1
                    else:
                        special = inner
                if special is None:
                    skip_ws()
                    text = read_text()
                else:
                    text = None
                toks.append(("reset", before, text, special))
            elif c in "<=":
                if c == "=":
                    strength, i = 5, i + 1
                else:
                    k = i
                    while k < n and s[k] == "<":
                        k += 1
                    strength = k - i
                    i = k
                star = False
                if i < n and s[i] == "*":
                    star = True
                    i += 1
                skip_ws()
                if star:
                    chars = []
                    while True:
                        skip_ws()
                        if i >= n or s[i] in "&<=[":
                            break
                        t = read_text()
                        if not t:
                            break
                        # a-b ranges are allowed in star lists
                        expanded = []
                        k = 0
                        while k < len(t):
                            if k + 2 < len(t) and t[k + 1] == "-":
                                expanded.extend(chr(x) for x in range(ord(t[k]), ord(t[k + 2]) + 1))
                                k += 3
                            else:
                                expanded.append(t[k])
                                k += 1
                        chars.extend(expanded)
                    toks.append(("star", strength, chars))
                    continue
                text = read_text()
                prefix = ext = None
                skip_ws()
                if i < n and s[i] == "|":
                    i += 1
                    skip_ws()
                    prefix, text = text, read_text()
                    skip_ws()
                if i < n and s[i] == "/":
                    i += 1
                    skip_ws()
                    ext = read_text()
                toks.append(("rel", strength, text, prefix, ext))
            else:
                raise ValueError("unexpected %r at %d: %r" % (c, i, s[i:i + 40]))
        return toks

    def expand_imports(self, toks, seen=None):
        out = []
        seen = seen or set()
        for t in toks:
            if t[0] == "opt" and t[1].startswith("import"):
                spec = t[1].split()[1]
                if spec in seen:
                    continue
                seen.add(spec)
                out.extend(self.expand_imports(self.tokenize(self.load_rules(spec)), seen))
            else:
                out.append(t)
        return out

    # ------------------------------------------------------------ building

    def primaries(self):
        n = self.space.head.next
        while n is not self.space.tail:
            yield n
            n = n.next

    def build(self, rules):
        self.case = {}
        self.touched = set()
        space = Space(self.root_table)
        self.space = space
        table = Table()
        for k, ces in self.root_table.map.items():
            out = []
            for item in split_implicit(ces):
                if item[0] == "ce":
                    out.append(node_ce(space, item[1], k))
                else:
                    out.append(space.implicit_triple(*item[1:]))
            table.add(k, out)
        self.table = table
        node_col = NodeCollator(self.ucd, table, self.implicit_ranges, space)
        self.options = {"reorder": [], "caseFirst": None, "strength": 3}
        toks = self.expand_imports(self.tokenize(rules))
        prefix_ces = []
        cur = None            # (pn, sn, tn) of the last CE
        before = 0
        for t in toks:
            kind = t[0]
            if kind == "opt":
                self.option(t[1])
                continue
            if kind == "reset":
                _, before, text, special = t
                if special:
                    pn = self.special_reset(special)
                    sn, tn = space.common(pn) if pn is not space.ignorable else self.last_ignorable_sec(special)
                    prefix_ces, cur = [], (pn, sn, tn)
                else:
                    ces = node_col.ces([ord(c) for c in text])
                    ces = [c for c in ces if c[0] is not space.ignorable or c[1].weight or c[2].weight] or ces
                    prefix_ces, cur = ces[:-1], ces[-1]
                continue
            if kind == "star":
                _, strength, chars = t
                for ch in chars:
                    cur = self.relate(strength, cur, before, ch, None, None, prefix_ces, node_col)
                    before = 0
                continue
            _, strength, text, pre, ext = t
            cur = self.relate(strength, cur, before, text, pre, ext, prefix_ces, node_col)
            before = 0
        return self.finish()

    def last_ignorable_sec(self, special):
        sp = self.space
        pn = sp.ignorable
        if pn.children is None:
            pn.children = []
        sn = pn.children[-1] if "last" in special else pn.children[0]
        return sn, sn.children[0]

    def special_reset(self, special):
        sp = self.space
        if special == "last regular":
            return sp.last_regular
        if special in ("last primary ignorable", "first primary ignorable"):
            return sp.ignorable
        raise ValueError("unsupported reset [%s]" % special)

    def option(self, text):
        w = text.split()
        if w[0] == "reorder":
            self.options["reorder"] = w[1:]
        elif w[0] == "caseFirst":
            self.options["caseFirst"] = w[1]
        elif w[0] == "strength":
            self.options["strength"] = int(w[1])
        elif w[0] in ("optimize", "suppressContractions", "normalization"):
            pass
        else:
            raise ValueError("unsupported option [%s]" % text)

    def relate(self, strength, cur, before, text, pre, ext, prefix_ces, node_col):
        sp = self.space
        pn, sn, tn = cur
        if strength >= 4:                      # = and <<<< (strength 3)
            new = cur
        elif strength == 1:
            npn = Node()
            if pn is sp.ignorable:
                raise ValueError("primary relation after an ignorable reset")
            if pn.prev is None and pn.next is None:      # an implicit node: link it in place
                self.link_implicit(pn)
            (link_before if before == 1 else link_after)(pn, npn)
            npn.children = []
            nsn, ntn = sp.common(npn)
            new = (npn, nsn, ntn)
        elif strength == 2:
            nsn = Node()
            nsn.children = []
            lst = pn.children
            idx = lst.index(sn)
            lst.insert(idx if before == 2 else idx + 1, nsn)
            ntn = Node(ter_w(COMMON_TER), True)
            nsn.children.append(ntn)
            new = (pn, nsn, ntn)
        else:
            ntn = Node()
            lst = sn.children
            idx = lst.index(tn)
            lst.insert(idx if before == 3 else idx + 1, ntn)
            new = (pn, sn, ntn)
        ces = list(prefix_ces) + [new]
        if ext:
            ces += node_col.ces([ord(c) for c in ext])
        key = self.ucd.nfd([ord(c) for c in text])
        cb = case_of(text)
        if cb:
            self.case[id(new[2])] = cb
        if pre:
            npre = tuple(self.ucd.nfd([ord(c) for c in pre]))
            self.table.add_prefix(npre, key, ces)
            self.touched.add(("prefix", npre, tuple(key)))
        else:
            self.table.add(key, ces)
            self.touched.add(tuple(key))
        return new

    def link_implicit(self, pn):
        """Place an implicit node into the primary list by weight."""
        n = self.space.implicit_start
        while n.next is not self.space.tail and n.next.weight is not None and n.next.weight < pn.weight:
            n = n.next
        link_after(n, pn)

    # ------------------------------------------------------------ weights

    @staticmethod
    def spread(nodes, lo_default, hi_default, next_root=None):
        """Assign weights to new nodes between fixed neighbours.  Without a
        fixed node after them, the bound is the next root weight above the
        preceding one (next_root), so tailored weights stay in their gap."""
        i, n = 0, len(nodes)
        while i < n:
            if nodes[i].weight is not None:
                i += 1
                continue
            j = i
            while j < n and nodes[j].weight is None:
                j += 1
            lo = nodes[i - 1].weight if i > 0 else lo_default
            if j < n:
                hi = nodes[j].weight
            elif next_root is not None:
                hi = next_root(lo, hi_default)
            else:
                hi = hi_default
            k = j - i
            if hi - lo <= k:
                raise ValueError("weight gap too small: %d nodes between %#x and %#x" % (k, lo, hi))
            step = (hi - lo) / (k + 1)
            for m in range(k):
                nodes[i + m].weight = lo + int(step * (m + 1))
            i = j

    def finish(self):
        sp = self.space
        plist = list(self.primaries())
        self.spread(plist, 0, 0xFFFFFFFF)
        import bisect
        root_sec = sorted({sec_w(x) for x in range(0, 0x400)})
        root_ter = sorted({ter_w(x) for x in range(0, 0x20)})

        def above(table):
            def f(lo, default):
                k = bisect.bisect_right(table, lo)
                return table[k] if k < len(table) else default
            return f
        for pn in plist + [sp.ignorable] + list(sp.implicit_nodes.values()):
            if pn.children:
                self.spread(pn.children, 0, 0xFFFF, above(root_sec))
                for sn in pn.children:
                    if sn.children:
                        self.spread(sn.children, 0, TER_MASK, above(root_ter))
        return self

    # caller-visible results

    def int_ce(self, ce):
        pn, sn, tn = ce
        t = tn.weight
        if id(tn) in self.case:
            t |= self.case[id(tn)]
        elif tn.root and ter_root(t) in UPPER_TERTIARIES:
            t |= UPPER_FLAG
        return (pn.weight, sn.weight, t)


class NodeCollator(Collator):
    """UCA over a node-valued table; implicit CEs become implicit nodes."""

    def __init__(self, ucd, table, implicit_ranges, space):
        super().__init__(ucd, table, implicit_ranges)
        self.space = space

    def implicit(self, cp):
        (a, s, t), (b, _, _) = super().implicit(cp)
        pn = self.space.implicit_node(a, b)
        sn, tn = self.space.common(pn)
        return [(pn, sn, tn)]


def tailor(ucd, root_table, implicit_ranges, rules, rules_loader):
    b = Builder(ucd, root_table, implicit_ranges, rules_loader)
    b.build(rules)
    return b


# ------------------------------------------------------------- reordering

SPECIAL_GROUPS = ["space", "punct", "symbol", "currency", "digit"]
# reorder codes that name several scripts
SCRIPT_ALIASES = {"Hira": "Kana", "Kana": "Kana", "Hrkt": "Kana", "Hang": "Hang",
                  "Hani": "Hani", "Hans": "Hani", "Hant": "Hani"}
UCD_TO_CODE = {}      # UCD script long name -> ISO 15924 code (filled from PropertyValueAliases data below)


def group_of_char(ucd, cp, script_codes):
    """Reorder group of a character as CLDR's root order arranges them:
    whitespace, punctuation, symbols, currency and digits of every script
    form the special groups; letters and marks belong to their script."""
    import unicodedata
    gc = unicodedata.category(chr(cp))
    sc = ucd.script_of(cp)
    if gc in ("Zs", "Zl", "Zp", "Cc", "Cf"):
        return "space"
    if gc.startswith("P"):
        return "punct"
    if gc == "Sc":
        return "currency"
    if gc.startswith("S"):
        return "symbol"
    if gc == "Nd" or (gc.startswith("N") and sc in ("Common", "Inherited")):
        return "digit"
    if sc in ("Common", "Inherited", "Unknown"):
        return "symbol"
    code = script_codes.get(sc, sc)
    return SCRIPT_ALIASES.get(code, code)


def compute_segments(b, fractional_uca):
    """Partition the reorderable primary space into (lo, hi, group) runs in
    root order.  Group starts come from CLDR's FractionalUCA.txt, whose
    "FDD1 c" entries mark the first primary of each reorder group (the
    next mapping after the marker is that group's first character).  Each
    run extends to the next group's start, so tailored primaries belong to
    the group of the root primary they follow.  Han also owns the tailored
    gap after [last regular] and the implicit Han range."""
    sp = b.space
    lines = [l for l in open(fractional_uca, encoding="utf-8")
             if re.match(r"[0-9A-F]{4,6}[ ;]", l)]
    starts = []
    for i, line in enumerate(lines):
        if not line.startswith("FDD1 ") or line.startswith("FDD1 FDD0"):
            continue                 # FDD1 FDD0 marks unassigned code points
        rep = int(line.split(";")[0].split()[1], 16)
        comment = line.split("#", 1)[1].strip().split()[0].upper()
        special = {"SPACE": "space", "PUNCTUATION": "punct", "SYMBOL": "symbol",
                   "CURRENCY": "currency", "DIGIT": "digit"}.get(comment)
        if special:
            group = special
        else:
            sc = b.ucd.script_of(rep)
            code = b.ucd.script_codes.get(sc, sc)
            group = SCRIPT_ALIASES.get(code, code)
        # the group's first real character: the next non-marker mapping
        for nxt in lines[i + 1:]:
            if nxt.startswith("FDD"):
                continue
            key = tuple(int(x, 16) for x in nxt.split(";")[0].split())
            ces = b.root_table.map.get(key)
            if ces and ces[0][0]:
                if not is_lead(ces[0][0]):     # implicit scripts: handled below
                    starts.append((sp.pmap[ces[0][0]].weight, group))
                break
    starts.sort()
    segs = []
    for i, (lo, g) in enumerate(starts):
        hi = starts[i + 1][0] - 1 if i + 1 < len(starts) else sp.last_regular.weight
        if segs and segs[-1][2] == g:
            segs[-1][1] = hi
        else:
            segs.append([lo, hi, g])
    first = segs[0][0]
    if first > (1 << 15):
        # primaries below the first group (control/format characters) stay put
        pass
    segs.append([sp.last_regular.weight + 1, IMPLICIT_BASE - 1, "Hani"])
    han_lo = IMPLICIT_BASE + ((0xFB40 - 0xFB00) << 15)
    han_hi = IMPLICIT_BASE + ((0xFBC0 - 0xFB00) << 15) - 1
    segs.append([IMPLICIT_BASE, han_lo - 1, "implicit-other"])
    segs.append([han_lo, han_hi, "Hani"])
    return [tuple(x) for x in segs]


def reorder_table(segs, codes):
    """(lo, hi, new_lo) for every segment, for the reorder codes given."""
    if not codes:
        return []
    order = []
    listed = [SCRIPT_ALIASES.get(c, c) for c in codes if c != "others"]
    specials = [g for g in SPECIAL_GROUPS if g not in listed]
    groups_in_order = []
    for s in segs:
        if s[2] not in groups_in_order:
            groups_in_order.append(s[2])
    rest = [g for g in groups_in_order if g not in listed and g not in specials and g != "implicit-other"]
    seq = specials[:]
    if "others" in codes:
        for c in codes:
            seq.extend(rest if c == "others" else [SCRIPT_ALIASES.get(c, c)])
    else:
        seq += listed + rest
    seq.append("implicit-other")
    start = segs[0][0]
    out = []
    pos = start
    for g in seq:
        for lo, hi, sg in segs:
            if sg == g:
                out.append((lo, hi, pos))
                pos += hi - lo + 1
    assert pos == segs[-1][1] + 1, "reordered span changed size"
    return sorted(out)
