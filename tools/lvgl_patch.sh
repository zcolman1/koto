#!/bin/sh
# Keeps third_party/lvgl (the pinned upstream commit) patched with third_party/lvgl-patches/*.patch.
# The Makefile runs it before anything is built. What is applied is recorded in the tree itself
# (.r1-patches: a copy of each patch and their hash), so a tree copied from another checkout, or
# a branch with other patches, is brought round: the old patches are reversed, the new ones applied.
# Patched files get a new mtime, so make rebuilds what depends on them.
set -eu
lvgl=third_party/lvgl
patches=third_party/lvgl-patches
state=$lvgl/.r1-patches
[ -f "$lvgl/lvgl.h" ] || exit 0 # no submodule here yet: the build says so itself

want=$(cat "$patches"/*.patch 2>/dev/null | sha256sum | cut -d' ' -f1)
have=$(cat "$state/hash" 2>/dev/null || echo none)
[ "$want" = "$have" ] && exit 0
[ "$have" = none ] && [ "$want" = "$(printf '' | sha256sum | cut -d' ' -f1)" ] && exit 0

exec 9>"$lvgl/.r1-patches.lock"
flock 9
have=$(cat "$state/hash" 2>/dev/null || echo none) # another make may have just done it
[ "$want" = "$have" ] && exit 0

if [ -d "$state" ]; then
	for p in $(ls -r "$state"/*.patch 2>/dev/null); do
		patch -d "$lvgl" -R -p1 -s --no-backup-if-mismatch < "$p"
	done
	rm -rf "$state"
fi
mkdir -p "$state"
for p in "$patches"/*.patch; do
	[ -f "$p" ] || continue
	patch -d "$lvgl" -p1 -s --no-backup-if-mismatch < "$p"
	cp "$p" "$state/"
done
echo "$want" > "$state/hash"
echo "lvgl_patch: $lvgl patched with $(ls "$patches"/*.patch 2>/dev/null | wc -l) patch(es)" >&2
