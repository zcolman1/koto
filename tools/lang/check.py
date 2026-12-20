#!/usr/bin/env python3
"""Checks koto's translations.

  check.py [--pot build/lang/koto.pot] [lang/*.po]

Without --pot the template is regenerated into build/lang/koto.pot (make pot).
For each PO prints "<code>: <done>/<total> translated, <k> obsolete": done is
the template's strings the PO translates (not fuzzy, not empty), total the
template's strings, obsolete the PO's strings no longer in the template plus
its #~ entries. Missing strings are a report. Exits 1 on a PO po2c rejects
(unparsable, bad Plural-Forms, wrong number of plural forms) or a translation
whose printf conversions differ from its English (compared in argument order,
%n$ resolved; a plural form may omit trailing ones; every plural form against msgid_plural). An entry not flagged c-format
may not add any conversion but %%: msgids are often used as formats.
"""
import argparse
import glob
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import po2c  # noqa: E402

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

CONV = re.compile(r"%(?:(\d+)\$)?[-+#0' ]*(\*|\d+)?(?:\.(\*|\d+))?(hh|h|ll|l|z|j|t|L)?([diouxXeEfFgGaAcspn%])")


def conversions(s):
    """The ordered list of argument types of a printf format."""
    args = {}
    nxt = 1
    for m in CONV.finditer(s):
        if m.group(5) == "%":
            continue
        for star in (m.group(2), m.group(3)):
            if star == "*":
                args[nxt] = "int"
                nxt += 1
        if m.group(1):
            pos = int(m.group(1))
        else:
            pos = nxt
            nxt += 1
        args[pos] = (m.group(4) or "") + m.group(5)
    return [args[k] for k in sorted(args)]


def read_obsolete(path):
    n = 0
    with open(path, encoding="utf-8") as f:
        for ln in f:
            if re.match(r"#~\s*msgid\s", ln):
                n += 1
    return n


def key_of(e):
    return e["id"] if e["ctx"] is None else e["ctx"] + b"\x04" + e["id"]


def real(entries):
    return [e for e in entries if not (e["id"] == b"" and e["ctx"] is None)]


def is_format(e, pot_flags):
    """Only a real printf format is compared: xgettext's (or the PO's) c-format flag."""
    flags = e["flags"] | pot_flags.get(key_of(e), set())
    return "c-format" in flags and "no-c-format" not in flags


def check_po(path, pot_flags):
    pot_keys = pot_flags
    errors = []
    po2c.make_table(path)  # the build's own checks: parse, header, plural rule and forms
    entries = po2c.parse_po(path)
    done = 0
    obsolete = read_obsolete(path)
    for e in real(entries):
        k = key_of(e)
        if k not in pot_keys:
            obsolete += 1
        forms = [e["strs"][i] for i in sorted(e["strs"])]
        if e["fuzzy"] or any(not f for f in forms):
            continue
        if k in pot_keys:
            done += 1
        english = e["id"] if e["plural"] is None else e["plural"]
        if not is_format(e, pot_flags):
            # not flagged c-format, yet many such msgids are used as formats (ui_toast(tr("Battery low"))):
            # a translation may not add a conversion the English lacks (%% is fine)
            # (English prose like "100% done" parses as a conversion itself: those are left alone)
            if conversions(english.decode("utf-8", "replace")):
                continue
            for i, f in enumerate(forms):
                got = conversions(f.decode("utf-8", "replace"))
                if got:
                    errors.append('%s:%d: msgid "%s": translation adds printf conversions %s the English lacks%s' % (
                        path, e["line"], e["id"].decode("utf-8", "replace"), got,
                        "" if e["plural"] is None else " (msgstr[%d])" % i))
            continue
        want = conversions(english.decode("utf-8", "replace"))
        for i, f in enumerate(forms):
            got = conversions(f.decode("utf-8", "replace"))
            # a plural form may leave out trailing conversions ("Una pista"), nothing else
            if got != (want[:len(got)] if e["plural"] is not None else want):
                errors.append('%s:%d: msgid "%s": printf conversions %s differ from English %s%s' % (
                    path, e["line"], e["id"].decode("utf-8", "replace"), got, want,
                    "" if e["plural"] is None else " (msgstr[%d])" % i))
    return done, obsolete, errors


def main():
    ap = argparse.ArgumentParser(description="Checks koto's translations.")
    ap.add_argument("--pot")
    ap.add_argument("pos", nargs="*")
    args = ap.parse_args()
    pot = args.pot
    if pot is None:
        pot = "build/lang/koto.pot"
        r = subprocess.run(["make", "-s", "pot", "POT=" + pot])
        if r.returncode:
            print("check: make pot failed", file=sys.stderr)
            return 1
    pos = args.pos or sorted(glob.glob("lang/*.po"))
    try:
        pot_flags = {key_of(e): e["flags"] for e in real(po2c.parse_po(pot))}
    except po2c.PoError as e:
        print("check: %s" % e, file=sys.stderr)
        return 1
    rc = 0
    for path in pos:
        try:
            done, obsolete, errors = check_po(path, pot_flags)
        except po2c.PoError as e:
            print("check: %s" % e, file=sys.stderr)
            rc = 1
            continue
        code = os.path.splitext(os.path.basename(path))[0]
        print("%s: %d/%d translated, %d obsolete" % (code, done, len(pot_flags), obsolete))
        for m in errors:
            print("check: " + m)
            rc = 1
    return rc


if __name__ == "__main__":
    sys.exit(main())
