#!/usr/bin/env bash
# Fail if an ELF binary needs a glibc symbol version newer than the device has.
# Usage: tools/check_glibc.sh <elf> <max version, e.g. 2.22>
# Uses $READELF when set (the cross readelf), else readelf.
set -euo pipefail

if [ $# -ne 2 ]; then
	echo "usage: $0 <elf> <max glibc version>" >&2
	exit 2
fi
elf=$1
max=$2
readelf_bin=${READELF:-readelf}

if [ ! -f "$elf" ]; then
	echo "FAIL: $elf: no such file" >&2
	exit 2
fi
# readelf on its own, so a missing readelf or a non-ELF input fails the check
# instead of looking like a binary with no versioned symbols.
if ! dynsyms=$("$readelf_bin" --dyn-syms -W "$elf" 2>&1); then
	echo "FAIL: $readelf_bin could not read $elf: $dynsyms" >&2
	exit 2
fi
if ! "$readelf_bin" -h "$elf" >/dev/null 2>&1; then
	echo "FAIL: $elf is not an ELF file" >&2
	exit 2
fi

# Undefined dynamic symbols carry their version as name@GLIBC_x.y.
syms=$(grep -oE '[^ ]+@GLIBC_[0-9]+(\.[0-9]+)*' <<< "$dynsyms" | sort -u || true)

newest=0
bad=()
while IFS= read -r sym; do
	[ -n "$sym" ] || continue
	ver=${sym##*@GLIBC_}
	if [ "$(printf '%s\n%s\n' "$ver" "$newest" | sort -V | tail -1)" = "$ver" ]; then
		newest=$ver
	fi
	if [ "$(printf '%s\n%s\n' "$ver" "$max" | sort -V | tail -1)" != "$max" ]; then
		bad+=("$sym")
	fi
done <<< "$syms"

if [ ${#bad[@]} -gt 0 ]; then
	echo "FAIL: $elf needs glibc newer than $max:" >&2
	printf '  %s\n' "${bad[@]}" >&2
	exit 1
fi
echo "ok: $elf needs at most GLIBC_$newest (limit $max)"
