#!/usr/bin/env bash
# po2c.py and check.py reject what they must and accept the fixture; make pot works.
set -u
cd "$(dirname "$0")/../.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fail=0
bad() { echo "check_lang_po: FAIL: $*" >&2; fail=1; }

hdr() { # hdr <code> <plural-forms>
	printf 'msgid ""\nmsgstr ""\n"Language: %s\\n"\n"Content-Type: text/plain; charset=UTF-8\\n"\n"Plural-Forms: %s\\n"\n\n' "$1" "$2"
}
SLAV='nplurals=3; plural=(n%10==1 && n%100!=11 ? 0 : n%10>=2 && n%10<=4 && (n%100<10 || n%100>=20) ? 1 : 2);'

# (a) an unknown plural rule: exit 1, stderr names the file
{ hdr aa 'nplurals=3; plural=(n%3);'; } >"$tmp/aa.po"
if python3 tools/lang/po2c.py table "$tmp/aa.po" -o "$tmp/aa.c" 2>"$tmp/err"; then bad "plural=(n%3) accepted"; fi
grep -q "aa.po" "$tmp/err" || bad "bad plural: stderr does not name the file: $(cat "$tmp/err")"

# (b) %d translated as %s: check.py exits 1 and names the msgid
{ hdr bb 'nplurals=2; plural=(n != 1);'; printf '#, c-format\nmsgid "%%d tracks"\nmsgstr "%%s pistas"\n'; } >"$tmp/bb.po"
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "%%d tracks"\nmsgstr ""\n' >"$tmp/t.pot"
if python3 tools/lang/check.py --pot "$tmp/t.pot" "$tmp/bb.po" >"$tmp/out" 2>"$tmp/err"; then bad "%d -> %s accepted"; fi
grep -q '%d tracks' "$tmp/out" "$tmp/err" || bad "printf mismatch does not name the msgid"

# (c) the fixture passes and is reported
python3 tools/lang/check.py --pot "$tmp/t.pot" tests/fixtures/lang/xx.po >"$tmp/out" 2>"$tmp/err" || bad "fixture rejected: $(cat "$tmp/err")"
grep -q '^xx:' "$tmp/out" || bad "fixture not reported: $(cat "$tmp/out")"

# (d) make pot writes a template with a header
make -s pot POT="$tmp/koto.pot" >/dev/null 2>"$tmp/err" || bad "make pot failed: $(cat "$tmp/err")"
grep -q '^"Content-Type: text/plain; charset=UTF-8' "$tmp/koto.pot" 2>/dev/null || bad "koto.pot has no header"

# (e) #, fuzzy on an obsolete entry does not leak onto the next real entry
{ hdr cc 'nplurals=2; plural=(n != 1);'
  printf '#, fuzzy\n#~ msgid "Old"\n#~ msgstr "Vieux"\n\nmsgid "Real"\nmsgstr "Reel"\n'; } >"$tmp/cc.po"
python3 tools/lang/po2c.py table "$tmp/cc.po" -o "$tmp/cc.c" 2>"$tmp/err" || bad "obsolete case failed: $(cat "$tmp/err")"
grep -q '"Reel"' "$tmp/cc.c" 2>/dev/null || bad "a real entry after an obsolete #, fuzzy block was dropped"

# (f) a plural entry with fewer forms than the rule
{ hdr dd "$SLAV"; printf 'msgid "%%d x"\nmsgid_plural "%%d xs"\nmsgstr[0] "a"\nmsgstr[1] "b"\n'; } >"$tmp/dd.po"
if python3 tools/lang/po2c.py table "$tmp/dd.po" -o "$tmp/dd.c" 2>"$tmp/err"; then bad "2 forms under a 3-form rule accepted"; fi
grep -q 'dd.po' "$tmp/err" && grep -q '%d x' "$tmp/err" || bad "short plural: stderr lacks file and msgid: $(cat "$tmp/err")"

# (g) prose with a bare "%" is not a format; a plural form may omit trailing conversions
{ hdr ee 'nplurals=2; plural=(n != 1);'
  printf 'msgid "100%% done"\nmsgstr "100 %% fait"\n\n#, c-format\nmsgid "%%d track"\nmsgid_plural "%%d tracks"\nmsgstr[0] "Una pista"\nmsgstr[1] "%%d pistas"\n'; } >"$tmp/ee.po"
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "100%% done"\nmsgstr ""\n' >"$tmp/e.pot"
python3 tools/lang/check.py --pot "$tmp/e.pot" "$tmp/ee.po" >"$tmp/out" 2>&1 || bad "100 % prose or an omitted trailing conversion rejected: $(cat "$tmp/out")"

# (h) a plural with no msgstr[] is an error, not a crash
{ hdr ff 'nplurals=2; plural=(n != 1);'; printf 'msgid "a"\nmsgid_plural "as"\nmsgstr ""\n'; } >"$tmp/ff.po"
python3 tools/lang/po2c.py table "$tmp/ff.po" -o "$tmp/ff.c" 2>"$tmp/err" && bad "plural without msgstr[] accepted"
grep -q Traceback "$tmp/err" && bad "plural without msgstr[] crashed"

# (i) a msgid without c-format whose translation adds a conversion fails; "%%" and prose stay fine
{ hdr gg 'nplurals=2; plural=(n != 1);'; printf 'msgid "Battery low"\nmsgstr "Akku %%s schwach"\n'; } >"$tmp/gg.po"
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "Battery low"\nmsgstr ""\n' >"$tmp/g.pot"
if python3 tools/lang/check.py --pot "$tmp/g.pot" "$tmp/gg.po" >"$tmp/out" 2>&1; then bad "%s added to a no-c-format entry accepted"; fi
grep -q 'Battery low' "$tmp/out" || bad "added conversion does not name the msgid: $(cat "$tmp/out")"
{ hdr gh 'nplurals=2; plural=(n != 1);'; printf 'msgid "Battery low"\nmsgstr "Akku 100%%%% schwach"\n'; } >"$tmp/gh.po"
python3 tools/lang/check.py --pot "$tmp/g.pot" "$tmp/gh.po" >"$tmp/out" 2>&1 || bad "%% in a no-c-format entry rejected: $(cat "$tmp/out")"

# (j) the space flag counts: "% d" against "%d"
{ hdr hh 'nplurals=2; plural=(n != 1);'; printf '#, c-format\nmsgid "%%s left"\nmsgstr "%% d restant"\n'; } >"$tmp/hh.po"
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "%%s left"\nmsgstr ""\n' >"$tmp/h.pot"
if python3 tools/lang/check.py --pot "$tmp/h.pot" "$tmp/hh.po" >"$tmp/out" 2>&1; then bad "% d for %s accepted"; fi
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "%%d left"\nmsgstr ""\n' >"$tmp/h2.pot"
{ hdr hi 'nplurals=2; plural=(n != 1);'; printf '#, c-format\nmsgid "%%d left"\nmsgstr "%% s restant"\n'; } >"$tmp/hi.po"
if python3 tools/lang/check.py --pot "$tmp/h2.pot" "$tmp/hi.po" >"$tmp/out" 2>&1; then bad "% s for %d accepted"; fi
{ hdr hj 'nplurals=2; plural=(n != 1);'; printf 'msgid "Done"\nmsgstr "Fait %% d"\n'; } >"$tmp/hj.po"
printf 'msgid ""\nmsgstr ""\n"Content-Type: text/plain; charset=UTF-8\\n"\n\nmsgid "Done"\nmsgstr ""\n' >"$tmp/j.pot"
if python3 tools/lang/check.py --pot "$tmp/j.pot" "$tmp/hj.po" >"$tmp/out" 2>&1; then bad "% d added to a no-c-format entry accepted"; fi

# (k) the real translations pass check.py against the template (no lang/*.po yet: a no-op)
for po in lang/*.po; do
	[ -e "$po" ] || continue
	python3 tools/lang/check.py --pot lang/koto.pot "$po" >"$tmp/out" 2>&1 || bad "$po: $(cat "$tmp/out")"
done

[ $fail = 0 ] && echo "check_lang_po: ok"
exit $fail
