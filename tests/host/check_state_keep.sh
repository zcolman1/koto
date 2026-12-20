#!/usr/bin/env bash
# Host check (needs `make host fixtures`): a session that never plays its queue
# must not rewrite the saved queue. Run from the repo root. A restore that
# loads adds the play order it rebuilt from the seed (an `order=` line) and
# changes nothing else; one that loads nothing leaves the file as it was.
set -u
export SDL_VIDEODRIVER=dummy
bin=build/host/r1player
fix=$PWD/build/fixtures
tmp=$(mktemp -d /tmp/r1keepXXXXXX)
trap 'rm -rf "$tmp"' EXIT
fail=0

write_state() { # dir file1 file2 file3
	mkdir -p "$1"
	cat >"$1/state" <<EOS
r1player-state 1
folder=$fix
index=1
position_ms=500
shuffle=1
seed=77
shuffle_first=1
repeat=2
volume=30
count=3
path=$2
path=$3
path=$4
end
EOS
}

run() { # state_dir [args...]
	local d=$1
	shift
	R1_STATE_DIR=$d timeout 3 "$bin" "$@" >"$tmp/log" 2>&1
}

check_same() { # name dir
	if cmp -s "$2/state" "$2/orig"; then
		echo "ok: $1"
	else
		echo "FAIL: $1"
		diff "$2/orig" "$2/state"
		fail=1
	fi
}

# The same, apart from the order line the restore adds (3 tracks).
check_same_with_order() { # name dir
	if grep -v '^order=' "$2/state" | cmp -s - "$2/orig" &&
		[ "$(grep -cE '^order=[0-2],[0-2],[0-2]$' "$2/state")" = 1 ]; then
		echo "ok: $1"
	else
		echo "FAIL: $1"
		diff "$2/orig" "$2/state"
		fail=1
	fi
}

# 1. The saved state is read at start-up, and a session that never plays
# leaves its queue alone.
d=$tmp/startup
write_state "$d" "$fix/album_1.flac" "$fix/album_2.flac" "$fix/album_3.flac"
cp "$d/state" "$d/orig"
run "$d"
grep -q '^state: volume=30 queue=3$' "$tmp/log" || { echo "FAIL: start-up line"; fail=1; }
check_same_with_order "a session that never plays keeps the saved queue" "$d"

# 2. A restore that finds none of its files keeps the queue (e.g. no SD card).
d=$tmp/missing
write_state "$d" /nonexistent/a.flac /nonexistent/b.flac /nonexistent/c.flac
cp "$d/state" "$d/orig"
run "$d"
check_same "restore with missing files keeps the saved queue" "$d"

# 3. A normal restore is unchanged by a session that only looked at it.
d=$tmp/restore
write_state "$d" "$fix/album_1.flac" "$fix/album_2.flac" "$fix/album_3.flac"
cp "$d/state" "$d/orig"
run "$d"
check_same_with_order "restore keeps the saved queue" "$d"

exit $fail
