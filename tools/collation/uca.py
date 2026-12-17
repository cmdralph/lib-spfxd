"""
lib-spfxd — Unicode Collation Algorithm model used by tools/gen-collation.py.

Reads the CLDR root collation (allkeys_CLDR.txt), the DUCET implicit
weight ranges, and the Unicode Character Database (UnicodeData.txt for
canonical decompositions and combining classes, PropList.txt for
Unified_Ideograph, Scripts.txt for script reordering), all of one Unicode
version.  It provides NFD, the UCA collation element lookup (longest
contiguous match, then discontiguous extension over unblocked
non-starters, UTS #10 S2.1), implicit weights (UTS #10 10.1), and sort
keys, so that the generator can be checked against the official
conformance test before C tables are written.  This is a straightforward
implementation of the published algorithm; it shares no code with any
collation library.
"""
import re

HANGUL_S, HANGUL_L, HANGUL_V, HANGUL_T = 0xAC00, 0x1100, 0x1161, 0x11A7
HANGUL_LC, HANGUL_VC, HANGUL_TC = 19, 21, 28
HANGUL_NC = HANGUL_VC * HANGUL_TC
HANGUL_SC = HANGUL_LC * HANGUL_NC


class UCD:
    def __init__(self, ucd_dir):
        self.decomp = {}           # canonical decompositions (one level)
        self.ccc = {}
        self.assigned = set()
        ranges = []
        first = None
        for line in open(ucd_dir + "/UnicodeData.txt", encoding="utf-8"):
            f = line.split(";")
            cp = int(f[0], 16)
            name = f[1]
            if name.endswith(", First>"):
                first = cp
                continue
            if name.endswith(", Last>"):
                ranges.append((first, cp))
                continue
            self.assigned.add(cp)
            if f[3] != "0":
                self.ccc[cp] = int(f[3])
            d = f[5]
            if d and not d.startswith("<"):
                self.decomp[cp] = [int(x, 16) for x in d.split()]
        self.assigned_ranges = ranges
        self.unified_ideograph = []
        for line in open(ucd_dir + "/PropList.txt", encoding="utf-8"):
            m = re.match(r"([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*Unified_Ideograph\b", line)
            if m:
                lo = int(m.group(1), 16)
                hi = int(m.group(2), 16) if m.group(2) else lo
                self.unified_ideograph.append((lo, hi))
        self.script = {}
        self.script_ranges = []
        for line in open(ucd_dir + "/Scripts.txt", encoding="utf-8"):
            m = re.match(r"([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*(\w+)", line)
            if m:
                lo = int(m.group(1), 16)
                hi = int(m.group(2), 16) if m.group(2) else lo
                self.script_ranges.append((lo, hi, m.group(3)))
        self.script_codes = {}       # long script name -> ISO 15924 code
        try:
            for line in open(ucd_dir + "/PropertyValueAliases.txt", encoding="utf-8"):
                f = [x.strip() for x in line.split("#", 1)[0].split(";")]
                if len(f) >= 3 and f[0] == "sc":
                    self.script_codes[f[2]] = f[1]
        except FileNotFoundError:
            pass
        self._full = {}

    def is_assigned(self, cp):
        if cp in self.assigned:
            return True
        return any(lo <= cp <= hi for lo, hi in self.assigned_ranges)

    def is_unified_ideograph(self, cp):
        return any(lo <= cp <= hi for lo, hi in self.unified_ideograph)

    def script_of(self, cp):
        for lo, hi, s in self.script_ranges:
            if lo <= cp <= hi:
                return s
        return "Unknown"

    def full_decomp(self, cp):
        r = self._full.get(cp)
        if r is not None:
            return r
        if HANGUL_S <= cp < HANGUL_S + HANGUL_SC:
            si = cp - HANGUL_S
            r = [HANGUL_L + si // HANGUL_NC, HANGUL_V + (si % HANGUL_NC) // HANGUL_TC]
            if si % HANGUL_TC:
                r.append(HANGUL_T + si % HANGUL_TC)
        elif cp in self.decomp:
            r = []
            for c in self.decomp[cp]:
                r.extend(self.full_decomp(c))
        else:
            r = [cp]
        self._full[cp] = r
        return r

    def nfd(self, cps):
        out = []
        for cp in cps:
            out.extend(self.full_decomp(cp))
        # canonical ordering: stable sort of each run of non-starters by ccc
        i = 0
        while i < len(out):
            if self.ccc.get(out[i], 0) == 0:
                i += 1
                continue
            j = i
            while j < len(out) and self.ccc.get(out[j], 0) != 0:
                j += 1
            out[i:j] = sorted(out[i:j], key=lambda c: self.ccc[c])
            i = j
        return out


def parse_ces(text):
    ces = []
    for m in re.finditer(r"\[[.*]([0-9A-F]{4})\.([0-9A-F]{4})\.([0-9A-F]{4})\]", text):
        ces.append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)))
    return ces


class Table:
    """A collation table: mappings from code point strings to CE lists,
    plus prefix (context) mappings.  CEs are (primary, secondary, tertiary)
    tuples of whatever integer widths the caller uses."""

    def __init__(self):
        self.map = {}                 # tuple(cps) -> [CE]
        self.prefixes = {}            # first cp of key -> list of (prefix, key, [CE])
        self.contraction_starts = set()
        self.contraction_prefixes = set()   # every proper prefix of a contraction key

    def add(self, key, ces):
        key = tuple(key)
        self.map[key] = list(ces)
        if len(key) > 1:
            self.contraction_starts.add(key[0])
            for i in range(1, len(key)):
                self.contraction_prefixes.add(key[:i])

    def add_prefix(self, prefix, key, ces):
        """A mapping for key (one or more code points) when preceded by
        prefix.  Longer prefixes, then longer keys, are tried first."""
        key = tuple(key)
        lst = self.prefixes.setdefault(key[0], [])
        lst[:] = [x for x in lst if (x[0], x[1]) != (tuple(prefix), key)]
        lst.append((tuple(prefix), key, list(ces)))
        lst.sort(key=lambda x: (-len(x[0]), -len(x[1])))

    def copy(self):
        t = Table()
        t.map = dict(self.map)
        t.prefixes = {k: list(v) for k, v in self.prefixes.items()}
        t.contraction_starts = set(self.contraction_starts)
        t.contraction_prefixes = set(self.contraction_prefixes)
        return t


def load_root(allkeys_cldr):
    t = Table()
    for line in open(allkeys_cldr, encoding="utf-8"):
        line = line.split("#", 1)[0].strip()
        if not line or line.startswith("@"):
            continue
        k, v = line.split(";", 1)
        t.add([int(x, 16) for x in k.split()], parse_ces(v))
    return t


def load_implicit_ranges(allkeys_ducet):
    r = []
    for line in open(allkeys_ducet, encoding="utf-8"):
        m = re.match(r"@implicitweights\s+([0-9A-F]+)\.\.([0-9A-F]+);\s*([0-9A-F]+)", line)
        if m:
            r.append((int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)))
    return r


def is_core_han(cp):
    # UTS #10 10.1.3: CJK Unified Ideographs and CJK Compatibility Ideographs blocks
    return 0x4E00 <= cp <= 0x9FFF or 0xF900 <= cp <= 0xFAFF


class Collator:
    """UCA with the given table; implicit weights in DUCET form."""

    def __init__(self, ucd, table, implicit_ranges):
        self.ucd = ucd
        self.t = table
        self.implicit_ranges = implicit_ranges

    def implicit(self, cp):
        for lo, hi, base in self.implicit_ranges:
            if lo <= cp <= hi:
                # BBBB counts from the start of the first range with this
                # base (e.g. Tangut Supplement continues Tangut's numbering)
                start = min(l for l, h, b in self.implicit_ranges if b == base)
                return [(base, 0x20, 0x02), ((cp - start) | 0x8000, 0, 0)]
        if self.ucd.is_unified_ideograph(cp):
            base = 0xFB40 if is_core_han(cp) else 0xFB80
        else:
            base = 0xFBC0
        return [(base + (cp >> 15), 0x20, 0x02), ((cp & 0x7FFF) | 0x8000, 0, 0)]

    def ces(self, cps):
        """Collation elements of a code point sequence (NFD applied)."""
        s = self.ucd.nfd(cps)
        ccc = self.ucd.ccc
        out = []
        i = 0
        n = len(s)
        while i < n:
            # a prefix context that matches takes precedence over contractions
            if s[i] in self.t.prefixes:
                hit = None
                for pre, key, pces in self.t.prefixes[s[i]]:
                    L = len(pre)
                    if i >= L and tuple(s[i - L:i]) == pre and tuple(s[i:i + len(key)]) == key:
                        hit = (key, pces)
                        break
                if hit is not None:
                    out.extend(hit[1])
                    i += len(hit[0])
                    continue
            # longest contiguous match
            best = None
            j = i + 1
            if (s[i],) in self.t.map:
                best = j
            if s[i] in self.t.contraction_starts:
                k = i + 1
                while k < n and tuple(s[i:k]) in self.t.contraction_prefixes:
                    k += 1
                    if tuple(s[i:k]) in self.t.map:
                        best = k
            if best is None:
                # prefix context on a single unmapped code point is not
                # possible in root; implicit weights
                out.extend(self.implicit(s[i]))
                i += 1
                continue
            key = list(s[i:best])
            consumed = set()
            # discontiguous extension (S2.1.1-S2.1.3)
            if best < n:
                k = best
                last_ccc = 0
                while k < n:
                    c = ccc.get(s[k], 0)
                    if c == 0:
                        break
                    blocked = last_ccc >= c and last_ccc != 0
                    if not blocked and k not in consumed:
                        cand = tuple(key + [s[k]])
                        if cand in self.t.map:
                            key.append(s[k])
                            consumed.add(k)
                            k += 1
                            continue
                    last_ccc = c
                    k += 1
            ces = self.t.map[tuple(key)]
            out.extend(ces)
            if consumed:
                rest = [s[x] for x in range(best, n) if x not in consumed]
                s = s[:best] + rest
                n = len(s)
            i = best
        return out

    def sort_key(self, cps, strength=3, identical=True):
        ces = self.ces(cps)
        key = []
        for level in range(strength):
            key.append(tuple(ce[level] for ce in ces if ce[level]))
        if identical:
            key.append(tuple(self.ucd.nfd(cps)))
        return tuple(key)
