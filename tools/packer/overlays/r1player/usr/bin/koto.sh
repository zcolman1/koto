#!/bin/sh
# Start koto (the player, /usr/bin/koto); when it cannot run, start the stock player instead.
#
# For users (the README's words):
#   If koto fails to start three times in a row, the R1 starts the stock player (restarting first
#   when koto has already run since it was switched on), once; the next boot tries koto again.
#   If koto hangs while it starts, hold the power key until the R1 turns off; do that three times
#   while koto starts, and the next start is the stock player's.
# A start fails when koto crashes or hangs, or the R1 resets or is switched off, before koto has
# been awake for 60 to 90 s after its first frame. Time in standby does not count: a standby within
# that time, then a flat battery or a forced power off, is a failed start. Three crashes within ten
# minutes of each other, at any time, also bring up stock.
#
# Its files, in the state folder unless said:
#   starts      koto's starts not yet seen healthy: one more before each start. koto deletes it
#               60 to 90 s after its first frame, or at a power off asked of it (alive.c). At 3,
#               stock runs instead and the count goes.
#   alive       (R1SH_ALIVE, on tmpfs) koto's heartbeat: a count it rewrites in place every 30 s,
#               going on across its re-executes and its restarts (kept: it never needs new room
#               on a full /tmp). After a start it may stand still for R1SH_GRACE checks (10: five
#               minutes of start-up, a library migration say) until it has moved twice (koto's
#               first beat, then its main loop's); after that 3 checks in a row (R1SH_BEAT s
#               apart: 90 s) the same is a hang: koto is killed, a crash. Only checks count, never
#               clock times: a suspend freezes both.
#   boot-stock  present: delete it, run stock once (Settings > Restart into stock)
#   stopping    (R1SH_STOPPING, on tmpfs) koto wrote it before a power off, a reboot or an
#               update: its end is the shutdown's, so the script ends too, counting nothing.
#               A SIGTERM to the script (init's shutdown, adb reboot) is the same: the count goes
#               back at once (init kills everything a second later), and koto gets the signal.
# The crash times (R1SH_CRASH_WINDOW s) are kept in this shell only. A state folder that cannot be
# written (a failed or full /data) runs stock at once; a log that cannot be opened is /dev/null.
# The i2c calls before stock are not bounded: the stock busybox has no timeout applet.
# Before stock, Bluetooth as koto left it is stopped (at most 3 s), then stock's own start-up
# (R1SH_STOCK_BT, stock's S80_bt_init, kept by the image) runs in the background, detached: never
# waited for, so nothing of it can hold stock up. Without it stock runs with no Bluetooth.
# Stock started in a boot where koto has run does not draw (koto's last frame stays on the screen),
# so once koto has run in this boot (started from this script, or its heartbeat file exists) stock
# comes by a reboot: boot-stock written (when /data takes it: if not, the boot finds /data
# unwritable and runs stock at once), then init's reboot (rcK first), R1SH_REBOOT_WAIT s for it
# (60), then a forced one and as long again, then stock here as a last resort. A boot's own
# decision for stock never reboots, so nothing can loop: three crashes, one reboot, stock; the boot
# after that starts koto again.
# A missing or unreadable count is 0. R1SH_ONCE=1: one start (tests).

state=${R1SH_STATE:-/data/koto}
old=${R1SH_OLD_STATE:-/data/r1player}
player=${R1SH_PLAYER:-/usr/bin/koto}
stock=${R1SH_STOCK:-/usr/bin/hiby_player.sh}
stock_bt=${R1SH_STOCK_BT:-/usr/libexec/koto/stock-bt-init}
rfkill=${R1SH_RFKILL:-/sys/class/rfkill/rfkill0/state}
killall=${R1SH_KILLALL:-killall} # the tests' fakes: never the host's own processes
pidof=${R1SH_PIDOF:-pidof}
reboot=${R1SH_REBOOT:-reboot}
reboot_wait=${R1SH_REBOOT_WAIT:-60}
stopping=${R1SH_STOPPING:-/tmp/koto-stopping}
alive=${R1SH_ALIVE:-/tmp/koto-alive}
beat=${R1SH_BEAT:-30}
grace=${R1SH_GRACE:-10}
crash_window=${R1SH_CRASH_WINDOW:-600}
starts=$state/starts
log=$state/koto.log
PATH=$PATH:/usr/sbin:/sbin # i2cget and i2cset (busybox's), whatever init gave

# The rename from r1player: the first start moves its folder (settings, places, Wi-Fi, Spotify) here
# and leaves a link at the old name, for builds that still use it. An empty folder here is only in
# the way; one holding anything is kept, and the old folder with it (koto does the same: fsutil.c).
if [ -d "$old" ] && [ ! -L "$old" ]; then
	rmdir "$state" 2>/dev/null
	if [ ! -e "$state" ] && [ ! -L "$state" ] && mv "$old" "$state"; then
		ln -s "${state##*/}" "$old"
		sync
	fi
fi

mkdir -p "$state" 2>/dev/null
rm -f "$stopping" "$state/crashes" 2>/dev/null # crashes: the count of the builds before this one

# koto leaves the codec driver's register table muted with the amp off (output_alsa.c); stock
# needs it as the driver loaded it. Only the table changes: no stream runs when this is called.
stock_table() {
	regs=/sys/bus/i2c/devices/3-0030/write_reg_val
	[ -w "$regs" ] || return 0
	echo "20000 ae" >"$regs"
	echo "90003 90" >"$regs"
	echo "70002 a0" >"$regs"
}

# koto holds charging off for the USB DAC and the charge limit, and the AXP2101 keeps that through
# a crash or a forced power off: the charge bit back on for stock, as charger.c sets it (REG 0x18
# bit 1, read-modify-write, on i2c bus 0 at 0x34, which a driver owns: -f).
charge_on() {
	v=$(i2cget -f -y 0 0x34 0x18 2>/dev/null) || return 0
	case $v in
	0x[0-9a-fA-F][0-9a-fA-F]) ;;
	*) return 0 ;;
	esac
	[ $((v & 2)) -ne 0 ] || i2cset -f -y 0 0x34 0x18 "$(printf '0x%02x' $((v | 2)))" 2>/dev/null
}

# Bluetooth as koto (btstack.c) or a crash of it left it: the daemons stock's bt_init starts are
# stopped (TERM, up to 3 s, then KILL) and the radio powered off, so that bt_init's power on
# resets the chip for its firmware load. The names are stock bt_suspend's and bt_done's; hciattach is
# the newer R1s' (AIC8800D40), whose Bluetooth power is rfkill0 too.
bt_names="bluealsa bluetoothd bt-agent brcm_patchram_plus hciattach dbus-daemon"
stop_bt() {
	for p in $bt_names; do "$killall" "$p" >/dev/null 2>&1; done
	i=0
	# shellcheck disable=SC2086 # one word per name
	while [ $i -lt 30 ] && "$pidof" $bt_names >/dev/null 2>&1; do
		sleep 0.1
		i=$((i + 1))
	done
	[ $i -lt 30 ] || for p in $bt_names; do "$killall" -KILL "$p" >/dev/null 2>&1; done
	[ -w "$rfkill" ] && (echo 0 >"$rfkill") 2>/dev/null
}

# Stock's Bluetooth start-up, in its own session, its output to /dev/null (bt_init prints the
# radio's address): the radio off for a second first, as stock's bt_suspend leaves it.
start_stock_bt() {
	if [ ! -x "$stock_bt" ]; then
		(echo "koto.sh: no $stock_bt; the stock player starts without Bluetooth" >>"$log") 2>/dev/null
		return 0
	fi
	# shellcheck disable=SC2016 # $0 is the inner shell's
	(setsid sh -c 'sleep 1; exec "$0" start' "$stock_bt" </dev/null >/dev/null 2>&1 &)
}

# Up to $reboot_wait s for the reboot; its TERM (S92's stop, or init's) ends the script.
wait_down() {
	i=0
	while [ $i -lt "$reboot_wait" ] && [ -z "$stop" ]; do
		sleep 1
		i=$((i + 1))
	done
	[ -z "$stop" ] || exit 0
}

# koto has run in this boot: stock at the next boot ($1: why, for the log). Returns only when neither
# reboot came (init stuck): the caller then starts stock here.
reboot_into_stock() {
	(echo "koto.sh: $1; restarting into the stock player" >>"$log") 2>/dev/null
	(: >"$state/boot-stock") 2>/dev/null || (echo "koto.sh: cannot write boot-stock" >>"$log") 2>/dev/null
	rm -f "$starts" 2>/dev/null # the boot after stock's tries koto again
	sync
	"$reboot" >/dev/null 2>&1
	wait_down
	(echo "koto.sh: no reboot after $reboot_wait s; forcing one" >>"$log") 2>/dev/null
	sync
	"$reboot" -f >/dev/null 2>&1
	wait_down
	(echo "koto.sh: no reboot; starting the stock player in this boot" >>"$log") 2>/dev/null
	rm -f "$state/boot-stock" 2>/dev/null
}

run_stock() {
	if [ -n "$ran" ]; then
		reboot_into_stock "$1"
	else
		(echo "koto.sh: $1; starting the stock player" >>"$log") 2>/dev/null
	fi
	rm -f "$starts" 2>/dev/null # the next boot tries koto again
	sync
	charge_on
	stock_table
	stop_bt
	start_stock_bt
	exec "$stock"
}

read_starts() {
	n=$(cat "$starts" 2>/dev/null)
	case $n in
	'' | *[!0-9]*) n=0 ;;
	esac
}

# Writes the count and reads it back: false when the state folder cannot keep it.
put_starts() {
	(echo "$1" >"$starts") 2>/dev/null && [ "$(cat "$starts" 2>/dev/null)" = "$1" ]
}

# In the background, from the count before the start ($1): a heartbeat that stays the same over 3
# checks while koto runs is a hang (over $grace until it has moved twice).
watchdog() {
	last=$1
	moves=0
	same=0
	while sleep "$beat"; do
		if [ -f "$stopping" ]; then # a shutdown may take its time (and a failed one goes on)
			same=0
			continue
		fi
		now=$(cat "$alive" 2>/dev/null)
		if [ "$now" != "$last" ]; then
			last=$now
			moves=$((moves + 1))
			same=0
			continue
		fi
		same=$((same + 1))
		limit=3
		[ "$moves" -lt 2 ] && limit=$grace
		if [ "$same" -ge "$limit" ] && [ ! -f "$stopping" ]; then
			echo "koto.sh: koto's heartbeat stopped at '$now'; killing it" >>"$out"
			kill -KILL "$pid"
			return
		fi
	done
}

# This start did not fail (a shutdown ended it): the count back to what it was before it.
uncount() {
	[ -n "$before" ] || return 0
	read_starts
	[ "$n" -eq $((before + 1)) ] && put_starts "$before"
}

on_stop() {
	stop=1
	uncount
	[ -n "$pid" ] && kill -TERM "$pid" 2>/dev/null
}

stop=
pid=
before=
ran= # koto has run in this boot
[ -e "$alive" ] && ran=1
trap on_stop TERM INT
c1= # the uptimes of the last crash and the one before it
c2=

while [ -z "$stop" ]; do
	if [ -f "$state/boot-stock" ]; then
		rm -f "$state/boot-stock"
		run_stock "boot-stock (Restart into stock player)"
	fi

	read_starts
	[ "$n" -ge 3 ] && run_stock "three failed starts"
	before=$n
	if ! put_starts $((n + 1)); then
		rm -f "$log.1" 2>/dev/null # a full /data: the old log's room, then once more
		put_starts $((n + 1)) || run_stock "the state folder cannot be written"
	fi

	size=0
	[ -f "$log" ] && size=$(wc -c <"$log")
	if [ "${size:-0}" -gt 262144 ]; then
		mv -f "$log" "$log.1"
	fi
	out=$log
	(: >>"$log") 2>/dev/null || out=/dev/null

	base=$(cat "$alive" 2>/dev/null)
	[ -n "$stop" ] && exit 0 # a shutdown began meanwhile (on_stop put the count back)
	"$player" >>"$out" 2>&1 &
	pid=$!
	ran=1
	watchdog "$base" </dev/null >/dev/null 2>&1 &
	dog=$!
	wait "$pid"
	while [ -n "$stop" ] && kill -0 "$pid" 2>/dev/null; do wait "$pid"; done
	pid=
	kill "$dog" 2>/dev/null

	# A shutdown ended it: not a failed start, and nothing more to start in this boot.
	if [ -n "$stop" ] || [ -f "$stopping" ]; then
		uncount
		exit 0
	fi

	now=$(cut -d. -f1 /proc/uptime 2>/dev/null)
	now=${now:-0}
	if [ -n "$c2" ] && [ $((now - c2)) -lt "$crash_window" ]; then
		run_stock "three crashes within $crash_window s"
	fi
	c2=$c1
	c1=$now

	[ -n "$R1SH_ONCE" ] && exit 0
	sleep 1
done
exit 0
