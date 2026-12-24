#!/usr/bin/env bash
# Generate the UI fonts: src/ui/fonts/*.c (LVGL font structs), src/ui/fonts/icons.h
# (ICON_* macros) and the font licences in third_party/fonts/.
#   - Inter text fonts (SIL OFL 1.1) from @fontsource/inter, the Latin and
#     Latin Extended subsets;
#   - the lock screen's clock fonts (digits only): Inter Bold, DM Serif Display,
#     Fredoka and Barlow Condensed (OFL), from @fontsource;
#   - first run's greeting and count: Outfit SemiBold (OFL), from @fontsource;
#   - Phosphor icon fonts (MIT) from @phosphor-icons/web, the glyphs listed in
#     tools/fonts/icons.txt (one font per line, format in that file), and the icons
#     Phosphor lacks from tools/fonts/own_icons.py.
# lv_font_conv and both font packages are pinned and installed by npm into
# build/fontgen (git-ignored). Run it from anywhere; it needs node, npm and
# python3 with fontTools.
# The outputs are committed: make never runs this script or npm. Re-run it
# only after changing icons.txt, the text fonts below or a pin. Every .c file
# in src/ui/fonts is generated and is replaced by this script.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$(dirname "$here")")
cd "$root"

# Pins (the plan's Global Constraints). Bump them here only.
LV_FONT_CONV=1.5.3
FONTSOURCE_INTER=5.3.0
PHOSPHOR_WEB=2.1.2
FONTSOURCE_DM_SERIF_DISPLAY=5.3.0
FONTSOURCE_FREDOKA=5.3.1
FONTSOURCE_BARLOW_CONDENSED=5.3.1
FONTSOURCE_OUTFIT=5.3.1

gen=build/fontgen
out=src/ui/fonts
inter=$gen/node_modules/@fontsource/inter
dmserif=$gen/node_modules/@fontsource/dm-serif-display
fredoka=$gen/node_modules/@fontsource/fredoka
barlow=$gen/node_modules/@fontsource/barlow-condensed
outfit=$gen/node_modules/@fontsource/outfit
phosphor=$gen/node_modules/@phosphor-icons/web
conv=$gen/node_modules/.bin/lv_font_conv

# The Global Constraints glyph ranges. U+0100-017F (Latin Extended-A) comes
# from the latin-ext subset, except U+0131, U+0152 and U+0153, which only the
# latin subset has. U+00AD, U+0149 and U+201B are in neither fontsource subset
# and fall through to the tiny_ttf fallback chain.
LATIN_RANGES=0x20-0x7E,0xA0-0xFF,0x131,0x152-0x153,0x2013-0x2014,0x2018-0x201D,0x2022,0x2026,0x203A,0x2212
EXT_RANGES=0x100-0x17F

# font name, Inter weight, size
TEXT_FONTS="
inter_bold_40 700 40
inter_semibold_28 600 28
inter_semibold_26 600 26
inter_semibold_24 600 24
inter_regular_30 400 30
inter_regular_28 400 28
inter_regular_24 400 24
inter_regular_20 400 20
inter_medium_22 500 22
inter_medium_18 500 18
inter_medium_17 500 17
"

# The lock clock's glyphs: 0-9 and the colon ("AM" and "PM" are set in a caption font), and
# the digits alone for the big clock, whose hours stand over its minutes.
LOCK_RANGES=0x30-0x3A
LOCK_BIG_RANGES=0x30-0x39

die() {
	echo "gen.sh: $*" >&2
	exit 1
}

# 1. The pinned tools.
npm install --prefix "$gen" --ignore-scripts --no-audit --no-fund \
	"lv_font_conv@$LV_FONT_CONV" "@fontsource/inter@$FONTSOURCE_INTER" \
	"@fontsource/dm-serif-display@$FONTSOURCE_DM_SERIF_DISPLAY" "@fontsource/fredoka@$FONTSOURCE_FREDOKA" \
	"@fontsource/barlow-condensed@$FONTSOURCE_BARLOW_CONDENSED" "@fontsource/outfit@$FONTSOURCE_OUTFIT" \
	"@phosphor-icons/web@$PHOSPHOR_WEB"

# 2. Phosphor names to code points: "$gen/cp-<weight>.txt", lines of "name HEX".
# The fill and bold weights' names end in "-fill" and "-bold" and share the regular code points.
for w in regular fill bold; do
	node -e '
		const j = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8"));
		for (const i of j.icons) console.log(i.properties.name, i.properties.code.toString(16).toUpperCase());
	' "$phosphor/src/$w/selection.json" >"$gen/cp-$w.txt"
done

python3 tools/fonts/own_icons.py "$gen/own.ttf" "$gen/cp-own.txt"

# codepoint <weight> <icon name>: the code point in hex; stops on an unknown name.
codepoint() {
	local name=$2 hex
	if [ "$1" != regular ]; then name=$2-$1; fi
	hex=$(awk -v n="$name" '$1 == n { print $2; exit }' "$gen/cp-$1.txt")
	[ -n "$hex" ] || die "unknown Phosphor icon '$2' ($1 weight)"
	echo "$hex"
}

# utf8_escape <hex code point>: its UTF-8 bytes as C hex escapes.
utf8_escape() {
	local c=$((16#$1))
	[ "$c" -ge $((0x800)) ] && [ "$c" -le $((0xFFFF)) ] || die "code point U+$1 is not a 3-byte UTF-8 one"
	printf '\\x%02X\\x%02X\\x%02X' $((0xE0 | (c >> 12))) $((0x80 | ((c >> 6) & 0x3F))) $((0x80 | (c & 0x3F)))
}

# 3. Convert. Everything goes to a scratch directory first, so a failure
# leaves src/ui/fonts as it was.
tmp=$gen/out
rm -rf "$tmp"
mkdir -p "$tmp"
# The paths are relative to the repository root on purpose: lv_font_conv
# prints its command line in each file's header.
COMMON=(--bpp 4 --no-compress --format lvgl --lv-include lvgl.h)

# text <name> <weight> <size>: Inter in two subsets, merged into one font.
# lv_font_conv gives a code point in two ranges to the later --font, even when
# that font lacks the glyph (the glyph is then dropped). The latin file must
# therefore come last: EXT_RANGES covers U+0131, U+0152 and U+0153, which only
# the latin subset has.
text() {
	"$conv" "${COMMON[@]}" --size "$3" --lv-font-name "$1" -o "$tmp/$1.c" \
		--font "$inter/files/inter-latin-ext-$2-normal.woff" -r "$EXT_RANGES" \
		--font "$inter/files/inter-latin-$2-normal.woff" -r "$LATIN_RANGES"
}

# icons <name> <weight> <size> <entry>...: an entry is "icon" or "icon=XXXX".
# kbd_24 is Inter Regular with the keyboard's symbols remapped from Phosphor.
icons() {
	local name=$1 weight=$2 size=$3 file args=() entry icon hex target
	shift 3
	case $weight in
	fill) file=$phosphor/src/fill/Phosphor-Fill.ttf ;;
	bold) file=$phosphor/src/bold/Phosphor-Bold.ttf ;;
	*) file=$phosphor/src/regular/Phosphor.ttf ;;
	esac
	local own=() ph=() # own_icons.py's ranges, Phosphor's: a font may have only own icons
	[ "$name" != kbd_24 ] || args+=(--font "$inter/files/inter-latin-400-normal.woff" -r 0x20-0x7E)
	for entry in "$@"; do
		icon=${entry%%=*}
		hex=$(awk -v n="$icon" '$1 == n { print $2; exit }' "$gen/cp-own.txt")
		if [ -n "$hex" ]; then
			own+=(-r "0x$hex")
			macros+=("$icon $hex")
			continue
		fi
		hex=$(codepoint "$weight" "$icon")
		if [ "$icon" = "$entry" ]; then
			ph+=(-r "0x$hex")
			macros+=("$icon $hex")
		else
			target=${entry#*=}
			ph+=(-r "0x$hex=>0x$target")
		fi
	done
	[ "${#ph[@]}" = 0 ] || args+=(--font "$file" "${ph[@]}")
	[ "${#own[@]}" = 0 ] || args+=(--font "$gen/own.ttf" "${own[@]}")
	"$conv" "${COMMON[@]}" --size "$size" --lv-font-name "$name" -o "$tmp/$name.c" "${args[@]}"
}

# lock <face> <woff file> <size> <big size>: the clock's line, and the big clock's digits, whose
# bitmaps are compressed (LV_USE_FONT_COMPRESSED): they are a quarter of the size that way.
lock() {
	"$conv" "${COMMON[@]}" --size "$3" --lv-font-name "lock_$1" -o "$tmp/lock_$1.c" --font "$2" -r "$LOCK_RANGES"
	"$conv" --bpp 4 --format lvgl --lv-include lvgl.h --size "$4" --lv-font-name "lock_$1_big" \
		-o "$tmp/lock_$1_big.c" --font "$2" -r "$LOCK_BIG_RANGES"
}

macros=()
while read -r name weight size; do
	[ -z "$name" ] || text "$name" "$weight" "$size"
done <<<"$TEXT_FONTS"
while read -r -a line; do
	[ "${#line[@]}" -gt 0 ] || continue
	case ${line[0]} in
	'#'*) continue ;;
	esac
	[ "${#line[@]}" -ge 4 ] || die "icons.txt: '${line[*]}' needs a name, weight, size and icons"
	case ${line[1]} in
	regular | fill | bold) ;;
	*) die "icons.txt: weight of ${line[0]} must be regular, fill or bold" ;;
	esac
	icons "${line[@]}"
done <"$here/icons.txt"

# The sizes give every face digits of about one height: 100 px in the line (the tall face's 105), 206 in the big clock.
lock bold "$inter/files/inter-latin-700-normal.woff" 136 280
lock serif "$dmserif/files/dm-serif-display-latin-400-normal.woff" 150 308
lock rounded "$fredoka/files/fredoka-latin-600-normal.woff" 138 284
lock tall "$barlow/files/barlow-condensed-latin-600-normal.woff" 148 290
# The library count while it is first scanned, and Setup's clock: Inter Regular digits, the colon and a thin space, 88 px.
"$conv" "${COMMON[@]}" --size 88 --lv-font-name count_regular_88 -o "$tmp/count_regular_88.c" \
	--font "$inter/files/inter-latin-400-normal.woff" -r 0x30-0x3A,0x2009
# First run: the greeting (Latin-1's letters, for translations), and the library count.
"$conv" "${COMMON[@]}" --size 74 --lv-font-name greet_semibold_74 -o "$tmp/greet_semibold_74.c" \
	--font "$outfit/files/outfit-latin-600-normal.woff" -r 0x20-0x7E,0xC0-0xFF
"$conv" "${COMMON[@]}" --size 104 --lv-font-name scan_semibold_104 -o "$tmp/scan_semibold_104.c" \
	--font "$outfit/files/outfit-latin-600-normal.woff" -r 0x20,0x25,0x30-0x39
# The recap's hours: Inter Bold digits only, 200 px.
"$conv" "${COMMON[@]}" --size 200 --lv-font-name recap_bold_200 -o "$tmp/recap_bold_200.c" \
	--font "$inter/files/inter-latin-700-normal.woff" -r 0x30-0x39

# 4. icons.h: one ICON_<NAME> per distinct icon, sorted by name. Regular and
# fill and bold share code points, so one macro serves all three.
sorted=$(printf '%s\n' "${macros[@]}" | LC_ALL=C sort -u)
dup=$(echo "$sorted" | awk '{ print $1 }' | uniq -d)
[ -z "$dup" ] || die "icon(s) with two code points: $dup"
{
	echo '/* Phosphor icons (and own_icons.py'"'"'s) as UTF-8 strings, for lv_label_set_text and friends. */'
	echo '/* Generated by tools/fonts/gen.sh from tools/fonts/icons.txt: do not edit. */'
	echo '/* The icon fonts in fonts.h hold these glyphs; the font picks the weight. */'
	echo '#ifndef R1_UI_FONTS_ICONS_H'
	echo '#define R1_UI_FONTS_ICONS_H'
	echo
	while read -r icon hex; do
		macro=$(echo "$icon" | tr 'a-z-' 'A-Z_')
		printf '#define ICON_%s "%s" /* U+%s */\n' "$macro" "$(utf8_escape "$hex")" "$hex"
	done <<<"$sorted"
	echo
	echo '#endif'
} >"$tmp/icons.h"

# Install the outputs.
mkdir -p "$out"
rm -f "$out"/*.c
cp "$tmp"/*.c "$tmp/icons.h" "$out/"

# 5. The licences travel with the fonts into the release image.
mkdir -p third_party/fonts
cp "$inter/LICENSE" third_party/fonts/Inter-OFL.txt
cp "$dmserif/LICENSE" third_party/fonts/DMSerifDisplay-OFL.txt
cp "$fredoka/LICENSE" third_party/fonts/Fredoka-OFL.txt
cp "$barlow/LICENSE" third_party/fonts/BarlowCondensed-OFL.txt
cp "$outfit/LICENSE" third_party/fonts/Outfit-OFL.txt
cp "$phosphor/LICENSE" third_party/fonts/Phosphor-LICENSE.txt

echo "gen.sh: $(ls "$out"/*.c | wc -l) fonts and $(echo "$sorted" | wc -l) icons in $out"
