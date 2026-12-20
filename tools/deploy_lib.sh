#!/usr/bin/env bash
# Quoting helpers for tools/deploy.sh (sourced; also tested on their own).

# Prints $1 as one word for a POSIX shell: wrapped in single quotes, with each
# embedded single quote written as '\'' (close, escaped quote, reopen).
shquote() {
	local s=$1
	printf "'%s'" "${s//\'/\'\\\'\'}"
}

# Prints the command line for the device's shell (busybox sh):
#   R1_A='..' R1_B='..' '/tmp/<name>' 'arg1' 'arg2' ...
# Every exported R1_* variable of this shell is forwarded, and every word is
# quoted, so values and arguments with spaces or quotes arrive unchanged.
# usage: remote_command <name> [args...]
remote_command() {
	remote_env
	remote_argv "$@"
}

# The same, started in its own session with nohup, its output to
# /data/koto/koto.log, and not waited for (it survives the cable
# leaving):
#   <move> mkdir -p /data/koto && cd / && { R1_A='..' setsid nohup '/tmp/<name>' 'arg1' ... >LOG 2>&1 </dev/null & }; sleep 2; pidof ...
# <move> is the rename's first-start move of /data/r1player to /data/koto (a link left at the old
# name), as koto.sh and koto do it: the mkdir must not come first, or the move would find /data/koto
# in its way.
# (only the program goes to the background: a backgrounded list would keep
# adb's output open until it ends; the shell stays 2 s so the program is past
# its start when the shell exits, then reports whether it runs)
# usage: remote_detached <name> [args...]
remote_detached() {
	local name=$1
	printf '%s' 'if [ -d /data/r1player ] && [ ! -L /data/r1player ]; then rmdir /data/koto 2>/dev/null; '
	printf '%s' 'if [ ! -e /data/koto ] && mv /data/r1player /data/koto; then ln -s koto /data/r1player; fi; fi; '
	printf 'mkdir -p /data/koto && cd / && { '
	remote_env
	printf 'setsid nohup '
	remote_argv "$@"
	printf ' > /data/koto/koto.log 2>&1 < /dev/null & }; sleep 2; '
	printf 'if pidof %s >/dev/null; then echo "%s running"; else echo "%s NOT running"; exit 1; fi' \
		"$(shquote "$name")" "$name" "$name"
}

# R1_A='..' R1_B='..' followed by a space, for every exported R1_* variable.
remote_env() {
	local var out=""
	while IFS= read -r var; do
		out+="$var=$(shquote "${!var}") "
	done < <(compgen -e R1_ | sort)
	printf '%s' "$out"
}

# '/tmp/<name>' 'arg1' ...
# usage: remote_argv <name> [args...]
remote_argv() {
	local name=$1 out
	shift
	out=$(shquote "/tmp/$name")
	local arg
	for arg in "$@"; do
		out+=" $(shquote "$arg")"
	done
	printf '%s' "$out"
}
