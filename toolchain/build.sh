#!/usr/bin/env bash
# Build the r1player cross toolchain (mipsel-r1-linux-gnu) with crosstool-ng in
# Docker. Installs into ~/x-tools/mipsel-r1-linux-gnu. Downloads and the build
# directory are cached in ~/.cache/r1player-ctng so a failed build resumes
# without re-downloading.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
target=mipsel-r1-linux-gnu
prefix=$HOME/x-tools
cache=$HOME/.cache/r1player-ctng
gcc_bin=$prefix/$target/bin/$target-gcc

if [ -x "$gcc_bin" ]; then
	echo "toolchain already built: $gcc_bin"
	exit 0
fi

mkdir -p "$prefix" "$cache/src" "$cache/work"

echo "building the crosstool-ng image..."
docker build -q -t r1player-ctng --build-arg UID="$(id -u)" --build-arg GID="$(id -g)" "$here" >/dev/null

echo "building the toolchain (30-90 minutes)..."
docker run --rm \
	-v "$here":/src:ro \
	-v "$prefix":/x-tools \
	-v "$cache/src":/home/builder/src \
	-v "$cache/work":/work \
	r1player-ctng bash -c '
		set -e
		ct-ng defconfig DEFCONFIG=/src/r1.defconfig
		# defconfig silently drops symbols it does not know: check what it resolved.
		for want in CT_GLIBC_VERSION=\"2.19\" CT_GCC_VERSION=\"7.5.0\" CT_ARCH_ARCH=\"mips32r2\" \
				CT_ARCH_ENDIAN=\"little\" CT_ARCH_FLOAT=\"hard\" CT_TARGET_VENDOR=\"r1\" \
				CT_GLIBC_MIN_KERNEL=\"3.10\"; do
			grep -qx "$want" .config || { echo "config check failed: $want" >&2; exit 1; }
		done
		ct-ng build
	'

"$gcc_bin" --version | head -1
