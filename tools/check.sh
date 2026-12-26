#!/usr/bin/env bash
# Run the unit tests and every tests/host/check_* concurrently.
#   tools/check.sh [-j N] [--host-only | --unit-only]
# Does not build anything: run `make check` (it builds, then calls this).
# Logs land in build/check/<name>.log; a summary table is printed at the end.
set -euo pipefail

# Keep parallel simulator runs off the desktop.
export SDL_VIDEODRIVER=dummy

cd "$(dirname "$0")/.."

jobs=$(nproc)
want_unit=1
want_host=1
timeout_s=${R1_CHECK_TIMEOUT:-900}

while [ $# -gt 0 ]; do
	case $1 in
	-j) jobs=${2:-}; shift $(($# > 1 ? 2 : 1)) ;;
	-j*) jobs=${1#-j}; shift ;;
	--host-only) want_unit=0; shift ;;
	--unit-only) want_host=0; shift ;;
	*) echo "usage: $0 [-j N] [--host-only|--unit-only]" >&2; exit 2 ;;
	esac
done
if ! [[ $jobs =~ ^[1-9][0-9]*$ ]]; then
	echo "check: -j needs a positive number, got '$jobs'" >&2
	exit 2
fi
if [ "$want_unit" = 0 ] && [ "$want_host" = 0 ]; then
	echo "check: --host-only and --unit-only exclude each other" >&2
	exit 2
fi

missing=0
need() { [ -e "$1" ] || { echo "check: missing $1" >&2; missing=1; }; }
if [ "$want_host" = 1 ]; then need build/host/koto; need build/fixtures/.stamp; fi
if [ "$want_unit" = 1 ]; then need build/test/unit_tests; fi
if [ "$missing" = 1 ]; then
	echo "check: run 'make check' (it builds everything first)" >&2
	exit 1
fi

out=build/check
rm -rf "$out"
mkdir -p "$out"

names=()
if [ "$want_unit" = 1 ]; then names+=(unit_tests); fi
if [ "$want_host" = 1 ]; then
	for f in tests/host/check_*.py tests/host/check_*.sh; do
		if [ -e "$f" ]; then names+=("$f"); fi
	done
fi

# One job: run it, log it, record "<name> <exit> <seconds>" in <name>.res.
run_job() {
	local item=$1 out=$2 limit=$3 name cmd start rc
	case $item in
	unit_tests) name=unit_tests; cmd=(./build/test/unit_tests) ;;
	*.py) name=$(basename "$item"); cmd=(python3 "$item") ;;
	*.sh) name=$(basename "$item"); cmd=(bash "$item") ;;
	esac
	start=$SECONDS
	rc=0
	# timeout leads its own process group; its pid is recorded so an interrupted
	# runner can kill the group. -k: a job that ignores SIGTERM is killed 10 s later.
	# Shots go under build/check (cleared each run), not a new /tmp directory per run: the host
	# checks' default is a temporary directory they never remove, which filled /tmp.
	mkdir -p "$out/shots/$name"
	R1_SHOT_DIR="$PWD/$out/shots/$name" timeout -k 10 "$limit" "${cmd[@]}" >"$out/$name.log" 2>&1 </dev/null &
	echo $! >"$out/$name.pid"
	wait $! || rc=$?
	if [ "$rc" = 124 ] || [ "$rc" = 137 ]; then echo "check: timed out after ${limit}s" >>"$out/$name.log"; fi
	echo "$name $rc $((SECONDS - start))" >"$out/$name.res"
}
export -f run_job

# On Ctrl-C / TERM, kill the process group of every job still running.
interrupted() {
	trap '' INT TERM
	local p
	for p in "$out"/*.pid; do
		[ -e "$p" ] || continue
		if [ ! -e "${p%.pid}.res" ]; then kill -TERM -- "-$(cat "$p")" 2>/dev/null || true; fi
	done
	kill -TERM "$xpid" 2>/dev/null || true
	wait 2>/dev/null || true
	echo "check: interrupted" >&2
	exit 130
}
trap interrupted INT TERM

t0=$SECONDS
printf '%s\n' "${names[@]}" | xargs -P "$jobs" -I{} bash -c 'run_job "$@"' _ {} "$out" "$timeout_s" &
xpid=$!
wait "$xpid" || true
wall=$((SECONDS - t0))

echo
printf '%-28s %-6s %7s\n' NAME RESULT SECONDS
{ cat "$out"/*.res 2>/dev/null || true; } | sort -k3,3nr | while read -r name rc secs; do
	if [ "$rc" = 0 ]; then res=PASS; else res=FAIL; fi
	printf '%-28s %-6s %7s\n' "$name" "$res" "$secs"
done
fail=0
# A job with no result (its shell was killed, the disk is full) has not passed.
for item in "${names[@]}"; do
	name=$(basename "$item")
	if [ ! -s "$out/$name.res" ]; then
		fail=$((fail + 1))
		echo
		echo "=== $name FAILED: it left no result ==="
	fi
done
for r in "$out"/*.res; do
	[ -s "$r" ] || continue
	read -r name rc secs <"$r"
	if [ "$rc" != 0 ]; then
		fail=$((fail + 1))
		echo
		echo "=== $name FAILED (exit $rc); last 30 lines of $out/$name.log ==="
		tail -n 30 "$out/$name.log"
	fi
done
echo
echo "total wall time: ${wall}s, ${#names[@]} jobs, $fail failed"
[ "$fail" = 0 ]
