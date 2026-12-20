#!/usr/bin/env bash
# Host check (needs `make host fixtures`): a shuffled queue's saved play order
# (the `order=` line) survives a restart, and a state file from before the
# line still loads. Run from the repo root.
set -u
bin=build/host/r1player
fix=$PWD/build/fixtures
tmp=$(mktemp -d /tmp/r1qstateXXXXXX)
trap 'rm -rf "$tmp"' EXIT
fail=0

paths=("$fix/album_1.flac" "$fix/album_2.flac" "$fix/album_3.flac" "$fix/book_1.flac" "$fix/book_2.flac"
	"$fix/s16_48k.flac")
order="order=4,1,5,0,2,3" # not the one seed 77 builds (case 2 checks), so a kept line was read

write_state() { # dir order-line (empty: none) [index position_ms repeat]
	mkdir -p "$1"
	{
		printf 'r1player-state 1\nfolder=%s\nindex=%s\nposition_ms=%s\nshuffle=1\nseed=77\nshuffle_first=4\n' \
			"$fix" "${3:-2}" "${4:-500}"
		printf 'repeat=%s\nvolume=30\ncount=6\n' "${5:-2}"
		printf 'path=%s\n' "${paths[@]}"
		[ -n "$2" ] && printf '%s\n' "$2"
		printf 'end\n'
	} >"$1/state"
	printf 'setup.done=1\n' >"$1/settings.ini"
	touch -d '2000-01-01' "$1/state" # so a rewrite shows
}

run() { # state_dir [verify script lines, default: wait 1500 then quit] (3 s at most)
	local d=$1
	shift
	if [ $# -eq 0 ]; then set -- 'wait 1500' 'quit'; fi
	printf '%s\n' "$@" >"$tmp/verify.txt"
	mkdir -p "$tmp/lib"
	env -u R1_LIBRARY_ROOT SDL_VIDEODRIVER=dummy R1_PCM=null R1_KEYS=/nonexistent R1_STATE_DIR="$d" \
		R1_VERIFY="$tmp/verify.txt" R1_LIBRARY_ROOT="$tmp/lib" R1_LIBRARY_DB="$tmp/db/library.db" \
		timeout 3 "$bin" >"$tmp/log" 2>&1
}

check() { # name condition...
	local name=$1
	shift
	if "$@"; then
		echo "ok: $name"
	else
		echo "FAIL: $name"
		fail=1
	fi
}

rewritten() { [ "$(stat -c %Y "$1/state")" -gt 946684800 ]; }
same_paths() { [ "$(grep '^path=' "$1/state")" = "$(printf 'path=%s\n' "${paths[@]}")" ]; }

# 1. The order line is read, given to the engine and written back unchanged,
# with the paths and the place.
d=$tmp/with_order
write_state "$d" "$order"
run "$d"
check "start-up line" grep -q '^state: volume=30 queue=6$' "$tmp/log"
check "the state was rewritten" rewritten "$d"
check "the order line is kept" [ "$(grep '^order=' "$d/state")" = "$order" ]
check "the paths are kept" same_paths "$d"
check "the place is kept" grep -qx 'index=2' "$d/state"
if [ $fail -ne 0 ]; then
	cat "$tmp/log"
	cat "$d/state"
fi

# 2. A file from before the order line loads (the seed rebuilds the order),
# and is saved with the order it rebuilt.
d=$tmp/old
write_state "$d" ""
run "$d"
check "an old file loads" grep -q '^state: volume=30 queue=6$' "$tmp/log"
check "the old file's paths are kept" same_paths "$d"
check "an order line is added" grep -qE '^order=[0-5](,[0-5]){5}$' "$d/state"
check "the seed builds another order than case 1's" [ "$(grep '^order=' "$d/state")" != "$order" ]
check "the old file's place is kept" grep -qx 'index=2' "$d/state"

# 3. A queue that plays out goes back to its top: the first in play order
# (position 0: track 4), saved at 0 with its order. Restored on its last track
# (position 5: track 3, book_1.flac) near its end (1.2 s), without repeat, then
# Play on the mini player. The next start comes back paused on the top at 0:00,
# as a paused track does, and Play plays the queue from there, in its order
# (which plays out onto the top again: the engine is restored there at once).
d=$tmp/played_out
write_state "$d" "$order" 3 1200 0
run "$d" 'wait 300' 'tap 432 752' 'wait 1500' 'mini' 'quit'
check "the queue played out" grep -q '^track: 3 ' "$tmp/log"
check "the engine is restored on the top at once" [ "$(grep -o '^track: [0-9]*' "$tmp/log" | tail -1)" = "track: 4" ]
check "the mini player shows a track" [ "$(grep -c '^mini: Not playing$' "$tmp/log")" = 0 ]
check "a played-out queue is saved on its top" grep -qx 'index=4' "$d/state"
check "at its start" grep -qx 'position_ms=0' "$d/state"
check "with its order" [ "$(grep '^order=' "$d/state")" = "$order" ]
ended_title=$(grep '^mini: ' "$tmp/log")
run "$d" 'wait 300' 'mini' 'playing' 'tap 432 752' 'wait 1000' 'quit'
check "the restart is on the top" grep -q '^track: 4 ' "$tmp/log"
check "the mini player shows it after the restart" [ "$(grep '^mini: ' "$tmp/log" | head -1)" = "$ended_title" ]
check "paused there" [ "$(grep '^playing: ' "$tmp/log" | head -1)" = "playing: 0" ]
# (The fixtures are short: the whole queue plays out again within the wait.)
check "Play plays the queue from the top, in its order" \
	[ "$(grep -o '^track: [0-9]*' "$tmp/log" | tr '\n' ' ')" = "track: 4 track: 4 track: 1 track: 5 track: 0 track: 2 track: 3 track: 4 " ]
check "the order is kept" [ "$(grep '^order=' "$d/state")" = "$order" ]
if [ $fail -ne 0 ]; then
	cat "$tmp/log"
	cat "$d/state"
fi

# 3b. Next after the queue played out, in the same run: the engine is on the
# top (restored there at the end), so Next goes to the second in play order
# (track 1), paused, as from any paused top.
d=$tmp/end_next
write_state "$d" "$order" 3 1200 0
run "$d" 'wait 300' 'tap 432 752' 'wait 1500' 'key next down' 'key next up' 'wait 400' 'playing' 'quit'
check "Next after the end: the top, then the second" \
	[ "$(grep -o '^track: [0-9]*' "$tmp/log" | tail -2 | tr '\n' ' ')" = "track: 4 track: 1 " ]
check "Next after the end stays paused" grep -qx 'playing: 0' "$tmp/log"
check "Next after the end is saved" grep -qx 'index=1' "$d/state"
if [ $fail -ne 0 ]; then
	cat "$tmp/log"
	cat "$d/state"
fi

# 4. A track change and a volume change write the place, not the queue: the
# state file is left alone. Killed as a dead battery would (no shutdown save),
# the next start has the new track and volume (the next in play order after
# track 2 is track 3). A clean quit then writes them into the state file.
d=$tmp/place_only
write_state "$d" "$order"
printf '%s\n' 'wait 300' 'key next down' 'key next up' 'key volup down' 'key volup up' 'wait 60000' >"$tmp/verify.txt"
env -u R1_LIBRARY_ROOT SDL_VIDEODRIVER=dummy R1_PCM=null R1_KEYS=/nonexistent R1_STATE_DIR="$d" \
	R1_VERIFY="$tmp/verify.txt" R1_LIBRARY_ROOT="$tmp/lib" R1_LIBRARY_DB="$tmp/db/library.db" \
	timeout -s KILL 3.5 "$bin" >"$tmp/log" 2>&1
not_rewritten() { ! rewritten "$1"; }
check "the state file is left alone" not_rewritten "$d"
check "the place is in the position file" grep -qx 'index=3' "$d/position"
check "with the volume" grep -qx 'volume=31' "$d/position"
run "$d"
check "the next start has the volume" grep -q '^state: volume=31 queue=6$' "$tmp/log"
check "the track is written at the quit" grep -qx 'index=3' "$d/state"
check "the order is kept" [ "$(grep '^order=' "$d/state")" = "$order" ]
if [ $fail -ne 0 ]; then
	cat "$tmp/log"
	cat "$d/state"
fi

exit $fail
