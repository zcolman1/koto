#!/bin/bash
# AAC bit-identity A/B under qemu-mipsel: decodes the files and runs four
# encodes (one LATM, as bluealsa's A2DP AAC) with the library in <stockdir>
# and in <newdir>, and compares the hashes (the CPU times are shown, not compared). Needs build/target/aacprobe.
#   tools/aac_ab.sh <stockdir> <newdir> <file>...
# Each dir holds a libfdk-aac.so.2; the C library is the toolchain's sysroot.
set -u
[ $# -ge 3 ] || { echo "usage: $0 <stockdir> <newdir> <file>..." >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
stock=$(cd "$1" && pwd) || exit 2
new=$(cd "$2" && pwd) || exit 2
shift 2
cross=${CROSS:-$HOME/x-tools/mipsel-r1-linux-gnu/bin/mipsel-r1-linux-gnu-}
libc=$("${cross}gcc" -print-sysroot)
probe=$root/build/target/aacprobe
[ -x "$probe" ] || { echo "$probe missing: make build/target/aacprobe" >&2; exit 2; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

run() { # dir out args...
	local dir=$1 out=$2
	shift 2
	# A decode that fails (a file that is not AAC) is not an error here: its
	# "error <path>" line is compared like a hash. An encode failing is.
	qemu-mipsel -L "$libc" -E LD_LIBRARY_PATH="$dir" "$probe" "$@" >"$out" 2>"$out.err"
	[ -s "$out" ] || { echo "aacprobe $* printed nothing with $dir" >&2; return 1; }
	[ "$1" = decode ] || grep -q ' cpu ' "$out" || { echo "aacprobe $* failed with $dir" >&2; return 1; }
}

fail=0
decodes=0
undecodable=0
minbytes=1
encodes=0
differ() { # a b label: compare the hash lines, print the pair
	local a=$1 b=$2 label=$3
	grep -v ' cpu ' "$a" >"$a.h"
	grep -v ' cpu ' "$b" >"$b.h"
	echo "== $label"
	echo "-- stock: $(cat "$a.h" | tr '\n' ' ') [$(grep ' cpu ' "$a")]"
	echo "-- new:   $(cat "$b.h" | tr '\n' ' ') [$(grep ' cpu ' "$b")]"
	if ! cmp -s "$a.h" "$b.h"; then
		echo "DIFFERING:"
		diff "$a.h" "$b.h"
		fail=1
	fi
}

for f in "$@"; do
	run "$stock" "$work/a" decode "$f" || fail=1
	run "$new" "$work/b" decode "$f" || fail=1
	differ "$work/a" "$work/b" "decode $f"
	if grep -q '^error ' "$work/a" || grep -q '^error ' "$work/b"; then
		undecodable=$((undecodable + 1))
		{ sed 's/^/stock: /' "$work/a.err"; sed 's/^/new:   /' "$work/b.err"; } >>"$work/failed"
	else
		decodes=$((decodes + 1))
	fi
done
# aot rate channels bitrate [transmux]: AAC-LC, HE-AAC, and AAC-LC in LATM
# (TT_MP4_LATM_MCP1, 6: bluealsa's A2DP encoder).
for cfg in "2 48000 2 256000" "2 44100 2 256000" "5 48000 2 64000" "2 48000 2 256000 6"; do
	# shellcheck disable=SC2086
	run "$stock" "$work/a" encode $cfg || fail=1
	# shellcheck disable=SC2086
	run "$new" "$work/b" encode $cfg || fail=1
	differ "$work/a" "$work/b" "encode $cfg"
	for o in a b; do
		[ "$(awk 'NF == 2 && $1 !~ /^encode/ {print $2}' "$work/$o")" -gt 0 ] 2>/dev/null || minbytes=0
	done
	encodes=$((encodes + 1))
done

if [ -s "$work/failed" ]; then
	echo "files that did not decode ($undecodable):"
	sed 's/^/  /' "$work/failed"
fi
if [ "$decodes" = 0 ]; then
	echo "aac a/b: NOTHING VERIFIED (no file decoded in both)"
	fail=1
fi
if [ "$minbytes" = 0 ]; then
	echo "aac a/b: NOTHING VERIFIED (an encode produced 0 bytes)"
	fail=1
fi
if [ $fail = 0 ]; then
	echo "aac a/b: identical ($decodes decodes, $encodes encodes; $undecodable files fail alike in both)"
else
	echo "aac a/b: DIFFERENT"
	exit 1
fi
