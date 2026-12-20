#!/usr/bin/env bash
# Populate build/sysroot/usr for the R1 cross build:
#   - alsa-lib, cross-built (headers + libasound.so);
#   - libogg, opus and opusfile, cross-built static (libopus in fixed point: the
#     R1's FPU is slow), linked into the player;
#   - the fdk-aac 2.0.1 decoder headers (and the encoder's, for aacprobe), from the upstream source tarball;
#   - libfdk-aac.so.2.0.1, rebuilt from the same source with the MIPS clz
#     (tools/patches/fdk-aac-2.0.1-clz.patch); it replaces the stock file in our
#     image. The stock one goes to build/fdk-stock for A/B comparison;
#   - libdbus-1.so.3.19.11 (dbus 1.12.16), taken from the stock firmware image
#     (R1_STOCK_UPT, default ../r1-2.0.upt) to link against. The device already has
#     it: it is never copied into our image. libdbus's headers are vendored in
#     third_party/dbus.
# Downloads are cached in ~/.cache/r1player-sysroot and checked against
# tools/sysroot.sha256 (each archive's line is recorded on its first download).
# Each step does nothing if its output is already there.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
target=mipsel-r1-linux-gnu
cross=${CROSS:-$HOME/x-tools/$target/bin/$target-}
cache=$HOME/.cache/r1player-sysroot
prefix=$root/build/sysroot/usr
sumfile=$here/sysroot.sha256
stock=${R1_STOCK_UPT:-$(dirname "$root")/r1-2.0.upt}

# fetch <url> <archive>: download to the cache unless already there.
fetch() {
	if [ ! -f "$2" ]; then
		echo "downloading $(basename "$2")..."
		curl -fsSL --retry 3 -o "$2.part" "$1"
		mv "$2.part" "$2"
	fi
}

# verify <archive>: check its sha256 against sysroot.sha256, recording it
# there if the archive has no line yet.
verify() {
	local name sum pinned
	name=$(basename "$1")
	sum=$(sha256sum "$1" | cut -d' ' -f1)
	pinned=$(awk -v n="$name" '$2 == n { print $1 }' "$sumfile" 2>/dev/null || true)
	if [ -z "$pinned" ]; then
		echo "$sum  $name" >>"$sumfile"
		echo "recorded $name in $sumfile (commit it)"
	elif [ "$pinned" != "$sum" ]; then
		echo "sha256 mismatch for $1" >&2
		exit 1
	fi
}

mkdir -p "$cache" "$prefix/include" "$prefix/lib"

# --- alsa-lib ----------------------------------------------------------------
alsa_ver=1.2.1.2
if [ -e "$prefix/lib/libasound.so.2" ] && [ -d "$prefix/include/alsa" ]; then
	echo "alsa-lib already built"
else
	archive=$cache/alsa-lib-$alsa_ver.tar.bz2
	fetch "https://www.alsa-project.org/files/pub/lib/alsa-lib-$alsa_ver.tar.bz2" "$archive"
	verify "$archive"
	work=$root/build/sysroot-work
	rm -rf "$work"
	mkdir -p "$work"
	tar -xjf "$archive" -C "$work"

	echo "building alsa-lib $alsa_ver..."
	(
		cd "$work/alsa-lib-$alsa_ver"
		./configure --host=$target --prefix=/usr \
			--disable-python --disable-alisp --disable-topology --disable-ucm \
			--with-versioned=no \
			CC="${cross}gcc" AR="${cross}ar" RANLIB="${cross}ranlib" STRIP="${cross}strip" \
			CFLAGS="-march=mips32r2 -O2" >"$work/configure.log" 2>&1 ||
			{ tail -30 "$work/configure.log" >&2; exit 1; }
		make -j"$(nproc)" >"$work/make.log" 2>&1 || { tail -30 "$work/make.log" >&2; exit 1; }
		make install DESTDIR="$root/build/sysroot" >"$work/install.log" 2>&1
	)
	rm -rf "$work"
fi

# --- libogg, opus, opusfile (static) -------------------------------------------
# build_static <name> <version> <url> <installed .a> [configure args...]: fetch,
# verify, configure for the R1, install into the sysroot. Does nothing if the
# .a is there. They are built in order: each finds the previous one's .pc file.
build_static() {
	local name=$1 ver=$2 url=$3 lib=$4
	shift 4
	if [ -f "$prefix/lib/$lib" ]; then
		echo "$name already built"
		return
	fi
	local archive work
	archive=$cache/$(basename "$url")
	fetch "$url" "$archive"
	verify "$archive"
	work=$root/build/sysroot-work
	rm -rf "$work"
	mkdir -p "$work"
	tar -xf "$archive" -C "$work"
	echo "building $name $ver..."
	(
		cd "$work/$name-$ver"
		PKG_CONFIG_LIBDIR=$prefix/lib/pkgconfig PKG_CONFIG_SYSROOT_DIR=$root/build/sysroot \
			./configure --host=$target --prefix=/usr --disable-shared --enable-static "$@" \
			CC="${cross}gcc" AR="${cross}ar" RANLIB="${cross}ranlib" STRIP="${cross}strip" \
			CFLAGS="-march=mips32r2 -O2" >"$work/configure.log" 2>&1 ||
			{ tail -30 "$work/configure.log" >&2; exit 1; }
		make -j"$(nproc)" >"$work/make.log" 2>&1 || { tail -30 "$work/make.log" >&2; exit 1; }
		make install DESTDIR="$root/build/sysroot" >"$work/install.log" 2>&1
	)
	rm -rf "$work"
}

xiph=https://downloads.xiph.org/releases
build_static libogg 1.3.6 "$xiph/ogg/libogg-1.3.6.tar.xz" libogg.a
# Fixed point: libopus's float path costs about 33 cycles per multiply-add here.
build_static opus 1.6.1 "$xiph/opus/opus-1.6.1.tar.gz" libopus.a \
	--enable-fixed-point --disable-extra-programs --disable-doc
build_static opusfile 0.12 "$xiph/opus/opusfile-0.12.tar.gz" libopusfile.a \
	--enable-fixed-point --disable-float --disable-http --disable-examples --disable-doc

# --- fdk-aac 2.0.1 headers (the stock library's version) ----------------------
fdk_ver=2.0.1
fdk_inc=$prefix/include/fdk-aac
fdk_headers=(libAACdec/include/aacdecoder_lib.h libSYS/include/FDK_audio.h libSYS/include/genericStds.h
	libSYS/include/machine_type.h libSYS/include/syslib_channelMapDescr.h libAACenc/include/aacenc_lib.h)
if [ -f "$fdk_inc/aacdecoder_lib.h" ] && [ -f "$fdk_inc/syslib_channelMapDescr.h" ] && [ -f "$fdk_inc/aacenc_lib.h" ]; then
	echo "fdk-aac headers already installed"
else
	archive=$cache/fdk-aac-$fdk_ver.tar.gz
	fetch "https://github.com/mstorsjo/fdk-aac/archive/refs/tags/v$fdk_ver.tar.gz" "$archive"
	verify "$archive"
	work=$root/build/sysroot-work
	rm -rf "$work"
	mkdir -p "$work"
	tar -xzf "$archive" -C "$work" "${fdk_headers[@]/#/fdk-aac-$fdk_ver/}"
	mkdir -p "$fdk_inc"
	for h in "${fdk_headers[@]}"; do
		install -m 644 "$work/fdk-aac-$fdk_ver/$h" "$fdk_inc/"
	done
	rm -rf "$work"
fi

# --- stock libraries, from the stock image ------------------------------------
# file:soname:directory. libdbus is on the device already: it is never copied into
# our image. The stock fdk-aac is kept apart from the rebuilt one in the sysroot.
fdk_stock=$root/build/fdk-stock
stock_libs=(libfdk-aac.so.$fdk_ver:libfdk-aac.so.2:$fdk_stock libdbus-1.so.3.19.11:libdbus-1.so.3:$prefix/lib)
missing=()
for entry in "${stock_libs[@]}"; do
	lib=${entry%%:*} rest=${entry#*:} soname=${rest%%:*} dir=${rest#*:}
	if [ -f "$dir/$lib" ] && [ -L "$dir/$soname" ] && [ -L "$dir/${soname%%.so*}.so" ]; then
		echo "$lib already extracted"
	else
		missing+=("$entry")
	fi
done
if [ ${#missing[@]} -gt 0 ]; then
	if [ ! -f "$stock" ]; then
		echo "stock firmware image not found: $stock (set R1_STOCK_UPT)" >&2
		exit 1
	fi
	work=$root/build/sysroot-work
	rm -rf "$work"
	mkdir -p "$work"
	echo "unpacking $stock..."
	python3 -I - "$here/packer" "$stock" "$work" <<'PY'
import sys
from pathlib import Path

sys.path.insert(0, sys.argv[1])
import upt  # noqa: E402

stock, work = sys.argv[2], Path(sys.argv[3])
try:
    upt.require_tools(["7z", "unsquashfs"])
    ota = upt.unpack_upt(stock, work / "iso")
    errors = upt.verify_ota_dir(ota)
    if errors:
        raise upt.PackError("stock image fails verification: " + "; ".join(errors))
    upt.join_chunks(ota, "rootfs.squashfs", work / "rootfs.sqsh")
except upt.PackError as e:
    sys.exit(f"sysroot: {e}")
PY
	for entry in "${missing[@]}"; do
		lib=${entry%%:*} rest=${entry#*:} soname=${rest%%:*} dir=${rest#*:}
		echo "extracting $lib..."
		unsquashfs -q -n -match -d "$work/root" "$work/rootfs.sqsh" "usr/lib/$lib" >/dev/null
		got=$("${cross}readelf" -d "$work/root/usr/lib/$lib" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')
		if [ "$got" != "$soname" ]; then
			echo "unexpected soname in the stock $lib: '$got'" >&2
			exit 1
		fi
		mkdir -p "$dir"
		install -m 755 "$work/root/usr/lib/$lib" "$dir/$lib"
		ln -sfn "$lib" "$dir/$soname"
		ln -sfn "$lib" "$dir/${soname%%.so*}.so"
		rm -rf "$work/root"
	done
	rm -rf "$work"
fi

# --- fdk-aac 2.0.1 with the MIPS clz -------------------------------------------
# The stock build never uses clz (libFDK/include/mips/clz_mips.h guards GCC 2/3
# only). Same version and soname, built from source with that header fixed; it is
# the library we link against and ship over the stock file. The stamp decides, so
# a sysroot holding the stock file gets it replaced.
fdk_stamp=$prefix/lib/.fdk-aac-$fdk_ver-clz
if [ -f "$fdk_stamp" ] && [ -f "$prefix/lib/libfdk-aac.so.$fdk_ver" ]; then
	echo "fdk-aac $fdk_ver (clz) already built"
else
	archive=$cache/fdk-aac-$fdk_ver.tar.gz
	fetch "https://github.com/mstorsjo/fdk-aac/archive/refs/tags/v$fdk_ver.tar.gz" "$archive"
	verify "$archive"
	work=$root/build/sysroot-work
	rm -rf "$work"
	mkdir -p "$work"
	tar -xzf "$archive" -C "$work"
	echo "building fdk-aac $fdk_ver (clz)..."
	(
		cd "$work/fdk-aac-$fdk_ver"
		patch -p1 -s <"$here/patches/fdk-aac-$fdk_ver-clz.patch"
		{ autoreconf -fi &&
			./configure --host=$target --prefix=/usr --enable-shared --disable-static \
				CC="${cross}gcc" CXX="${cross}g++" AR="${cross}ar" RANLIB="${cross}ranlib" \
				STRIP="${cross}strip" CFLAGS="-march=mips32r2 -O2" CXXFLAGS="-march=mips32r2 -O2"; } \
			>"$work/configure.log" 2>&1 || { tail -30 "$work/configure.log" >&2; exit 1; }
		make -j"$(nproc)" >"$work/make.log" 2>&1 || { tail -30 "$work/make.log" >&2; exit 1; }
		make install DESTDIR="$work/inst" >"$work/install.log" 2>&1
	)
	got=$("${cross}readelf" -d "$work/inst/usr/lib/libfdk-aac.so.$fdk_ver" | sed -n 's/.*(SONAME).*\[\(.*\)\]/\1/p')
	if [ "$got" != "libfdk-aac.so.2" ]; then
		echo "unexpected soname in the rebuilt fdk-aac: '$got'" >&2
		exit 1
	fi
	"${cross}strip" --strip-unneeded "$work/inst/usr/lib/libfdk-aac.so.$fdk_ver"
	install -m 755 "$work/inst/usr/lib/libfdk-aac.so.$fdk_ver" "$prefix/lib/libfdk-aac.so.$fdk_ver"
	ln -sfn "libfdk-aac.so.$fdk_ver" "$prefix/lib/libfdk-aac.so.2"
	ln -sfn "libfdk-aac.so.$fdk_ver" "$prefix/lib/libfdk-aac.so"
	touch "$fdk_stamp"
	rm -rf "$work"
fi

echo "sysroot ready: $prefix"
