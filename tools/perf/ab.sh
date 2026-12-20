#!/usr/bin/env bash
# Standardized quiet vs FLAC performance A/B on the R1.
# Thin wrapper over tools/perf/bench.py (kept for muscle memory):
#   tools/perf/ab.sh <outdir> [rounds] [extra bench.py args...]
set -euo pipefail
if [ $# -lt 1 ]; then
	echo "usage: $0 <outdir> [rounds] [bench.py args...]" >&2
	exit 2
fi
out=$1; shift
rounds=2
if [ $# -ge 1 ] && [[ "$1" =~ ^[0-9]+$ ]]; then
	rounds=$1; shift
fi
here=$(cd "$(dirname "$0")" && pwd)
exec python3 "$here/bench.py" "$out" --modes quiet,flac --rounds "$rounds" "$@"
