#!/usr/bin/env python3
"""
lib-spfxd — generate src/locale/coll_data.c: the Unicode Collation
Algorithm tables (CLDR root order, the per-language CLDR tailorings of the
supported locales, script reordering) and the NFD data the collator needs.

Inputs (one Unicode version throughout; fetched by --fetch):
  CLDR common/uca/allkeys_CLDR.txt and FractionalUCA.txt,
  CLDR common/collation/<lang>.xml, DUCET allkeys.txt (implicit weight
  ranges), UCD UnicodeData.txt, PropList.txt, Scripts.txt,
  PropertyValueAliases.txt.

    python3 tools/gen-collation.py --fetch DATA_DIR      # download inputs
    python3 tools/gen-collation.py DATA_DIR > src/locale/coll_data.c
    python3 tools/gen-collation.py --check DATA_DIR      # conformance tests

The model (tools/collation/) is checked against CLDR's UCA conformance test
(CollationTest_CLDR_NON_IGNORABLE.txt) before any table is written.

Table encoding (see src/internal/coll.h):
  value 0                        unmapped (implicit weights apply)
  bit 31 set                     one root CE inline: primary index (15
                                 bits, weight = index << 15), secondary
                                 (10 bits), tertiary (5 bits) root values
  bits 31..30 = 01               one CE with a tailored primary in the gap
                                 after [last regular] (30-bit offset from
                                 COLL_GAP_BASE), common secondary/tertiary
  bits 31..30 = 00               CE list in coll_ce[]: index << 5 | count
CEs in coll_ce[] are primary << 32 | secondary << 16 | tertiary, where
the tertiary's bits 15..14 are its case (upper 10, mixed 01, lower 00),
used by [caseFirst upper], under a 14-bit weight.
"""
import os
import sys
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "collation"))

from uca import UCD, load_root, load_implicit_ranges, Collator  # noqa: E402
from tailor import (tailor, compute_segments, reorder_table, IMPLICIT_BASE,  # noqa: E402
                    sec_w, ter_w, UPPER_FLAG, CASE_MASK, TER_MASK, UPPER_TERTIARIES, COMMON_SEC, COMMON_TER,
                    split_implicit)

CLDR_TAG = "release-49"
UNICODE_VERSION = "18.0.0"
CLDR = "https://raw.githubusercontent.com/unicode-org/cldr/%s/common/" % CLDR_TAG
FILES = {
    "uca/allkeys_CLDR.txt": CLDR + "uca/allkeys_CLDR.txt",
    "uca/FractionalUCA.txt": CLDR + "uca/FractionalUCA.txt",
    "uca/CollationTest_CLDR_NON_IGNORABLE.txt": CLDR + "uca/CollationTest_CLDR_NON_IGNORABLE.txt",
    "uca/allkeys_DUCET.txt": "https://www.unicode.org/Public/UCA/%s/allkeys.txt" % UNICODE_VERSION,
    "ucd/UnicodeData.txt": "https://www.unicode.org/Public/%s/ucd/UnicodeData.txt" % UNICODE_VERSION,
    "ucd/PropList.txt": "https://www.unicode.org/Public/%s/ucd/PropList.txt" % UNICODE_VERSION,
    "ucd/Scripts.txt": "https://www.unicode.org/Public/%s/ucd/Scripts.txt" % UNICODE_VERSION,
    "ucd/PropertyValueAliases.txt": "https://www.unicode.org/Public/%s/ucd/PropertyValueAliases.txt" % UNICODE_VERSION,
}
# languages with their own tailoring; every other supported language uses root
LANGS = ["cs", "da", "es", "fi", "ja", "ko", "no", "pl", "ru", "sv", "tr", "zh"]
COLL_LANG_ALIAS = {"nb": "no"}


def fetch(d):
    for rel, url in FILES.items():
        os.makedirs(os.path.dirname(os.path.join(d, rel)), exist_ok=True)
        print("fetch", url, file=sys.stderr)
        urllib.request.urlretrieve(url, os.path.join(d, rel))
    os.makedirs(os.path.join(d, "collation"), exist_ok=True)
    for lang in ["root"] + LANGS:
        url = CLDR + "collation/%s.xml" % lang
        print("fetch", url, file=sys.stderr)
        urllib.request.urlretrieve(url, os.path.join(d, "collation", lang + ".xml"))


class Inputs:
    def __init__(self, d):
        self.d = d
        self.ucd = UCD(d + "/ucd")
        self.root = load_root(d + "/uca/allkeys_CLDR.txt")
        self.implicit = load_implicit_ranges(d + "/uca/allkeys_DUCET.txt")

    def rules(self, lang, typ=None):
        import xml.etree.ElementTree as ET
        t = ET.parse("%s/collation/%s.xml" % (self.d, lang)).getroot()
        if typ is None:
            dc = t.find(".//defaultCollation")
            typ = dc.text if dc is not None else "standard"
        for c in t.iter("collation"):
            if c.get("type") == typ and c.get("alt") is None:
                cr = c.find("cr")
                return cr.text if cr is not None and cr.text else ""
        return ""

    def loader(self, spec):
        lang, _, _, typ = spec.split("-", 3)
        typ = {"phonebk": "phonebook"}.get(typ, typ)
        return self.rules("root" if lang == "und" else lang, typ)


def check(inp):
    col = Collator(inp.ucd, inp.root, inp.implicit)
    prev, bad, n = None, 0, 0
    for line in open(inp.d + "/uca/CollationTest_CLDR_NON_IGNORABLE.txt", encoding="utf-8"):
        line = line.split("#", 1)[0].strip()
        if not line or ";" not in line:
            continue
        cps = [int(x, 16) for x in line.split(";")[0].split()]
        k = col.sort_key(cps, identical=False)
        if prev is not None and k < prev:
            bad += 1
        prev = k
        n += 1
    print("CLDR UCA conformance: %d strings, %d out of order" % (n, bad), file=sys.stderr)
    return bad == 0


class Emitter:
    def __init__(self, inp):
        self.inp = inp
        self.pool = []            # CE list
        self.pool_index = {}      # tuple of CEs -> index
        self.cps = []             # code point pool for keys/prefixes
        self.cps_index = {}
        self.root_b = tailor(inp.ucd, inp.root, inp.implicit, "", inp.loader)
        sp = self.root_b.space
        self.root_pidx = {}
        n = sp.head.next
        while n is not sp.implicit_start:
            self.root_pidx[n.weight] = n.weight >> 15
            n = n.next
        self.gap_base = sp.last_regular.weight
        self.segs = compute_segments(self.root_b, inp.d + "/uca/FractionalUCA.txt")

    def ce_list(self, b, ces):
        return tuple(b.int_ce(c) for c in ces)

    def encode(self, ces):
        """Table value for an integer CE list."""
        if len(ces) == 1:
            p, s, t = ces[0]
            tw = t & TER_MASK
            rs = next((x for x in range(0x400) if sec_w(x) == s), None)
            rt = next((x for x in range(0x20) if ter_w(x) == tw), None)
            upper_ok = rt is not None and (t & CASE_MASK) == (UPPER_FLAG if rt in UPPER_TERTIARIES else 0)
            if (p == 0 or p in self.root_pidx) and rs is not None and upper_ok:
                idx = self.root_pidx[p] if p else 0
                assert idx < 0x8000
                return 0x80000000 | (rt << 26) | (rs << 16) | idx
            if (self.gap_base < p < IMPLICIT_BASE and s == sec_w(COMMON_SEC)
                    and t == ter_w(COMMON_TER) and p - self.gap_base < (1 << 30)):
                return 0x40000000 | (p - self.gap_base)
        key = tuple(ces)
        if key not in self.pool_index:
            self.pool_index[key] = len(self.pool)
            self.pool.extend((p << 32) | (s << 16) | t for p, s, t in ces)
        idx = self.pool_index[key]
        assert len(ces) < 32 and idx < (1 << 25)
        return (idx << 5) | len(ces)

    def cp_seq(self, seq):
        seq = tuple(seq)
        if seq not in self.cps_index:
            self.cps_index[seq] = len(self.cps)
            self.cps.extend(seq)
        return self.cps_index[seq]

    def tailoring(self, lang):
        b = tailor(self.inp.ucd, self.inp.root, self.inp.implicit, self.inp.rules(lang), self.inp.loader)
        root_vals = {}
        for k, ces in self.root_b.table.map.items():
            root_vals[k] = self.ce_list(self.root_b, ces)
        singles, contr, pre = [], [], []
        for k, ces in b.table.map.items():
            ic = self.ce_list(b, ces)
            if root_vals.get(k) == ic:
                continue
            if len(k) == 1:
                singles.append((k[0], self.encode(ic)))
            else:
                contr.append((k, self.encode(ic)))
        for cp, lst in b.table.prefixes.items():
            for p, key, ces in lst:
                pre.append((key, p, self.encode(self.ce_list(b, ces))))
        reorder = reorder_table(self.segs, b.options["reorder"])
        return {
            "singles": sorted(singles), "contr": sorted(contr), "pre": sorted(pre, key=lambda x: (x[0][0], -len(x[1]), -len(x[0]))),
            "reorder": reorder, "case_upper": b.options["caseFirst"] == "upper",
        }

    def emit(self, out):
        w = out.write
        inp = self.inp
        w("/* Generated by tools/gen-collation.py from CLDR %s (UCA/UCD %s) — do not edit.\n"
          " * Unicode data: Unicode License v3, see LICENSE-UNICODE. */\n"
          % (CLDR_TAG, UNICODE_VERSION))
        w('#include "coll.h"\n\n')
        # root singles: two-level table, 64-entry blocks, identical blocks shared
        root_single = {}
        root_contr = []
        for k, ces in self.root_b.table.map.items():
            v = self.encode(self.ce_list(self.root_b, ces))
            if len(k) == 1:
                root_single[k[0]] = v
            else:
                root_contr.append((k, v))
        root_contr.sort()
        blocks, block_ids, index = [], {}, []
        for hi in range(0x110000 // 64):
            blk = tuple(root_single.get(hi * 64 + i, 0) for i in range(64))
            if blk not in block_ids:
                block_ids[blk] = len(blocks)
                blocks.append(blk)
            index.append(block_ids[blk])
        tails = {lang: self.tailoring(lang) for lang in LANGS}
        # NFD: full canonical decompositions and combining classes
        ucd = inp.ucd
        decomp = []
        for cp in sorted(ucd.decomp):
            d = ucd.full_decomp(cp)
            decomp.append((cp, self.cp_seq(d), len(d)))
        ccc = sorted(ucd.ccc.items())
        ccc_ranges = []
        for cp, c in ccc:
            if ccc_ranges and ccc_ranges[-1][1] == cp - 1 and ccc_ranges[-1][2] == c:
                ccc_ranges[-1][1] = cp
            else:
                ccc_ranges.append([cp, cp, c])
        # code point pools for keys
        root_contr = [(self.cp_seq(k), len(k), v) for k, v in root_contr]
        for lang, t in tails.items():
            t["contr"] = [(self.cp_seq(k), len(k), v) for k, v in t["contr"]]
            t["pre"] = [(self.cp_seq(k), len(k), self.cp_seq(p), len(p), v) for k, p, v in t["pre"]]

        def arr(ctype, name, vals, per=8, fmt="%#x"):
            w("static const %s %s[%d] = {\n" % (ctype, name, max(len(vals), 1)))
            for i in range(0, len(vals), per):
                w("\t" + ", ".join(fmt % v for v in vals[i:i + per]) + ",\n")
            if not vals:
                w("\t0\n")
            w("};\n")

        arr("uint64_t", "ce_pool", self.pool, 4, "%#018xULL")
        w("hidden const uint64_t *const __coll_ce = ce_pool;\n")
        arr("uint32_t", "cp_pool", self.cps, 8)
        w("hidden const uint32_t *const __coll_cps = cp_pool;\n")
        arr("uint16_t", "root_index", index, 16, "%d")
        w("hidden const uint16_t *const __coll_root_index = root_index;\n")
        flat = [v for blk in blocks for v in blk]
        arr("uint32_t", "root_blocks", flat, 8)
        w("hidden const uint32_t *const __coll_root_blocks = root_blocks;\n")
        w("static const struct coll_key root_contr[%d] = {\n" % len(root_contr))
        for off, n, v in root_contr:
            w("\t{ %d, %d, %#x },\n" % (off, n, v))
        w("};\n")
        w("hidden const struct coll_key *const __coll_root_contr = root_contr;\n")
        w("hidden const unsigned __coll_root_ncontr = %d;\n\n" % len(root_contr))
        w("static const struct coll_decomp decomp[%d] = {\n" % len(decomp))
        for cp, off, n in decomp:
            w("\t{ %#x, %d, %d },\n" % (cp, off, n))
        w("};\n")
        w("hidden const struct coll_decomp *const __coll_decomp = decomp;\n")
        w("hidden const unsigned __coll_ndecomp = %d;\n" % len(decomp))
        w("static const struct coll_ccc ccc[%d] = {\n" % len(ccc_ranges))
        for lo, hi, c in ccc_ranges:
            w("\t{ %#x, %#x, %d },\n" % (lo, hi, c))
        w("};\n")
        w("hidden const struct coll_ccc *const __coll_cccs = ccc;\n")
        w("hidden const unsigned __coll_nccc = %d;\n\n" % len(ccc_ranges))
        w("static const struct coll_range unified_ideograph[] = {\n")
        for lo, hi in ucd.unified_ideograph:
            w("\t{ %#x, %#x, 0 },\n" % (lo, hi))
        w("};\n")
        w("hidden const struct coll_range *const __coll_unified = unified_ideograph;\n")
        w("hidden const unsigned __coll_nunified = %d;\n" % len(ucd.unified_ideograph))
        starts = {}
        for lo, hi, base in inp.implicit:
            starts[base] = min(starts.get(base, lo), lo)
        w("static const struct coll_implicit implicit_ranges[] = {\n")
        for lo, hi, base in sorted(inp.implicit):
            w("\t{ %#x, %#x, %#x, %#x },\n" % (lo, hi, base, starts[base]))
        w("};\n")
        w("hidden const struct coll_implicit *const __coll_implicit = implicit_ranges;\n")
        w("hidden const unsigned __coll_nimplicit = %d;\n\n" % len(inp.implicit))
        for lang, t in tails.items():
            w("/* %s */\n" % lang)
            if t["singles"]:
                w("static const struct coll_single single_%s[] = {\n" % lang)
                for cp, v in t["singles"]:
                    w("\t{ %#x, %#x },\n" % (cp, v))
                w("};\n")
            if t["contr"]:
                w("static const struct coll_key contr_%s[] = {\n" % lang)
                for off, n, v in t["contr"]:
                    w("\t{ %d, %d, %#x },\n" % (off, n, v))
                w("};\n")
            if t["pre"]:
                w("static const struct coll_prefix prefix_%s[] = {\n" % lang)
                for koff, kn, poff, pn, v in t["pre"]:
                    w("\t{ %d, %d, %d, %d, %#x },\n" % (koff, kn, poff, pn, v))
                w("};\n")
            if t["reorder"]:
                w("static const struct coll_reorder reorder_%s[] = {\n" % lang)
                for lo, hi, nlo in t["reorder"]:
                    w("\t{ %#x, %#x, %#x },\n" % (lo, hi, nlo))
                w("};\n")
        w("\nhidden const struct coll_tailoring __coll_tailorings[] = {\n")
        for lang in sorted(tails):
            t = tails[lang]

            def ref(kind, n):
                return ("%s_%s, %d" % (kind, lang, n)) if n else "0, 0"
            w('\t{ "%s", %s, %s, %s, %s, %d },\n' % (
                lang, ref("single", len(t["singles"])), ref("contr", len(t["contr"])),
                ref("prefix", len(t["pre"])), ref("reorder", len(t["reorder"])), int(t["case_upper"])))
        w("};\n")
        w("hidden const unsigned __coll_ntailorings = %d;\n" % len(tails))
        w("hidden const uint32_t __coll_gap_base = %#x;\n" % self.gap_base)
        sizes = (len(self.pool) * 8, len(self.cps) * 4, len(index) * 2, len(flat) * 4,
                 sum(len(t["singles"]) * 8 + len(t["contr"]) * 12 + len(t["pre"]) * 20 for t in tails.values()))
        print("tables: CE pool %d, cp pool %d, root index %d, root blocks %d (%d blocks), tailorings %d bytes"
              % (sizes + (len(blocks),)), file=sys.stderr)


def main():
    args = sys.argv[1:]
    if args and args[0] == "--fetch":
        fetch(args[1])
        return
    if args and args[0] == "--check":
        sys.exit(0 if check(Inputs(args[1])) else 1)
    inp = Inputs(args[0])
    if not check(inp):
        sys.exit("conformance test failed")
    Emitter(inp).emit(sys.stdout)


main()
