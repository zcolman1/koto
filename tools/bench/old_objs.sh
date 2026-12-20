#!/bin/sh
# chain_bench's reference: src/engine/dsp.c and pcm.c as of a base commit, in
# one object whose own global symbols are renamed old_<name>, so that it links
# beside the current ones.
#   NM=... tools/bench/old_objs.sh <base commit> <out.o> <cc> <cflags...>
set -eu
base=$1 out=$2
shift 2
cc=$1
shift
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
git archive "$base" src/engine src/decoders | tar -x -C "$tmp"
# The base's headers first: its sources include them as "src/...".
for f in dsp pcm; do "$cc" -I"$tmp" "$@" -c "$tmp/src/engine/$f.c" -o "$tmp/$f.o"; done
"$cc" -r -nostdlib -o "$tmp/old.o" "$tmp/dsp.o" "$tmp/pcm.o"
"${NM:-nm}" -g --defined-only "$tmp/old.o" | awk '{print $3 " old_" $3}' >"$tmp/syms"
"${OBJCOPY:-objcopy}" --redefine-syms="$tmp/syms" "$tmp/old.o" "$out"
