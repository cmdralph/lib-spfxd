#!/usr/bin/env python3
"""
lib-spfxd — generate src/locale/locale_data.c, the data of the named
locales (LC_NUMERIC, LC_MONETARY, LC_TIME, LC_MESSAGES), from Unicode
CLDR through Python's Babel package (data only; no code from any C
library).

    pip install babel
    python3 tools/gen-locales.py > src/locale/locale_data.c

CLDR concepts are mapped onto the POSIX categories as follows:

  LC_NUMERIC   decimal/group symbols of the Latin number system; grouping
               from the standard decimal pattern (#,##0 -> "\\3",
               #,##,##0 -> "\\3\\2", no grouping -> "")
  LC_MONETARY  the territory's current currency, its local symbol and
               fraction digits; cs_precedes / sep_by_space / sign_posn
               parsed from the standard currency pattern (with CLDR's
               implicit "-" prefix when it has no negative subpattern)
  LC_TIME      format-context names (MON_n may be genitive) plus
               stand-alone month names (ALTMON_n); D_FMT from the short
               date pattern with a four-digit year, T_FMT from the medium
               time pattern, D_T_FMT from the medium date-time pattern;
               T_FMT_AMPM is T_FMT when the locale uses a 12-hour clock,
               else %I:%M:%S %p
  LC_MESSAGES  yes/no expressions built from the language's words for
               yes and no (CLDR does not carry them in Babel; they are
               listed below)

Every locale uses UTF-8; the generated strings are written with \\x
escapes so the C source stays ASCII.
"""
import babel
from babel import Locale
from babel.dates import get_period_names
from babel.numbers import get_currency_precision, get_territory_currencies

LOCALES = [
    "cs_CZ", "da_DK", "de_DE", "en_GB", "en_US", "es_ES", "fi_FI", "fr_FR",
    "it_IT", "ja_JP", "ko_KR", "nb_NO", "nl_NL", "pl_PL", "pt_BR", "pt_PT",
    "ru_RU", "sv_SE", "tr_TR", "zh_CN",
]

# yes / no words (the first letter of each also answers yes/no)
YESNO = {
    "cs": ("ano", "ne"), "da": ("ja", "nej"), "de": ("ja", "nein"),
    "en": ("yes", "no"), "es": ("s\u00ed", "no"), "fi": ("kyll\u00e4", "ei"),
    "fr": ("oui", "non"), "it": ("s\u00ec", "no"), "ja": ("\u306f\u3044", "\u3044\u3044\u3048"),
    "ko": ("\uc608", "\uc544\ub2c8\uc694"), "nb": ("ja", "nei"), "nl": ("ja", "nee"),
    "pl": ("tak", "nie"), "pt": ("sim", "n\u00e3o"), "ru": ("\u0434\u0430", "\u043d\u0435\u0442"),
    "sv": ("ja", "nej"), "tr": ("evet", "hay\u0131r"), "zh": ("\u662f", "\u5426"),
}

SPACES = (" ", "\u00a0", "\u202f")


def cstr(s):
    """C string literal: printable ASCII as is, everything else \\x-escaped
    (split after an escape so a following hex digit is not swallowed)."""
    out, prev_esc = [], False
    for b in s.encode("utf-8"):
        c = chr(b)
        if 0x20 <= b < 0x7f and c not in '"\\?':
            if prev_esc and c in "0123456789abcdefABCDEF":
                out.append('" "')
            out.append(c)
            prev_esc = False
        elif c in '"\\':
            out.append("\\" + c)
            prev_esc = False
        elif c == "?":
            out.append("\\?")
            prev_esc = False
        else:
            out.append("\\x%02x" % b)
            prev_esc = True
    return '"' + "".join(out) + '"'


def grouping(pattern):
    """POSIX grouping string from a Babel NumberPattern."""
    prim, sec = pattern.grouping
    if prim >= 1000:          # no grouping separator in the pattern
        return ""
    if sec == prim or sec >= 1000:
        return chr(prim)
    return chr(prim) + chr(sec)


def cldr_to_strftime(pat, four_digit_year=True):
    """Translate a CLDR date/time pattern into a strftime format."""
    out, i, n = [], 0, len(pat)
    while i < n:
        c = pat[i]
        if c == "'":
            j = i + 1
            if j < n and pat[j] == "'":
                out.append("'")
                i += 2
                continue
            lit = []
            while j < n:
                if pat[j] == "'":
                    if j + 1 < n and pat[j + 1] == "'":
                        lit.append("'")
                        j += 2
                        continue
                    break
                lit.append(pat[j])
                j += 1
            out.append("".join(lit).replace("%", "%%"))
            i = j + 1
            continue
        if c.isascii() and c.isalpha():
            j = i
            while j < n and pat[j] == c:
                j += 1
            k = j - i
            i = j
            if c in "yYur":
                out.append("%y" if (k == 2 and not four_digit_year) else "%Y")
            elif c in "ML":
                out.append({1: "%m", 2: "%m", 3: "%b"}.get(k, "%B"))
            elif c == "d":
                out.append("%d")
            elif c in "Eec":
                out.append("%A" if k >= 4 else "%a")
            elif c in "hK":
                out.append("%I")
            elif c in "Hk":
                out.append("%H")
            elif c == "m":
                out.append("%M")
            elif c == "s":
                out.append("%S")
            elif c in "abB":
                out.append("%p")
            elif c in "zv":
                out.append("%Z")
            elif c in "ZxXO":
                out.append("%z")
            elif c == "G":
                pass                  # era: Gregorian patterns only
            else:
                raise ValueError("unhandled CLDR pattern letter %r in %r" % (c, pat))
            continue
        out.append("%%" if c == "%" else c)
        i += 1
    s = "".join(out)
    # an era field dropped above can leave stray separators
    return " ".join(s.split()) if "G" in pat else s


def monetary(loc, terr):
    code = get_territory_currencies(terr)[0]
    sym = loc.currency_symbols.get(code, code)
    frac = get_currency_precision(code)
    syms = loc.number_symbols["latn"]
    dec = syms.get("currencyDecimal", syms["decimal"])
    grp = syms.get("currencyGroup", syms["group"])
    minus = syms["minusSign"]
    pat = loc.currency_formats["standard"]
    pos = pat.prefix[0] + "#" + pat.suffix[0]
    neg = pat.prefix[1] + "#" + pat.suffix[1]
    if neg == pos:                    # no negative subpattern: implicit minus prefix
        neg = "-" + pos

    def analyse(p):
        cs = p.index("\u00a4")
        num = p.index("#")
        precedes = int(cs < num)
        between = p[min(cs, num) + 1:max(cs, num)]
        sep = int(any(s in between for s in SPACES))
        sp = p.find("-")
        if "(" in p:
            posn = 0
        elif sp < 0:
            posn = 1
        elif sp < min(cs, num):
            posn = 1                  # sign precedes quantity and symbol
        elif sp > max(cs, num):
            posn = 2                  # sign follows both
        elif sp < cs:
            posn = 3                  # immediately before the symbol
        else:
            posn = 4                  # immediately after the symbol
        if posn in (3, 4) or (sp >= 0 and min(cs, num) < sp < max(cs, num)):
            # the sign sits between symbol and number
            posn = 4 if precedes else 3
        return precedes, sep, posn

    p_cs, p_sep, _ = analyse(pos)
    n_cs, n_sep, n_posn = analyse(neg)
    return {
        "int_curr_symbol": code + " ", "currency_symbol": sym,
        "mon_decimal_point": dec, "mon_thousands_sep": grp,
        "mon_grouping": grouping(pat), "positive_sign": "", "negative_sign": minus,
        "int_frac_digits": frac, "frac_digits": frac,
        "p_cs_precedes": p_cs, "p_sep_by_space": p_sep,
        "n_cs_precedes": n_cs, "n_sep_by_space": n_sep,
        "p_sign_posn": 1, "n_sign_posn": n_posn,
        "crncystr": ("-" if p_cs else "+") + sym,
    }


def answer_expr(prefix, word, latin):
    """POSIX regular expression matching an answer: the digit/sign forms,
    the first letter of the word in both cases and the English letter."""
    letters = {word[0].lower(), word[0].upper(), latin, latin.upper()}
    return "^[%s%s]" % (prefix, "".join(sorted(letters)))


def emit_locale(name):
    lang, terr = name.split("_")
    loc = Locale.parse(name)
    syms = loc.number_symbols["latn"]
    dec_pat = loc.decimal_formats[None]
    days_f = loc.days["format"]
    mons_f = loc.months["format"]
    mons_s = loc.months["stand-alone"]
    periods = get_period_names(width="abbreviated", context="format", locale=loc)
    d_fmt = cldr_to_strftime(loc.date_formats["short"].pattern)
    t_fmt = cldr_to_strftime(loc.time_formats["medium"].pattern)
    dt = loc.datetime_formats["medium"]
    d_t_fmt = cldr_to_strftime(dt.replace("{1}", loc.date_formats["medium"].pattern)
                                 .replace("{0}", loc.time_formats["medium"].pattern))
    t_fmt_ampm = t_fmt if "%I" in t_fmt else "%I:%M:%S %p"
    yes, no = YESNO[lang]
    m = monetary(loc, terr)
    sym = name.lower()
    print("/* %s */" % name)
    print("static const struct __spfxd_lc_time time_%s = {" % sym)
    print("\t{ %s }," % ", ".join(cstr(days_f["abbreviated"][(d + 6) % 7]) for d in range(7)))
    print("\t{ %s }," % ", ".join(cstr(days_f["wide"][(d + 6) % 7]) for d in range(7)))
    print("\t{ %s }," % ", ".join(cstr(mons_f["abbreviated"][i]) for i in range(1, 13)))
    print("\t{ %s }," % ", ".join(cstr(mons_f["wide"][i]) for i in range(1, 13)))
    print("\t{ %s }," % ", ".join(cstr(mons_s["abbreviated"][i]) for i in range(1, 13)))
    print("\t{ %s }," % ", ".join(cstr(mons_s["wide"][i]) for i in range(1, 13)))
    print("\t{ %s, %s }," % (cstr(periods["am"]), cstr(periods["pm"])))
    print("\t%s, %s, %s, %s," % (cstr(d_t_fmt), cstr(d_fmt), cstr(t_fmt), cstr(t_fmt_ampm)))
    print("};")
    # strtod, scanf and printf handle a single-byte radix character only
    assert len(syms["decimal"]) == 1 and syms["decimal"] in ".,", (name, syms["decimal"])
    print("static const struct __spfxd_lc_numeric numeric_%s = { %s, %s, %s };" % (
        sym, cstr(syms["decimal"]), cstr(syms["group"]), cstr(grouping(dec_pat))))
    print("static const struct __spfxd_lc_monetary monetary_%s = {" % sym)
    print("\t%s, %s, %s, %s, %s, %s, %s, %s," % tuple(cstr(m[k]) for k in (
        "int_curr_symbol", "currency_symbol", "mon_decimal_point", "mon_thousands_sep",
        "mon_grouping", "positive_sign", "negative_sign", "crncystr")))
    print("\t%d, %d, %d, %d, %d, %d, %d, %d," % tuple(m[k] for k in (
        "int_frac_digits", "frac_digits", "p_cs_precedes", "p_sep_by_space",
        "n_cs_precedes", "n_sep_by_space", "p_sign_posn", "n_sign_posn")))
    print("};")
    print("static const struct __spfxd_lc_messages messages_%s = { %s, %s, %s, %s };" % (
        sym, cstr(answer_expr("+1", yes, "y")), cstr(answer_expr("-0", no, "n")),
        cstr(yes), cstr(no)))
    print()


def main():
    print("/* Generated by tools/gen-locales.py from Unicode CLDR %s (Babel %s) — do not edit.\n"
          " * Unicode data: Unicode License v3, see LICENSE-UNICODE. */"
          % (babel.core.get_cldr_version(), babel.__version__))
    print('#include "locale_impl.h"')
    print()
    for name in LOCALES:
        emit_locale(name)
    print("/* sorted by name for bsearch */")
    print("hidden const struct __spfxd_locale_data __locale_db[] = {")
    for name in sorted(LOCALES):
        sym = name.lower()
        print('\t{ "%s", "%s", &numeric_%s, &time_%s, &monetary_%s, &messages_%s },' % (
            name, name.split("_")[0], sym, sym, sym, sym))
    print("};")
    print("hidden const unsigned __locale_db_count = %d;" % len(LOCALES))


main()
