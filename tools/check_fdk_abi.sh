#!/usr/bin/env bash
# check_fdk_abi.sh <stock.so> <new.so>: the rebuilt libfdk-aac must define every
# symbol (with its version) the stock one does, under the same SONAME.
set -euo pipefail
[ $# -eq 2 ] || { echo "usage: $0 <stock.so> <new.so>" >&2; exit 2; }
cross=${CROSS:-$HOME/x-tools/mipsel-r1-linux-gnu/bin/mipsel-r1-linux-gnu-}
readelf=${cross}readelf

# Defined dynamic functions and objects, sorted (the linker-made _gp_disp is ABS).
defined() {
	"$readelf" --dyn-syms -W "$1" | awk 'NR > 3 && ($4 == "FUNC" || $4 == "OBJECT") && $7 != "UND" && $7 != "ABS" { print $8 }' | sort -u
}
soname() { "$readelf" -d "$1" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p'; }

if [ "$(soname "$1")" != "$(soname "$2")" ]; then
	echo "fdk abi: SONAME differs: '$(soname "$1")' vs '$(soname "$2")'" >&2
	exit 1
fi
stock=$(defined "$1")
[ -n "$stock" ] || { echo "fdk abi: no symbols found in $1" >&2; exit 1; }
missing=$(comm -23 <(echo "$stock") <(defined "$2"))
if [ -n "$missing" ]; then
	echo "fdk abi: missing from $2:" >&2
	echo "$missing" >&2
	exit 1
fi
echo "fdk abi: ok ($(echo "$stock" | wc -l) symbols)"
