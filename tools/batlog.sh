#!/bin/sh
# Battery logger for the r1player / stock comparison. Runs on the device
# under busybox sh, started detached:  setsid nohup sh batlog.sh /data/bat.log &
# Appends "<epoch> <capacity> <voltage_uV> <status> <usb_online> <ac_online>"
# every BATLOG_PERIOD seconds (default 60). The wall clock runs on across a
# suspend, so a night shows as a gap between two lines.
# BATLOG_PS overrides the power_supply root (for tests).

out=${1:?usage: batlog.sh <out-file>}
ps=${BATLOG_PS:-/sys/class/power_supply}
period=${BATLOG_PERIOD:-60}

# rd FILE: first line of FILE, or "?" if unreadable.
rd() {
    v=$(cat "$1" 2>/dev/null) || v=
    printf '%s' "${v:-?}"
}

while :; do
    printf '%s %s %s %s %s %s\n' \
        "$(date +%s)" \
        "$(rd "$ps/battery/capacity")" \
        "$(rd "$ps/battery/voltage_now")" \
        "$(rd "$ps/battery/status")" \
        "$(rd "$ps/usb/online")" \
        "$(rd "$ps/ac/online")" >>"$out"
    sleep "$period"
done
