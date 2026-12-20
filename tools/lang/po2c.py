#!/usr/bin/env python3
"""Compiles gettext PO files into koto's string tables (src/core/lang_table.h).

  po2c.py table <in.po> -o <out.c>     const lang_table_t lang_table_<code>
  po2c.py index -o <out.c> <code>...   lang_all.c: the NULL-terminated lang_tables[]

The code is the PO's Language header ('-' and other non-identifier characters
become '_' in the C name); the language's own name is its X-Language-Name
header (the code when there is none). Entries are sorted by key in strcmp
order (byte order); fuzzy, obsolete (#~) and untranslated entries are left
out, so they fall back to English. A context's key is ctx "\\x04" msgid.

Exits 1 with a message naming the file on: a PO that does not parse, a
missing or unknown Plural-Forms, or a plural entry whose number of forms is not
the rule's.
"""
import argparse
import os
import re
import sys

# gettext's formulas, whitespace removed: plural rule -> (enum, nplurals).
_FEW = "n%10>=2&&n%10<=4&&(n%100<10||n%100>=20)"
RULES = {
    "0": ("LANG_PLURAL_ONE", 1),
    "n!=1": ("LANG_PLURAL_NOT_ONE", 2),
    "n>1": ("LANG_PLURAL_GT_ONE", 2),
    "n%10==1&&n%100!=11?0:" + _FEW + "?1:2": ("LANG_PLURAL_SLAVIC", 3),
    "n==1?0:" + _FEW + "?1:2": ("LANG_PLURAL_POLISH", 3),
}

ESCAPES = {"n": 10, "t": 9, "r": 13, "a": 7, "b": 8, "f": 12, "v": 11, '"': 34, "\\": 92, "?": 63, "'": 39}


class PoError(Exception):
    pass


def unquote(lit, where):
    """The bytes of one PO string literal ("..." with C escapes)."""
    if len(lit) < 2 or lit[0] != '"' or lit[-1] != '"':
        raise PoError("%s: not a string: %s" % (where, lit))
    body = lit[1:-1].encode("utf-8")
    out = bytearray()
    i = 0
    while i < len(body):
        c = body[i]
        if c == 0x22:  # an unescaped quote inside
            raise PoError("%s: stray '\"' in a string" % where)
        if c != 0x5C:
            out.append(c)
            i += 1
            continue
        if i + 1 >= len(body):
            raise PoError("%s: '\\' at the end of a string" % where)
        e = chr(body[i + 1])
        if e in ESCAPES:
            out.append(ESCAPES[e])
            i += 2
        elif e == "x":
            m = re.match(rb"[0-9A-Fa-f]{1,2}", body[i + 2:])
            if not m:
                raise PoError("%s: bad \\x escape" % where)
            out.append(int(m.group(0), 16))
            i += 2 + len(m.group(0))
        elif e in "01234567":
            m = re.match(rb"[0-7]{1,3}", body[i + 1:])
            v = int(m.group(0), 8)
            if v > 255:
                raise PoError("%s: bad octal escape" % where)
            out.append(v)
            i += 1 + len(m.group(0))
        else:
            raise PoError("%s: unknown escape \\%s" % (where, e))
    if 0 in out:
        raise PoError("%s: a NUL in a string" % where)
    return bytes(out)


def parse_po(path):
    """A list of entries: dict(ctx, id, plural, strs {index: bytes}, fuzzy, line)."""
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except (OSError, UnicodeDecodeError) as e:
        raise PoError("%s: %s" % (path, e))
    entries = []
    cur = None  # the entry being read
    field = None  # (name, index) the last keyword set, for continuation lines
    flags = set()

    def finish():
        nonlocal cur
        if cur is not None:
            if cur["id"] is None:
                raise PoError("%s:%d: an entry without msgid" % (path, cur["line"]))
            if not cur["strs"]:
                raise PoError("%s:%d: an entry without msgstr" % (path, cur["line"]))
            entries.append(cur)
        cur = None

    def new_entry(lineno):
        nonlocal cur, flags
        finish()
        cur = {"ctx": None, "id": None, "plural": None, "strs": {}, "fuzzy": "fuzzy" in flags, "flags": set(flags), "line": lineno}
        flags = set()

    for lineno, raw in enumerate(lines, 1):
        where = "%s:%d" % (path, lineno)
        line = raw.strip()
        if not line:
            finish()
            field = None
            flags = set()  # flags belong to the entry that follows them, not past a blank line
            continue
        if line.startswith("#"):  # comments; obsolete entries (#~ ...) are comments too
            if line.startswith("#,"):
                flags |= {f.strip() for f in line[2:].split(",")}
            continue
        if line.startswith('"'):
            if field is None:
                raise PoError("%s: a string with no keyword before it" % where)
            s = unquote(line, where)
            name, idx = field
            if name == "msgstr":
                cur["strs"][idx] += s
            else:
                cur[name] += s
            continue
        m = re.match(r"(msgctxt|msgid_plural|msgid|msgstr(?:\[(\d+)\])?)\s+(\".*\")$", line)
        if not m:
            raise PoError("%s: cannot parse: %s" % (where, line))
        kw, idx, lit = m.group(1), m.group(2), m.group(3)
        s = unquote(lit, where)
        if kw == "msgctxt":
            new_entry(lineno)
            cur["ctx"] = s
            field = ("ctx", None)
        elif kw == "msgid":
            if cur is None or cur["id"] is not None or cur["strs"]:
                new_entry(lineno)
            cur["id"] = s
            field = ("id", None)
        elif kw == "msgid_plural":
            if cur is None or cur["id"] is None or cur["plural"] is not None or cur["strs"]:
                raise PoError("%s: msgid_plural out of place" % where)
            cur["plural"] = s
            field = ("plural", None)
        else:
            if cur is None or cur["id"] is None:
                raise PoError("%s: msgstr without msgid" % where)
            i = int(idx) if idx is not None else None
            if (i is None) != (cur["plural"] is None):
                raise PoError("%s: %s does not match the entry (plural or not)" % (where, kw))
            key = i if i is not None else 0
            if key in cur["strs"]:
                raise PoError("%s: %s given twice" % (where, kw))
            cur["strs"][key] = s
            field = ("msgstr", key)
    finish()
    return entries


def header_fields(entries, path):
    heads = [e for e in entries if e["id"] == b"" and e["ctx"] is None]
    if not heads:
        raise PoError("%s: no header entry (msgid \"\")" % path)
    fields = {}
    for ln in heads[0]["strs"].get(0, b"").decode("utf-8").split("\n"):
        if ":" in ln:
            k, v = ln.split(":", 1)
            fields[k.strip()] = v.strip()
    return fields


def plural_rule(fields, path):
    pf = fields.get("Plural-Forms")
    if not pf:
        raise PoError("%s: no Plural-Forms header" % path)
    m = re.match(r"^\s*nplurals\s*=\s*(\d+)\s*;\s*plural\s*=(.*?);?\s*$", pf)
    if not m:
        raise PoError("%s: cannot parse Plural-Forms: %s" % (path, pf))
    nplurals = int(m.group(1))
    expr = re.sub(r"\s+", "", m.group(2))
    while expr.startswith("(") and expr.endswith(")") and _balanced(expr[1:-1]):
        expr = expr[1:-1]
    rule = RULES.get(expr)
    if rule is None:
        raise PoError("%s: unknown plural rule: %s" % (path, m.group(2).strip()))
    if rule[1] != nplurals:
        raise PoError("%s: nplurals=%d, but the rule has %d forms" % (path, nplurals, rule[1]))
    return rule


def _balanced(s):
    depth = 0
    for c in s:
        depth += {"(": 1, ")": -1}.get(c, 0)
        if depth < 0:
            return False
    return depth == 0


def c_ident(code):
    return re.sub(r"[^A-Za-z0-9_]", "_", code)


def c_str(b):
    """A C string literal holding the bytes b, ASCII only: every control byte
    and byte >= 0x80 as a three-digit octal escape ('?' escaped: trigraphs)."""
    out = ['"']
    for c in b:
        if c == 0x22:
            out.append('\\"')
        elif c == 0x5C:
            out.append("\\\\")
        elif c == 0x3F:
            out.append("\\?")
        elif 0x20 <= c < 0x7F:
            out.append(chr(c))
        else:
            out.append("\\%03o" % c)
    out.append('"')
    return "".join(out)


def make_table(path):
    entries = parse_po(path)
    fields = header_fields(entries, path)
    code = fields.get("Language", "")
    if not code or not re.fullmatch(r"[A-Za-z0-9_@-]+", code):
        raise PoError("%s: no usable Language header" % path)
    stem = os.path.splitext(os.path.basename(path))[0]
    if stem != code:
        raise PoError("%s: Language is '%s', but the file is named %s.po" % (path, code, stem))
    name = fields.get("X-Language-Name") or code
    enum, nplurals = plural_rule(fields, path)
    rows = {}
    for e in entries:
        if e["id"] == b"" and e["ctx"] is None:
            continue
        where = "%s:%d" % (path, e["line"])
        forms = [e["strs"][i] for i in sorted(e["strs"])]
        if e["plural"] is not None:
            if not e["strs"]:
                raise PoError("%s: msgid \"%s\" has no msgstr[] forms" % (where, e["id"].decode("utf-8", "replace")))
            if max(e["strs"]) >= nplurals:
                raise PoError("%s: msgstr[%d], but the rule has %d forms" % (where, max(e["strs"]), nplurals))
            if sorted(e["strs"]) != list(range(len(e["strs"]))):
                raise PoError("%s: the msgstr[] indexes have a gap" % where)
            if len(e["strs"]) != nplurals:
                raise PoError("%s: msgid \"%s\" has %d msgstr[] forms, but the rule has %d"
                              % (where, e["id"].decode("utf-8", "replace"), len(e["strs"]), nplurals))
        key = e["id"] if e["ctx"] is None else e["ctx"] + b"\x04" + e["id"]
        if key in rows:
            raise PoError("%s: the msgid is given twice" % where)
        rows[key] = None
        if e["fuzzy"] or any(not f for f in forms):
            continue  # left out: English
        rows[key] = forms
    table = sorted((k, v) for k, v in rows.items() if v is not None)
    ident = c_ident(code)
    src = path
    lines = ["/* Generated by tools/lang/po2c.py from %s; do not edit. */" % src,
             '#include "src/core/lang_table.h"', ""]
    if table:
        lines.append("static const lang_entry_t entries[] = {")
        for k, forms in table:
            fs = [c_str(f) for f in forms] + ["NULL"] * (3 - len(forms))
            lines.append("\t{%s, {%s}}," % (c_str(k), ", ".join(fs)))
        lines.append("};")
        lines.append("")
        n, ents = "sizeof entries / sizeof entries[0]", "entries"
    else:
        n, ents = "0", "NULL"
    lines.append("const lang_table_t lang_table_%s = {%s, %s, %s, %s, %s};"
                 % (ident, c_str(code.encode()), c_str(name.encode("utf-8")), enum, n, ents))
    return "\n".join(lines) + "\n"


def make_index(codes):
    lines = ["/* Generated by tools/lang/po2c.py; do not edit. The compiled languages. */",
             '#include "src/core/lang_table.h"', ""]
    for c in codes:
        lines.append("extern const lang_table_t lang_table_%s;" % c_ident(c))
    lines.append("const lang_table_t *const lang_tables[] = {%s};"
                 % ", ".join(["&lang_table_%s" % c_ident(c) for c in codes] + ["NULL"]))
    return "\n".join(lines) + "\n"


def write(path, text):
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="ascii") as f:
        f.write(text)
    os.replace(tmp, path)


def main():
    ap = argparse.ArgumentParser(description="Compiles PO files into koto's string tables.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    t = sub.add_parser("table", help="one PO -> a lang_table_t")
    t.add_argument("po")
    t.add_argument("-o", dest="out", required=True)
    i = sub.add_parser("index", help="lang_all.c listing the codes")
    i.add_argument("-o", dest="out", required=True)
    i.add_argument("codes", nargs="*")
    args = ap.parse_args()
    try:
        text = make_table(args.po) if args.cmd == "table" else make_index(args.codes)
    except PoError as e:
        print("po2c: %s" % e, file=sys.stderr)
        return 1
    write(args.out, text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
