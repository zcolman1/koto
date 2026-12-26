#!/usr/bin/env bash
# Run a binary on the R1 over ADB in place of the stock player.
#   tools/deploy.sh <binary> [args...]   push to /tmp, stop the stock player, run
#   tools/deploy.sh --detach <binary> [args...]
#                                        the same, but started with setsid nohup, its
#                                        output to /data/koto/koto.log, and
#                                        not waited for: it survives the cable leaving
#                                        (a suspend test); read the log over ADB after
#   tools/deploy.sh --restore            reboot the R1: the player its image has starts again
#
# The stock start script (/usr/bin/hiby_player.sh) runs `sleep 1; reboot` as
# soon as hiby_player exits, so the script itself is killed first, and only
# then the player.
#
# Every R1_* variable in the host environment (R1_PCM, R1_KEYS, ...) is
# forwarded to the binary, and every argument is quoted for the device shell,
# so paths with spaces survive.
set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=/dev/null  # checked on its own: shellcheck tools/deploy_lib.sh
. "$here/deploy_lib.sh"

say() { echo "deploy: $*"; }

# The device-shell wait (up to 5 s) for every named program to exit after its SIGTERM, before a
# kill -9: koto in USB DAC mode tears its gadget down as it exits (adbd held stopped for part
# of it, slowed by the audio driver's interrupts), and a kill -9 there leaves ADB stopped.
# usage: exit_wait <name>...  (names already quoted for the device shell)
exit_wait() {
	printf 'i=0; while [ $i -lt 5 ] && pidof %s >/dev/null; do sleep 1; i=$((i+1)); done' "$*"
}

usage() {
	echo "usage: $0 [--detach] <binary> [args...] | --restore" >&2
	exit 2
}

[ $# -ge 1 ] || usage
detach=false
if [ "$1" = "--detach" ]; then
	detach=true
	shift
	[ $# -ge 1 ] || usage
fi

# Looked for before anything on the R1 is stopped: a wrong path would leave it with no player running.
if [ "$1" != "--restore" ] && [ ! -f "$1" ]; then
	echo "deploy: no such file: $1" >&2
	exit 2
fi

say "waiting for the device"
adb wait-for-device

if [ "$1" = "--restore" ]; then
	say "rebooting the device"
	adb shell reboot
	exit 0
fi

binary=$1
shift
name=$(basename "$binary")

say "stopping the start scripts (koto.sh, or r1player.sh before the rename, would restart the player; hiby_player.sh would reboot)"
# shellcheck disable=SC2016  # expanded on the device, not here
adb shell 'for p in $(ps | grep -E "[k]oto.sh|[r]1player.sh|[h]iby_player.sh" | awk "{print \$1}"); do kill $p; done'

# A copy left running by an earlier deploy would share the framebuffer, the
# input devices and the sound card with the new one.
say "stopping any running $name"
adb shell "killall $(shquote "$name") 2>/dev/null; $(exit_wait "$(shquote "$name")"); killall -9 $(shquote "$name") 2>/dev/null; true"
# One stopped in USB DAC mode puts adb_demo back as it goes: adb drops for a moment.
sleep 2
adb wait-for-device

say "pushing $binary to /tmp/$name"
adb push "$binary" "/tmp/$name" >/dev/null

# The installed player is /usr/bin/koto; images from before the rename have /usr/bin/r1player.
say "stopping koto, r1player and hiby_player"
adb shell "killall koto 2>/dev/null; killall r1player 2>/dev/null; killall hiby_player 2>/dev/null; $(exit_wait koto r1player hiby_player); killall -9 koto 2>/dev/null; killall -9 r1player 2>/dev/null; killall -9 hiby_player 2>/dev/null; true"

if $detach; then
	remote=$(remote_detached "$name" "$@")
	say "starting $remote"
else
	remote=$(remote_command "$name" "$@")
	say "running $remote"
fi
adb shell "chmod +x $(shquote "/tmp/$name") && $remote"
