#!/usr/bin/env bash
# Host check (needs `make host fixtures`): `r1player --chapters <file>` prints
# one "HH:MM:SS title" line per chapter and exits 0; a file without chapters
# prints nothing and exits 0; a file that cannot be opened prints the decoder's
# error on stderr and exits 1. Hermetic: reads build/fixtures only. Run from the
# repo root.
set -u
bin=build/host/r1player
fix=build/fixtures
tmp=$(mktemp -d /tmp/r1chapXXXXXX)
trap 'rm -rf "$tmp"' EXIT
fail=0

# 1. A book with chapters.
timeout 10 "$bin" --chapters "$fix/aac_22k.m4b" >"$tmp/out" 2>"$tmp/err"
rc=$?
printf '00:00:00 One\n00:00:02 Two\n00:00:04 Three\n' >"$tmp/want"
if [ $rc -eq 0 ] && cmp -s "$tmp/out" "$tmp/want"; then
	echo "ok: chapters listed"
else
	echo "FAIL: chapters listed (exit $rc)"
	diff "$tmp/want" "$tmp/out"
	fail=1
fi

# 2. No chapters: nothing printed, exit 0.
timeout 10 "$bin" --chapters "$fix/s16_48k.flac" >"$tmp/out" 2>"$tmp/err"
rc=$?
if [ $rc -eq 0 ] && [ ! -s "$tmp/out" ]; then
	echo "ok: no chapters prints nothing"
else
	echo "FAIL: no chapters (exit $rc)"
	cat "$tmp/out"
	fail=1
fi

# 3. A missing file: the error on stderr, nothing on stdout, exit 1.
timeout 10 "$bin" --chapters "$fix/does_not_exist.m4b" >"$tmp/out" 2>"$tmp/err"
rc=$?
if [ $rc -eq 1 ] && [ ! -s "$tmp/out" ] && [ -s "$tmp/err" ]; then
	echo "ok: missing file exits 1 with an error"
else
	echo "FAIL: missing file (exit $rc)"
	cat "$tmp/err"
	fail=1
fi

# 4. No file argument is a usage error, not a crash.
timeout 10 "$bin" --chapters >"$tmp/out" 2>"$tmp/err"
rc=$?
if [ $rc -eq 1 ] && [ -s "$tmp/err" ]; then
	echo "ok: missing argument exits 1"
else
	echo "FAIL: missing argument (exit $rc)"
	fail=1
fi

exit $fail
