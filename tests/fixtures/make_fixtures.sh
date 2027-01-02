#!/usr/bin/env bash
# Generate the audio fixtures for the decoder and engine tests into <outdir>.
# Needs ffmpeg and ffprobe (with libmp3lame and the native aac encoder), flac,
# metaflac, jpegtran (libjpeg-turbo), ImageMagick's magick and python3, and he_aac_enc (tests/fixtures/he_aac_enc.c, built by make fixtures) for the
# HE-AAC fixture, and dsd_enc (tests/fixtures/dsd_enc.c, also built by make fixtures) for the DSF and DFF ones.
# Output is deterministic: sources are synthesized (aevalsrc, testsrc), no
# metadata or timestamps are written (but the tags fixtures' own tags), and every FLAC is encoded from the matching WAV. Only
# garbage.flac and covers/garbage.jpg are random.
set -euo pipefail

if [ $# -ne 3 ]; then
	echo "usage: $0 <outdir> <he_aac_enc> <dsd_enc>" >&2
	exit 2
fi
out=$1
he_aac_enc=$2
dsd_enc=$3
mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# ff <ffmpeg args...> <outfile>: the bitexact/no-metadata options apply to the output.
ff() {
	local dst=${!#}
	ffmpeg -v error -y "${@:1:$#-1}" -map_metadata -1 -fflags +bitexact -flags +bitexact "$dst"
}
enc() { flac -s -f --best --no-padding -o "$2" "$1"; }

# synth <outfile> <codec> <rate> <seconds> <expr-L|expr-R>
synth() {
	ff -f lavfi -i "aevalsrc=$5:s=$3:d=$4" -c:a "$2" "$1"
}

sine() { echo "0.5*sin(2*PI*$1*t)"; }
# Linear sweep 200 Hz -> 8 kHz over $1 seconds; right channel a third quieter.
sweep() { echo "0.5*sin(2*PI*(200*t+(7800/(2*$1))*t*t))|0.33*sin(2*PI*(200*t+(7800/(2*$1))*t*t))"; }

synth "$out/s16_48k.wav" pcm_s16le 48000 1 "$(sine 440)|$(sine 660)"
enc "$out/s16_48k.wav" "$out/s16_48k.flac"

synth "$out/s24_44k.wav" pcm_s24le 44100 1.3 "$(sweep 1.3)"
enc "$out/s24_44k.wav" "$out/s24_44k.flac"

synth "$out/mono_s16_44k.wav" pcm_s16le 44100 0.5 "$(sine 1000)"
synth "$out/s16_44k_4s.wav" pcm_s16le 44100 4 "$(sine 300)|$(sine 500)"
synth "$out/six_ch_48k.wav" pcm_s16le 48000 0.2 "$(sine 220)|$(sine 330)|$(sine 440)|$(sine 550)|$(sine 660)|$(sine 770)"
synth "$out/s32_48k.wav" pcm_s32le 48000 0.2 "$(sine 1000)|$(sine 1500)"

# Album: three FLACs that are exact splits of album_whole.wav, cut at sample
# offsets that are not FLAC block boundaries.
synth "$out/album_whole.wav" pcm_s24le 44100 3 "$(sweep 3)"
cut1=$(awk 'BEGIN { printf "%d", 44100 * 0.937 + 0.5 }')
cut2=$(awk 'BEGIN { printf "%d", 44100 * 2.011 + 0.5 }')
part() { # <name> <codec> <start_sample> <end_sample or empty>: a cut of <name>_whole.wav
	local f="atrim=start_sample=$3"
	[ -n "$4" ] && f="$f:end_sample=$4"
	ff -i "$out/${1%_*}_whole.wav" -af "$f,asetpts=N/SR/TB" -c:a "$2" "$tmp/$1.wav"
	enc "$tmp/$1.wav" "$out/$1.flac"
}
part album_1 pcm_s24le 0 "$cut1"
part album_2 pcm_s24le "$cut1" "$cut2"
part album_3 pcm_s24le "$cut2" ""
# The same album split encoded to AAC (gapless trim from each file's edit list).
# No perceptual noise substitution: decoders fill PNS bands with their own
# random noise, so near the cuts fdk's and ffmpeg's decodes would differ by up
# to 0.07 of full scale; without it they agree to within 1e-4.
for n in 1 2 3; do
	ff -i "$tmp/album_$n.wav" -c:a aac -aac_pns 0 "$out/album_aac_$n.m4a"
done

# 22,050 Hz, a rate the R1's DAC refuses (the engine upsamples it): a tone, and
# a book of two chapters cut from one sweep at a sample offset that is not a
# FLAC block or engine chunk boundary.
synth "$out/s16_22k.wav" pcm_s16le 22050 2 "$(sine 1000)|$(sine 1500)"
enc "$out/s16_22k.wav" "$out/s16_22k.flac"
synth "$out/s16_22k_2s.wav" pcm_s16le 22050 2.0 "$(sine 300)|$(sine 500)"
synth "$out/book_whole.wav" pcm_s16le 22050 3 "$(sweep 3)"
part book_1 pcm_s16le 0 30011
part book_2 pcm_s16le 30011 ""
# 11,025 Hz, which the engine upsamples x4 when 11,025, 22,050 and 33,075 Hz
# are refused.
synth "$out/s16_11k_2s.wav" pcm_s16le 11025 2.0 "$(sine 300)|$(sine 500)"

# Crossfade: one tone per track, so either side of a fade shows as its own
# band. a and a2 share a folder (the album rule: in order they join
# gaplessly); b is in another; c48 is b's tone at another rate (no fade); d
# is short (1.5 s: a fade into it is at most 0.75 s).
mkdir -p "$out/xf/a" "$out/xf/b" "$out/xf/c" "$out/xf/d"
synth "$out/xf/a/a.wav" pcm_s16le 44100 4 "$(sine 300)|$(sine 300)"
synth "$out/xf/a/a2.wav" pcm_s16le 44100 4 "$(sine 500)|$(sine 500)"
synth "$out/xf/b/b.wav" pcm_s16le 44100 4 "$(sine 2000)|$(sine 2000)"
synth "$out/xf/c/c48.wav" pcm_s16le 48000 4 "$(sine 2000)|$(sine 2000)"
synth "$out/xf/d/d.wav" pcm_s16le 44100 1.5 "$(sine 1000)|$(sine 1000)"
# e is a's FLAC cut short: its STREAMINFO still says 4 s, so a fade out of it
# ends early (its decoder runs dry before the length it gave).
mkdir -p "$out/xf/e"
enc "$out/xf/a/a.wav" "$tmp/xf_e.flac"
head -c $(($(stat -c %s "$tmp/xf_e.flac") * 85 / 100)) "$tmp/xf_e.flac" >"$out/xf/e/e.flac"
# f is b's FLAC cut to an eighth (it still says 4 s): a fade into it outlives it.
mkdir -p "$out/xf/f"
enc "$out/xf/b/b.wav" "$tmp/xf_f.flac"
head -c $(($(stat -c %s "$tmp/xf_f.flac") / 8)) "$tmp/xf_f.flac" >"$out/xf/f/f.flac"

# MP3 (LAME CBR 192k) and ffmpeg's own decode of it as the reference.
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 880):s=44100:d=1" -c:a libmp3lame -b:a 192k "$out/tone.mp3"
ff -i "$out/tone.mp3" -c:a pcm_s16le "$out/tone_ref.wav"
# Its length as ffprobe reports it (trimmed by the LAME header), in ms.
ffprobe -v error -show_entries format=duration -of csv=p=0 "$out/tone.mp3" |
	awk '{ printf "%d\n", $1 * 1000 + 0.5 }' >"$out/tone.mp3.len"
# The same without the Info header: its length comes from the bitrate.
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 880):s=44100:d=1" -c:a libmp3lame -b:a 192k -write_xing 0 "$out/tone_noxing.mp3"
# g is that file alone in its own folder (the xf tests'"'"' unknown length: no fade out of it).
mkdir -p "$out/xf/g"
cp "$out/tone_noxing.mp3" "$out/xf/g/g.mp3"
# A minute of sweep: well past the 256 KiB read buffer, so seek cost shows in bytes read.
ff -f lavfi -i "aevalsrc=$(sweep 60):s=44100:d=60" -c:a libmp3lame -b:a 192k "$out/tone_long.mp3"
# Seeking without a scan of the whole file (dec_mp3.c's constant bitrate): the same CBR minute as podcast hosts
# write it, with no Info header and a few junk bytes after a small ID3v2 tag; and VBR, with and without a Xing header.
ff -f lavfi -i "aevalsrc=$(sweep 60):s=44100:d=60" -c:a libmp3lame -b:a 192k -write_xing 0 -id3v2_version 0 "$tmp/noinfo.mp3"
python3 - "$tmp/noinfo.mp3" "$out/tone_long_noinfo.mp3" <<'EOF'
import sys
audio = open(sys.argv[1], 'rb').read()
tag = b'ID3\x03\x00\x00\x00\x00\x00\x1e' + bytes(30)  # an empty ID3v2.3 tag of 30 bytes
open(sys.argv[2], 'wb').write(tag + b'\xe4\x00\x12\x34\x56' + audio)
EOF
# The VBR minute has noise in it (random() is seeded, so the same each time), or it would be too small to show seek cost.
noisy="0.4*sin(2*PI*(200*t+65*t*t))+0.2*(random(0)-0.5)|0.3*sin(2*PI*(200*t+65*t*t))+0.2*(random(1)-0.5)"
ff -f lavfi -i "aevalsrc=$noisy:s=44100:d=60" -c:a libmp3lame -q:a 2 "$out/tone_long_vbr.mp3"
ff -f lavfi -i "aevalsrc=$noisy:s=44100:d=60" -c:a libmp3lame -q:a 2 -write_xing 0 "$out/tone_long_vbr_noxing.mp3"

# AAC in MP4 (ffmpeg's native encoder, which writes an edit list but no
# iTunSMPB). aac_44k.m4a keeps the moov after the mdat.
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=2" -c:a aac "$out/aac_44k.m4a"
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=2" -c:a aac -movflags +faststart "$tmp/aac_44k_fast.m4a"

# A book with three chapters. The titles are chapter metadata: -map_metadata 1
# (the ffmetadata file, which has no global tags) keeps them, while
# -map_metadata -1 would drop them and the QuickTime chapter track with them.
# The ipod muxer (.m4b) writes both a Nero chpl box and a tref/chap text track
# by default; +disable_chpl leaves only the text track.
printf '%s\n' ';FFMETADATA1' \
	'[CHAPTER]' 'TIMEBASE=1/1000' 'START=0' 'END=2000' 'title=One' \
	'[CHAPTER]' 'TIMEBASE=1/1000' 'START=2000' 'END=4000' 'title=Two' \
	'[CHAPTER]' 'TIMEBASE=1/1000' 'START=4000' 'END=6000' 'title=Three' >"$tmp/chapters.txt"
book() { # <outfile> [extra ffmpeg args...]
	local dst=$1
	shift
	ffmpeg -v error -y -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=22050:d=6" -i "$tmp/chapters.txt" \
		-map 0:a -map_metadata 1 -map_chapters 1 -c:a aac "$@" -fflags +bitexact -flags +bitexact "$dst"
}
book "$out/aac_22k.m4b"
book "$out/aac_22k_qtchap.m4b" -movflags +disable_chpl

# mp4edit <in> <out> <mode> [priming padding valid]: rewrite an MP4 whose moov
# follows its mdat (so no chunk offset moves). Modes "strip", "smpb" and
# "smpbalt" drop each trak's edts and any iTunSMPB; "smpb" then adds an iTunSMPB
# (by default priming 2112, padding 0, 85000 valid samples) and "smpbalt" the
# same under the mean "org.example.other", which must be ignored. Mode "badnam" changes only the
# title: the ©nam item's text becomes the invalid UTF-8 bytes "ab\xffcd". The
# sizes of the enclosing boxes are recomputed.
mp4edit() {
	python3 -I - "$@" <<'PY'
import struct, sys

src, dst, mode = sys.argv[1:4]
priming, padding, valid = (int(v) for v in sys.argv[4:7]) if len(sys.argv) > 4 else (2112, 0, 85000)
data = open(src, "rb").read()
CONTAINERS = {b"moov", b"trak", b"udta", b"ilst", b"----"}

def parse(buf):
    """[(type, body)] for the boxes in buf; body is a list for containers and
    (version_flags, list) for meta. 32-bit box sizes only."""
    out, pos = [], 0
    while pos < len(buf):
        size, typ = struct.unpack(">I4s", buf[pos:pos + 8])
        assert size >= 8 and pos + size <= len(buf), "unsupported box layout"
        body = buf[pos + 8:pos + size]
        if typ in CONTAINERS:
            body = parse(body)
        elif typ == b"meta":
            body = (body[:4], parse(body[4:]))
        out.append((typ, body))
        pos += size
    return out

def is_smpb(typ, body):
    return typ == b"----" and any(t == b"name" and b"iTunSMPB" in b for t, b in body)

def full(typ, payload):
    return (typ, b"\0\0\0\0" + payload)

def edit(boxes, parent):
    res = []
    for typ, body in boxes:
        if mode != "badnam" and (typ == b"edts" or is_smpb(typ, body)):
            continue
        if mode == "badnam" and parent == b"ilst" and typ == b"\xa9nam":
            added.append(True)
            text = b"ab\xffcd"
            body = struct.pack(">I4sII", 16 + len(text), b"data", 1, 0) + text
        if typ in CONTAINERS:
            body = edit(body, typ)
        elif typ == b"meta":
            body = (body[0], edit(body[1], typ))
        res.append((typ, body))
    if parent == b"ilst" and mode in ("smpb", "smpbalt"):
        added.append(True)
        text = b" 00000000 %08X %08X %016X 00000000 00000000 00000000" % (priming, padding, valid)
        res.append((b"----", [full(b"mean", b"org.example.other" if mode == "smpbalt" else b"com.apple.iTunes"),
                              full(b"name", b"iTunSMPB"),
                              (b"data", struct.pack(">II", 1, 0) + text)]))
    return res

def build(boxes):
    out = b""
    for typ, body in boxes:
        if typ in CONTAINERS:
            body = build(body)
        elif typ == b"meta":
            body = body[0] + build(body[1])
        out += struct.pack(">I4s", len(body) + 8, typ) + body
    return out

added = []
top = parse(data)
types = [t for t, _ in top]
assert types.index(b"mdat") < types.index(b"moov"), "moov must follow mdat"
out = build(edit(top, None))
assert mode not in ("smpb", "smpbalt", "badnam") or added, "no ilst to hold the iTunSMPB, or no title"
open(dst, "wb").write(out)
PY
}
mp4edit "$out/aac_44k.m4a" "$out/aac_notrim.m4a" strip
mp4edit "$out/aac_44k.m4a" "$out/aac_smpb.m4a" smpb
mp4edit "$out/aac_44k.m4a" "$out/aac_smpb_alt.m4a" smpbalt

# Tagged AAC for the tag reader: every field it reads and a 600x600 JPEG
# cover (ffmpeg writes the cover as covr, the date as ©day, track and disc as
# trkn and disk). -map_metadata -1 drops only what the inputs carry: the
# -metadata options still apply. tagged_cjk.m4a has an artist alone (its
# title falls back to the file name); badutf8.m4a is tagged.m4a with an
# invalid title; noext_copy is tagged.m4a without an extension, for sniffing.
ff -f lavfi -i testsrc=s=600x600 -frames:v 1 "$tmp/cover.jpg"
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=1" -i "$tmp/cover.jpg" \
	-map 0:a -map 1:v -c:a aac -c:v copy -disposition:v:0 attached_pic \
	-metadata title='Déjà Vu' -metadata artist='Beyoncé' -metadata album_artist='Beyoncé' \
	-metadata album="B'Day" -metadata track=3/12 -metadata disc=1/2 -metadata date=2006-09-01 \
	-metadata genre='R&B' "$out/tagged.m4a"
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=1" -c:a aac -metadata artist='周杰伦' "$out/tagged_cjk.m4a"
mp4edit "$out/tagged.m4a" "$out/badutf8.m4a" badnam
cp "$out/tagged.m4a" "$out/noext_copy"

# The same tags in FLAC (Vorbis comments), with two pictures: a PNG of type 0
# (other) first, then the JPEG cover as type 3 (front), which the reader
# prefers.
ff -f lavfi -i testsrc=s=64x64 -frames:v 1 "$tmp/other.png"
synth "$tmp/tagged.wav" pcm_s16le 44100 1 "$(sine 440)|$(sine 660)"
flac -s -f --best --no-padding -T TITLE='Déjà Vu' -T ARTIST='Beyoncé' -T ALBUMARTIST='Beyoncé' \
	-T ALBUM="B'Day" -T TRACKNUMBER=3/12 -T DISCNUMBER=1/2 -T DATE=2006-09-01 -T GENRE='R&B' \
	--picture="0||||$tmp/other.png" --picture="3||||$tmp/cover.jpg" -o "$out/tagged.flac" "$tmp/tagged.wav"

# AIFF and AIFF-C, from the WAVs above (ffmpeg's aiff muxer writes AIFF-C for
# the little-endian pcm_s16le, as 'sowt'). s8.aiff is 8-bit; aiff_truncated is
# the first 60% of s16_44k.aiff, cut mid-frame-data (its COMM still claims all).
ff -i "$out/s16_44k_4s.wav" -c:a pcm_s16be "$out/s16_44k.aiff"
ff -i "$out/s24_44k.wav" -c:a pcm_s24be "$out/s24_44k.aiff"
ff -i "$out/s16_44k_4s.wav" -c:a pcm_s16le -f aiff "$out/s16_sowt.aifc"
ff -i "$out/s16_44k_4s.wav" -c:a pcm_s8 -f aiff "$out/s8.aiff"
head -c $(($(stat -c %s "$out/s16_44k.aiff") * 6 / 10)) "$out/s16_44k.aiff" >"$out/aiff_truncated.aiff"
# The tagged.m4a text tags and the ReplayGain values, in an ID3v2 chunk.
ff -i "$out/s16_44k_4s.wav" -c:a pcm_s16be -write_id3v2 1 \
	-metadata title='Déjà Vu' -metadata artist='Beyoncé' -metadata album_artist='Beyoncé' \
	-metadata album="B'Day" -metadata track=3/12 -metadata disc=1/2 -metadata date=2006-09-01 \
	-metadata genre='R&B' -metadata REPLAYGAIN_TRACK_GAIN='-6.02 dB' -metadata REPLAYGAIN_TRACK_PEAK=0.5 \
	-metadata REPLAYGAIN_ALBUM_GAIN='-3.50 dB' -metadata REPLAYGAIN_ALBUM_PEAK=0.75 "$out/tagged.aiff"
cp "$out/tagged.aiff" "$out/noext_aiff"
# Ogg Vorbis (libvorbis -q:a 5) and ffmpeg's own decode of each as the reference.
# album_vorbis_N are the same album cuts (their lengths are exact: Ogg carries
# the end granule, so the decoder trims the last block).
vorbis() { # <name> <source wav> [extra ffmpeg args...]
	local name=$1 src=$2
	shift 2
	ff -i "$src" -c:a libvorbis -q:a 5 "$@" "$out/$name.ogg"
	ff -i "$out/$name.ogg" -c:a pcm_s16le "$out/${name}_ref.wav"
}
vorbis vorbis_44k "$out/s16_44k_4s.wav"
vorbis vorbis_mono "$out/mono_s16_44k.wav"
for n in 1 2 3; do
	vorbis album_vorbis_$n "$tmp/album_$n.wav"
done
# For the streamed-source tests (spstream, the engine's lost source): 20 s, so
# that a place 12 s in exists, of a sweep with noise at -q:a 8 (about 185 kbps,
# 460 KB), so that its bytes span many 32 KiB blocks and more than 256 KiB.
noisy_sweep="0.4*sin(2*PI*(200*t+(7800/40)*t*t))+0.1*(random(0)*2-1)|0.3*sin(2*PI*(200*t+(7800/40)*t*t))+0.1*(random(1)*2-1)"
synth "$tmp/sweep_20s.wav" pcm_s16le 44100 20 "$noisy_sweep"
ff -i "$tmp/sweep_20s.wav" -c:a libvorbis -q:a 8 "$out/vorbis_20s.ogg"
# Text tags and ReplayGain, with a 90 KB METADATA_BLOCK_PICTURE-sized comment
# first: it is skipped, and the comment header spans several pages.
bigpic=$(head -c 90000 /dev/zero | tr '\0' 'A')
ff -i "$tmp/tagged.wav" -c:a libvorbis -q:a 5 -metadata METADATA_BLOCK_PICTURE="$bigpic" \
	-metadata TITLE='Déjà Vu' -metadata ARTIST='Beyoncé' -metadata ALBUMARTIST='Beyoncé' \
	-metadata ALBUM="B'Day" -metadata TRACKNUMBER=3/12 -metadata DISCNUMBER=1/2 -metadata DATE=2006-09-01 \
	-metadata GENRE='R&B' -metadata REPLAYGAIN_TRACK_GAIN='-6.02 dB' -metadata REPLAYGAIN_TRACK_PEAK=0.5 \
	-metadata REPLAYGAIN_ALBUM_GAIN='-3.50 dB' -metadata REPLAYGAIN_ALBUM_PEAK=0.75 "$out/tagged.ogg"
# For the sniffing tests: Vorbis without an extension, and Opus as .opus, .ogg and without an extension.
cp "$out/vorbis_44k.ogg" "$out/noext_vorbis"
ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=48000:d=1" -c:a libopus "$out/sniff_opus.opus"
cp "$out/sniff_opus.opus" "$out/sniff_opus.ogg"
cp "$out/sniff_opus.opus" "$out/noext_opus"
# Opus (libopus, 128 kbit/s), 48 kHz sources, and ffmpeg's own decode of each as the
# reference, in pages of 100 ms (ffmpeg's default is one page of 100 packets, so a
# truncated copy would hold no audio at all). album_opus_N are the album resampled to 48 kHz, then cut (the cuts are
# exact in frames; Opus carries the end granule and a pre-skip, so the decoder
# trims both). tagged.opus has an R128 track gain of -1536 (-6 dB + 5 dB = -1 dB)
# next to ReplayGain tags: R128 must win for the track, the album falls back.
opus() { # <name> <source wav> [extra ffmpeg args...]
	local name=$1 src=$2
	shift 2
	ff -i "$src" -c:a libopus -b:a 128k -page_duration 100000 "$@" "$out/$name.opus"
	ff -i "$out/$name.opus" -c:a pcm_s16le "$out/${name}_ref.wav"
}
opus opus_48k "$out/s16_48k.wav"
ff -i "$out/album_whole.wav" -af aresample=48000 -c:a pcm_s24le "$tmp/album48.wav"
ocut1=$(awk 'BEGIN { printf "%d", 48000 * 0.937 + 0.5 }')
ocut2=$(awk 'BEGIN { printf "%d", 48000 * 2.011 + 0.5 }')
ocuts=("0:$ocut1" "$ocut1:$ocut2" "$ocut2:")
for n in 1 2 3; do
	range=${ocuts[$((n - 1))]}
	f="atrim=start_sample=${range%%:*}"
	[ -n "${range#*:}" ] && f="$f:end_sample=${range#*:}"
	ff -i "$tmp/album48.wav" -af "$f,asetpts=N/SR/TB" -c:a pcm_s24le "$tmp/album48_$n.wav"
	opus album_opus_$n "$tmp/album48_$n.wav"
done
synth "$tmp/tagged48.wav" pcm_s16le 48000 1 "$(sine 440)|$(sine 660)"
opus tagged "$tmp/tagged48.wav" \
	-metadata TITLE='Déjà Vu' -metadata ARTIST='Beyoncé' -metadata ALBUM="B'Day" \
	-metadata R128_TRACK_GAIN=-1536 -metadata REPLAYGAIN_TRACK_GAIN='-6.02 dB' -metadata REPLAYGAIN_TRACK_PEAK=0.5 \
	-metadata REPLAYGAIN_ALBUM_GAIN='-3.50 dB' -metadata REPLAYGAIN_ALBUM_PEAK=0.75
rm "$out/tagged_ref.wav"
# Broken inputs.
head -c $(($(stat -c %s "$out/vorbis_44k.ogg") * 60 / 100)) "$out/vorbis_44k.ogg" >"$out/vorbis_truncated.ogg"
head -c $(($(stat -c %s "$out/opus_48k.opus") * 60 / 100)) "$out/opus_48k.opus" >"$out/opus_truncated.opus"
python3 -I - "$out/garbage.ogg" <<'PYG'
import random, sys
open(sys.argv[1], 'wb').write(random.Random(2610).randbytes(4096))
PYG
cp "$out/garbage.ogg" "$out/garbage.opus"

# ReplayGain: 0.5 s, 16-bit stereo 44.1 kHz, 1 kHz at amplitude 0.5.
synth "$tmp/rg.wav" pcm_s16le 44100 0.5 '0.5*sin(2*PI*1000*t)|0.5*sin(2*PI*1000*t)'
rgmeta=(-metadata REPLAYGAIN_TRACK_GAIN='-6.02 dB' -metadata REPLAYGAIN_TRACK_PEAK=0.5
        -metadata REPLAYGAIN_ALBUM_GAIN='-3.50 dB' -metadata REPLAYGAIN_ALBUM_PEAK=0.75)
ff -i "$tmp/rg.wav" -c:a flac "${rgmeta[@]}" "$out/rg_tagged.flac"
ff -i "$tmp/rg.wav" -c:a libmp3lame "${rgmeta[@]}" "$out/rg_tagged.mp3"
ff -i "$tmp/rg.wav" -c:a aac "$out/rg_tagged.m4a"
ff -i "$tmp/rg.wav" -c:a aac "$out/rg_hydrogen.m4a"
# iTunes freeform atoms (ffmpeg's mdta option uses a different namespace).
# rg_hydrogen.m4a has them under another mean, and an originator code that is
# ignored; only the iTunes file also gets the metadata-only copies.
rgatoms() { # <file> <mean>
python3 -I - "$@" <<'PYRG'
import struct, sys
path, mean = sys.argv[1], sys.argv[2].encode()
b = bytearray(open(path, 'rb').read())
def atom(kind, body):
    return struct.pack('>I4s', len(body) + 8, kind) + body
def child(start, end, kind):
    while start + 8 <= end:
        n, typ = struct.unpack_from('>I4s', b, start)
        assert n >= 8 and start + n <= end
        if typ == kind: return start, start + n
        start += n
    raise AssertionError(kind)
parents = []
p, end = child(0, len(b), b'moov'); parents.append(p)
p, end = child(p+8, end, b'udta'); parents.append(p)
p, end = child(p+8, end, b'meta'); parents.append(p)
p, end = child(p+12, end, b'ilst'); parents.append(p)
extra = b''
for key, value in [('track_gain', '-6.02 dB'), ('track_peak', '0.5'),
                   ('album_gain', '-3.50 dB'), ('album_peak', '0.75')]:
    extra += atom(b'----', atom(b'mean', bytes(4)+mean) +
                  atom(b'name', bytes(4)+('replaygain_'+key).encode()) +
                  atom(b'data', bytes.fromhex('0000000100000000')+value.encode()))
if mean != b'com.apple.iTunes':
    extra += atom(b'----', atom(b'mean', bytes(4)+mean) +
                  atom(b'name', bytes(4)+b'replaygain_originator_code') +
                  atom(b'data', bytes.fromhex('0000000100000000')+b'011011000000'))
b[end:end] = extra
for p in parents:
    struct.pack_into('>I', b, p, struct.unpack_from('>I', b, p)[0]+len(extra))
open(path, 'wb').write(b)
if mean != b'com.apple.iTunes':
    sys.exit(0)
# Metadata-only files: gain lookup must not need stream facts or audio.
from pathlib import Path
root = Path(path).parent
p, end = child(0, len(b), b'moov')
p, end = child(p+8, end, b'udta')
(root/'rg_only.m4a').write_bytes(atom(b'moov', bytes(b[p:end])))
f = (root/'rg_tagged.flac').read_bytes()
pos = 4
while pos + 4 <= len(f):
    typ = f[pos] & 127
    n = int.from_bytes(f[pos+1:pos+4], 'big')
    if typ == 4:
        (root/'rg_only.flac').write_bytes(b'fLaC'+bytes([132])+f[pos+1:pos+4]+f[pos+4:pos+4+n])
        break
    pos += 4+n
f = (root/'rg_tagged.mp3').read_bytes()
n = sum((f[6+i] & 127) << (21-7*i) for i in range(4))
(root/'rg_only.mp3').write_bytes(f[:10+n])
PYRG
}
rgatoms "$out/rg_tagged.m4a" com.apple.iTunes
rgatoms "$out/rg_hydrogen.m4a" org.hydrogenaudio.replaygain

# ID3v2 in MP3 (LAME CBR 128k). ffmpeg writes v2.3 text as Latin-1 only when
# it is ASCII (else UTF-16 with a BOM), so id3latin1 re-encodes the artist
# (TPE1) of tagged_v23.mp3 to Latin-1: the title stays UTF-16. tagged_v24.mp3
# is UTF-8 throughout, with an artist alone.
mp3tags() { # <outfile> <ffmpeg options...>
	local dst=$1
	shift
	ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=1" "$@" -c:a libmp3lame -b:a 128k "$dst"
}
id3latin1() { # <in> <out> <frame id>: that v2.3 text frame, from UTF-16 to Latin-1
	python3 -I - "$@" <<'PY'
import struct, sys

src, dst, fid = sys.argv[1], sys.argv[2], sys.argv[3].encode()
data = open(src, "rb").read()
assert data[:3] == b"ID3" and data[3] == 3 and data[5] == 0, "a plain ID3v2.3 tag"
ss = lambda b: b[0] << 21 | b[1] << 14 | b[2] << 7 | b[3]
end = 10 + ss(data[6:10])
pos, frames, done = 10, b"", False
while pos + 10 <= end and data[pos] != 0:
    typ, size = data[pos:pos + 4], struct.unpack(">I", data[pos + 4:pos + 8])[0]
    flags, body = data[pos + 8:pos + 10], data[pos + 10:pos + 10 + size]
    if typ == fid:
        assert body[0] == 1, "UTF-16 text"
        body = b"\0" + body[1:].decode("utf-16").rstrip("\0").encode("latin-1")
        done = True
    frames += typ + struct.pack(">I", len(body)) + flags + body
    pos += 10 + size
assert done, "no such frame"
n = len(frames)
size = bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])
open(dst, "wb").write(data[:6] + size + frames + data[end:])
PY
}
mp3tags "$tmp/tagged_v23.mp3" -i "$tmp/cover.jpg" -map 0:a -map 1:v -c:v copy -disposition:v:0 attached_pic \
	-id3v2_version 3 -metadata title='Déjà Vu' -metadata artist='Beyoncé' -metadata album_artist='Beyoncé' \
	-metadata album="B'Day" -metadata track=3/12 -metadata disc=1/2 -metadata date=2006-09-01 -metadata genre='R&B'
id3latin1 "$tmp/tagged_v23.mp3" "$out/tagged_v23.mp3" TPE1
mp3tags "$out/tagged_v24.mp3" -id3v2_version 4 -metadata artist='周杰伦'
# ID3v1 alone. Without an ID3v2 tag ffmpeg does not map the generic keys to
# ID3 frames, which its ID3v1 writer reads, so the keys are the frame names.
# (It copies the UTF-8 text as it is, where ID3v1 means Latin-1.)
mp3tags "$out/v1only.mp3" -write_id3v1 1 -id3v2_version 0 -metadata TIT2='Déjà Vu' -metadata TPE1='Beyoncé' \
	-metadata TALB="B'Day" -metadata TRCK=3/12 -metadata TYER=2006 -metadata TCON='R&B'
# A damaged ID3v2 tag: tagged_v23.mp3 cut with head -c in the middle of its
# second frame (TPE1), the tag's size set to the bytes kept, and tone.mp3's
# audio after it. The first frame (the title) is whole; the second claims
# more bytes than are left in the tag.
cut=$(python3 -I -c '
import sys
d = open(sys.argv[1], "rb").read()
pos = 10 + 10 + int.from_bytes(d[14:18], "big")   # the second frame
assert d[pos:pos + 4] == b"TPE1"
print(pos + 14)                                   # its header and 4 body bytes
' "$out/tagged_v23.mp3")
head -c "$cut" "$out/tagged_v23.mp3" >"$tmp/id3_cut"
python3 -I -c '
import sys
tag, audio = open(sys.argv[1], "rb").read(), open(sys.argv[2], "rb").read()
n = len(tag) - 10
skip = 10 + (audio[6] << 21 | audio[7] << 14 | audio[8] << 7 | audio[9])  # tone.mp3 tag
size = bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])
open(sys.argv[3], "wb").write(tag[:6] + size + tag[10:] + audio[skip:])
' "$tmp/id3_cut" "$out/tone.mp3" "$out/id3_truncated.mp3"

# mp4break <in> <out> <mode>: an MP4 whose moov follows its mdat with one
# malformed box (sizes of the enclosing boxes recomputed, nothing else changed):
#   ilst  a tag item in ilst whose size runs past the ilst's end
#   trak  a text track, first in the moov, whose stbl holds an stsd that runs
#         past the stbl's end
#   stsz  the audio track's stsz claims more sizes than it holds
#   bigsample  the audio track's first sample is said to be 70,000 bytes
mp4break() {
	python3 -I - "$@" <<'PY'
import struct, sys

src, dst, mode = sys.argv[1:4]
data = open(src, "rb").read()
CONTAINERS = {b"moov", b"trak", b"mdia", b"minf", b"stbl", b"udta", b"ilst"}

def parse(buf):
    out, pos = [], 0
    while pos < len(buf):
        size, typ = struct.unpack(">I4s", buf[pos:pos + 8])
        assert size >= 8 and pos + size <= len(buf), "unsupported box layout"
        body = buf[pos + 8:pos + size]
        if typ in CONTAINERS:
            body = parse(body)
        elif typ == b"meta":
            body = (body[:4], parse(body[4:]))
        out.append((typ, body))
        pos += size
    return out

def build(boxes):
    out = b""
    for typ, body in boxes:
        if typ is None:  # raw bytes, written as they are
            out += body
            continue
        if typ in CONTAINERS:
            body = build(body)
        elif typ == b"meta":
            body = body[0] + build(body[1])
        out += struct.pack(">I4s", len(body) + 8, typ) + body
    return out

def find(boxes, typ):
    for t, body in boxes:
        if t == typ:
            return body
    raise SystemExit("no %r box" % typ)

def full(typ, payload):
    return (typ, b"\0\0\0\0" + payload)

top = parse(data)
types = [t for t, _ in top]
assert types.index(b"mdat") < types.index(b"moov"), "moov must follow mdat"
moov = find(top, b"moov")
if mode == "ilst":
    ilst = find(find(find(moov, b"udta"), b"meta")[1], b"ilst")
    ilst.append((None, struct.pack(">I4s", 1000, b"\xa9nam") + b"\0" * 8))
elif mode == "trak":
    bad_stsd = (None, struct.pack(">I4s", 256, b"stsd") + b"\0" * 8)
    text = (b"trak", [
        full(b"tkhd", struct.pack(">IIII", 0, 0, 7, 0) + b"\0" * 64),
        (b"mdia", [full(b"mdhd", struct.pack(">IIII", 0, 0, 1000, 0) + b"\0" * 4),
                   full(b"hdlr", b"\0\0\0\0text" + b"\0" * 13),
                   (b"minf", [(b"stbl", [bad_stsd])])]),
    ])
    moov.insert(1, text)
elif mode == "stsz":
    stbl = find(find(find(find(moov, b"trak"), b"mdia"), b"minf"), b"stbl")
    k = [t for t, _ in stbl].index(b"stsz")
    body = stbl[k][1]
    count = struct.unpack(">I", body[8:12])[0]
    stbl[k] = (b"stsz", body[:8] + struct.pack(">I", count + 1000) + body[12:])
elif mode == "bigsample":
    stbl = find(find(find(find(moov, b"trak"), b"mdia"), b"minf"), b"stbl")
    k = [t for t, _ in stbl].index(b"stsz")
    body = stbl[k][1]
    assert struct.unpack(">I", body[4:8])[0] == 0, "one size per sample"
    stbl[k] = (b"stsz", body[:12] + struct.pack(">I", 70000) + body[16:])
else:
    raise SystemExit("unknown mode " + mode)
open(dst, "wb").write(build(top))
PY
}
mp4break "$out/aac_44k.m4a" "$out/aac_bad_ilst.m4a" ilst
mp4break "$out/aac_44k.m4a" "$out/aac_bad_trak.m4a" trak
mp4break "$out/aac_44k.m4a" "$out/aac_bad_stsz.m4a" stsz

# References for the AAC decoder: ffmpeg's own decodes (its native decoder,
# which applies the edit list).
for n in aac_44k album_aac_1 album_aac_2 album_aac_3; do
	ff -i "$out/$n.m4a" -c:a pcm_s16le "$out/${n}_ref.wav"
done

# Mono AAC, and 5.1 AAC (which the decoder refuses: stereo at most).
ff -f lavfi -i "aevalsrc=$(sine 1000):s=44100:d=0.5" -c:a aac "$out/aac_mono.m4a"
ff -i "$out/aac_mono.m4a" -c:a pcm_s16le "$out/aac_mono_ref.wav"
ff -f lavfi -i "aevalsrc=$(sine 220)|$(sine 330)|$(sine 440)|$(sine 550)|$(sine 660)|$(sine 770):s=44100:d=0.2:c=5.1" \
	-c:a aac "$out/aac_51.m4a"

# HE-AAC (AOT 5, SBR) from the fdk-aac encoder, remuxed from ADTS. ADTS
# signals SBR only implicitly, so the AudioSpecificConfig says AAC-LC at the
# 22,050 Hz core rate while the decoder outputs 44,100 Hz (ffmpeg makes the
# mdhd timescale 44,100). ADTS has no gapless information: the encoder prints
# its delay and padding, which go into an iTunSMPB (replacing the remux's
# edit list, which trims nothing). he_aac_ref.wav is ffmpeg's decode of the
# remux, untrimmed (ffmpeg ignores iTunSMPB).
he_trim=$("$he_aac_enc" "$tmp/he_aac.aac")
read -r he_priming he_padding he_valid <<<"$he_trim"
ff -i "$tmp/he_aac.aac" -c copy "$tmp/he_aac.m4a"
ff -i "$tmp/he_aac.m4a" -c:a pcm_s16le "$out/he_aac_ref.wav"
mp4edit "$tmp/he_aac.m4a" "$out/he_aac.m4a" smpb "$he_priming" "$he_padding" "$he_valid"
# The same with a priming shorter than the decoder's seek pre-roll (2112, as
# iTunes writes for AAC-LC), so a seek near the start decodes the first unit.
mp4edit "$tmp/he_aac.m4a" "$out/he_aac_p2112.m4a" smpb 2112 $((he_priming + he_padding - 2112)) "$he_valid"

# Internet radio: what a station sends, for the live decoders (over a pipe, tests/unit/test_decoders.c). radio.mp3 is
# CBR with no Xing header; radio.aac is AAC LC in ADTS, and radio_he.aac HE-AAC (he_aac_enc's stream as it is: ADTS
# signals SBR only implicitly); radio_chained.ogg is two Vorbis files with different serials, one after the other, as
# a station sends each song.
ff -i "$tmp/sweep_20s.wav" -c:a libmp3lame -b:a 128k -abr 0 -write_xing 0 "$out/radio.mp3"
ff -i "$tmp/sweep_20s.wav" -c:a aac -b:a 128k -f adts "$out/radio.aac"
cp "$tmp/he_aac.aac" "$out/radio_he.aac"
# ...and a mono one, for a file whose format changes part way.
ff -f lavfi -i "sine=frequency=700:sample_rate=44100:duration=3" -af volume=6 -ac 1 -c:a aac -b:a 64k -f adts "$out/radio_mono.aac"
ff -i "$out/s16_44k_4s.wav" -c:a libvorbis -q:a 3 "$out/radio.ogg"
synth "$tmp/radio_b.wav" pcm_s16le 44100 3 "$(sine 700)|$(sine 900)"
ff -i "$tmp/radio_b.wav" -c:a libvorbis -q:a 3 -serial_offset 7 "$tmp/radio_b.ogg"
cat "$out/radio.ogg" "$tmp/radio_b.ogg" >"$out/radio_chained.ogg"
ff -i "$out/s16_44k_4s.wav" -c:a libopus -b:a 64k "$out/radio.opus"

# ALAC in MP4 (ffmpeg's encoder, 4096-frame packets), bit-exact against the
# WAVs it encodes: 16-bit, 24-bit at 96 kHz (the mdhd timescale is 32-bit; the
# sample entry's 16.16 rate cannot hold it), and the album split. rgatoms gives
# alac_rg.m4a its gain under the non-iTunes mean, so rg_only.* stay as they are.
ff -i "$out/s16_44k_4s.wav" -c:a alac "$out/alac_s16_44k.m4a"
synth "$out/s24_96k.wav" pcm_s24le 96000 1 "$(sweep 1)"
ff -i "$out/s24_96k.wav" -c:a alac "$out/alac_s24_96k.m4a"
for n in 1 2 3; do
	ff -i "$tmp/album_$n.wav" -c:a alac "$out/album_alac_$n.m4a"
done
ff -i "$out/s24_96k.wav" -c:a alac -metadata title='ALAC 24' "$out/alac_rg.m4a"
rgatoms "$out/alac_rg.m4a" org.hydrogenaudio.replaygain
mp4break "$out/alac_s16_44k.m4a" "$out/alac_big_sample.m4a" bigsample
# Broken ALAC: an interrupted copy (the first 70% of a faststart file), and
# the 10th packet's second byte flipped (its offset from stsc, stco and stsz),
# which sets bits of the element header's 12 unused bits, so that the decoder
# must refuse the packet: a flip in the entropy-coded data may decode in step.
ff -i "$out/s16_44k_4s.wav" -c:a alac -movflags +faststart "$tmp/alac_fast.m4a"
size=$(stat -c %s "$tmp/alac_fast.m4a")
head -c $((size * 70 / 100)) "$tmp/alac_fast.m4a" >"$out/alac_truncated.m4a"
python3 -I - "$out/alac_s16_44k.m4a" "$out/alac_corrupt.m4a" <<'PY'
import struct, sys

data = bytearray(open(sys.argv[1], "rb").read())

def boxes(start, end):
    while start + 8 <= end:
        size, typ = struct.unpack_from(">I4s", data, start)
        assert size >= 8 and start + size <= end, "unsupported box layout"
        yield typ, start + 8, start + size
        start += size

def child(start, end, path):
    for name in path:
        start, end = next((b, e) for t, b, e in boxes(start, end) if t == name)
    return start, end

stbl = child(0, len(data), [b"moov", b"trak", b"mdia", b"minf", b"stbl"])
tables = {t: (b, e) for t, b, e in boxes(*stbl)}
b = tables[b"stsz"][0]
assert struct.unpack_from(">I", data, b + 4)[0] == 0, "one size per sample"
sizes = struct.unpack_from(">%dI" % struct.unpack_from(">I", data, b + 8)[0], data, b + 12)
b = tables[b"stco"][0]
chunks = struct.unpack_from(">%dI" % struct.unpack_from(">I", data, b + 4)[0], data, b + 8)
b = tables[b"stsc"][0]
stsc = [struct.unpack_from(">III", data, b + 8 + 12 * k) for k in range(struct.unpack_from(">I", data, b + 4)[0])]
offsets = []
for k, (first, per, _) in enumerate(stsc):
    last = stsc[k + 1][0] if k + 1 < len(stsc) else len(chunks) + 1
    for c in range(first, last):
        pos = chunks[c - 1]
        for _ in range(per):
            offsets.append(pos)
            pos += sizes[len(offsets) - 1]
data[offsets[9] + 1] ^= 0xff
open(sys.argv[2], "wb").write(data)
PY

# Synthetic MP4s: a 1.6 M-sample book over a sparse mdat, and a small file with
# a varied stts, scattered chunks, a v1 edit list and disagreeing chapter lists.
python3 -I "$(dirname "$0")/make_big_mp4.py" "$out"

# Broken inputs.
size=$(stat -c %s "$out/s24_44k.flac")
head -c $((size * 60 / 100)) "$out/s24_44k.flac" >"$out/truncated.flac"
{ printf 'fLaC'; head -c 4096 /dev/urandom; } >"$out/garbage.flac"
size=$(stat -c %s "$tmp/aac_44k_fast.m4a")
head -c $((size * 70 / 100)) "$tmp/aac_44k_fast.m4a" >"$out/aac_truncated.m4a"
# Fragmented copies of aac_44k.m4a (moov > mvex, the samples in moof boxes of
# 0.5 s): aac_frag.m4a has an empty stbl and default-base-is-moof truns (as
# DASH/CMAF downloads have), aac_frag_base.m4a tfhd base data offsets, and
# aac_frag_moov.m4a its first fragment's samples in the moov's stbl.
# aac_frag_truncated.m4a stops inside the third of aac_frag.m4a's four mdats.
ff -i "$out/aac_44k.m4a" -c copy -frag_duration 500000 -movflags frag_keyframe+empty_moov+default_base_moof \
	"$out/aac_frag.m4a"
ff -i "$out/aac_44k.m4a" -c copy -frag_duration 500000 -movflags frag_keyframe+empty_moov "$out/aac_frag_base.m4a"
ff -i "$out/aac_44k.m4a" -c copy -frag_duration 500000 -movflags frag_keyframe "$out/aac_frag_moov.m4a"
size=$(stat -c %s "$out/aac_frag.m4a")
head -c $((size * 70 / 100)) "$out/aac_frag.m4a" >"$out/aac_frag_truncated.m4a"
# aac_frag_junk.m4a: aac_frag.m4a and a malformed box after it (4 bytes long).
{ cat "$out/aac_frag.m4a"; printf '\0\0\0\004junk'; } >"$out/aac_frag_junk.m4a"
# aac_frag_mehd.m4a: aac_frag.m4a with an mvex > mehd (which ffmpeg does not
# write) of 1.5 s, unlike its samples' 2.02 s, which the tags must take. Its
# truns' offsets are from their moofs, so the moov may grow.
python3 -I - "$out/aac_frag.m4a" "$out/aac_frag_mehd.m4a" <<'PY'
import struct, sys

data = bytearray(open(sys.argv[1], "rb").read())

def child(start, end, typ):
    pos = start
    while pos < end:
        size, t = struct.unpack(">I4s", data[pos:pos + 8])
        if t == typ:
            return pos, size
        pos += size
    sys.exit("no " + typ.decode())

moov, moov_size = child(0, len(data), b"moov")
mvhd, _ = child(moov + 8, moov + moov_size, b"mvhd")
assert data[mvhd + 8] == 0, "a version 0 mvhd"
timescale = struct.unpack(">I", data[mvhd + 20:mvhd + 24])[0]
mvex, mvex_size = child(moov + 8, moov + moov_size, b"mvex")
data[mvex + 8:mvex + 8] = struct.pack(">I4sII", 16, b"mehd", 0, timescale * 3 // 2)
struct.pack_into(">I", data, mvex, mvex_size + 16)
struct.pack_into(">I", data, moov, moov_size + 16)
open(sys.argv[2], "wb").write(data)
PY
# An mdat box alone: 16 bytes, 8 of them payload.
printf '\0\0\0\020mdat\0\0\0\0\0\0\0\0' >"$out/aac_nomoov.m4a"

# Covers for the thumbnailer (tests/unit/test_thumb.c). ffmpeg writes only
# baseline JPEG: the progressive ones are converted by jpegtran, and must
# then carry an SOF2 marker (in entropy-coded data an FF is always followed
# by 00 or a restart marker, so the bytes FF C2 are the marker).
covers="$out/covers"
mkdir -p "$covers"
still() { # <lavfi source> <outfile> [ffmpeg options...]: one frame
	local src=$1 dst=$2
	shift 2
	ff -f lavfi -i "$src" -frames:v 1 "$@" "$dst"
}
progressive() { # <side> <outfile> [ffmpeg options...]
	local side=$1 dst=$2
	shift 2
	still "testsrc=s=${side}x${side}" "$tmp/base$side.jpg" "$@"
	jpegtran -progressive -copy none -outfile "$dst" "$tmp/base$side.jpg"
	python3 -I -c 'import sys; sys.exit(b"\xff\xc2" not in open(sys.argv[1], "rb").read())' "$dst" ||
		{ echo "$dst: no SOF2 marker (not progressive)" >&2; exit 1; }
}
still testsrc=s=600x600 "$covers/c600.jpg"
progressive 1080 "$covers/prog1080.jpg"
# Covers for the scaled JPEG decoder (thumb_jpeg_decode): 2400 x 2400 at
# 4:2:0, baseline and progressive (the shapes of two audiobooks' covers); a
# wide one; grey; CMYK with an Adobe marker (magick writes the inverted
# CMYK that Adobe does); c600.jpg claiming 9000 x 9000, too large even at
# 1/8; and prog2400_420.jpg claiming 6000 x 6000, whose coefficients (108 MB)
# are more than a spill may hold.
still testsrc=s=2400x2400 "$covers/c2400_420.jpg" -pix_fmt yuvj420p
progressive 2400 "$covers/prog2400_420.jpg" -pix_fmt yuvj420p
still testsrc=s=3200x800 "$covers/wide3200.jpg" -pix_fmt yuvj420p
# (ffmpeg's mjpeg writes no grey: jpegtran drops c600.jpg's colour, and the
# frame header must then have one component.)
jpegtran -grayscale -copy none -outfile "$covers/gray600.jpg" "$covers/c600.jpg"
python3 -I -c '
import sys
d = open(sys.argv[1], "rb").read()
sys.exit(d[d.index(b"\xff\xc0") + 9] != 1)
' "$covers/gray600.jpg" || { echo "$covers/gray600.jpg: not one component" >&2; exit 1; }
magick "$covers/c600.jpg" -colorspace CMYK "$covers/cmyk600.jpg"
python3 -I -c 'import sys; sys.exit(b"\xff\xee" not in open(sys.argv[1], "rb").read())' "$covers/cmyk600.jpg" ||
	{ echo "$covers/cmyk600.jpg: no APP14 (Adobe) marker" >&2; exit 1; }
python3 -I -c '
import sys
d = bytearray(open(sys.argv[1], "rb").read())
sof = d.index(b"\xff\xc0")
assert d[sof + 4] == 8, "SOF0 at 8 bits"
d[sof + 5:sof + 9] = (9000).to_bytes(2, "big") * 2
open(sys.argv[2], "wb").write(d)
' "$covers/c600.jpg" "$covers/huge9000.jpg"
python3 -I -c '
import sys
d = bytearray(open(sys.argv[1], "rb").read())
sof = d.index(b"\xff\xc2")
assert d[sof + 4] == 8, "SOF2 at 8 bits"
d[sof + 5:sof + 9] = (6000).to_bytes(2, "big") * 2
open(sys.argv[2], "wb").write(d)
' "$covers/prog2400_420.jpg" "$covers/huge6000p.jpg"
still testsrc=s=200x200 "$covers/alpha.png" -vf format=rgba,colorchannelmixer=aa=0.5 -pix_fmt rgba
still testsrc=s=300x200 "$covers/wide.png"
# 1600x1600, over the PNG limit: one colour, so about 11 KB on disk.
still color=c=0x3060c0:s=1600x1600 "$covers/big1600.png"
# 1200x1200 at 16 bits a channel: over the 16-bit PNG limit, under the 8-bit one.
still color=c=0x3060c0:s=1200x1200 "$covers/p16_1200.png" -pix_fmt rgba64be
still color=c=0x3060c0:s=200x200 "$covers/solid.jpg"
size=$(stat -c %s "$covers/c600.jpg")
head -c $((size * 40 / 100)) "$covers/c600.jpg" >"$covers/trunc.jpg"
{ printf '\377\330'; head -c 4096 /dev/urandom; } >"$covers/garbage.jpg"

# DSD (tests/unit/test_dsd.c): 0.5 s of 1 kHz at -6 dBFS (the right channel a
# cosine) from dsd_enc's sigma-delta modulator, at DSD64 (dsd128_1k.dsf:
# DSD128; dsd64_18k.dsf: 18 kHz, for the passband's flatness). dsd64_1k.dff
# holds the same bits as dsd64_1k.dsf. dsd64_odd.dsf has 846727 samples a
# channel: neither a whole 4096-byte block nor a whole 16-sample output frame.
# dsd64_oddframes.dsf has 846736 samples a channel: an odd number (52921) of
# DoP frames, for the markers across a gapless join (test_engine.c).
# dsd_dst.dff is dsd64_1k.dff with CMPR claiming DST; dsd_truncated.dsf is
# dsd64_1k.dsf's first 60%. tagged.dsf is dsd64_1k.dsf with an ID3v2.4 tag (a
# title, an artist and rg_tagged's ReplayGain) appended and the metadata
# pointer set; tagged_cut.dsf is tagged.dsf less its last byte (an interrupted
# copy: the tag runs past the end).
"$dsd_enc" --sine 1000 -6 0.5 64 "$out/dsd64_1k.dsf"
"$dsd_enc" --sine 1000 -6 0.5 64 "$out/dsd64_1k.dff"
"$dsd_enc" --sine 1000 -6 0.5 128 "$out/dsd128_1k.dsf"
"$dsd_enc" --sine 18000 -6 0.5 64 "$out/dsd64_18k.dsf"
"$dsd_enc" --sine 1000 -6 0.3000025 64 "$out/dsd64_odd.dsf"
"$dsd_enc" --sine 1000 -6 0.30000567 64 "$out/dsd64_oddframes.dsf"
head -c $(($(stat -c %s "$out/dsd64_1k.dsf") * 6 / 10)) "$out/dsd64_1k.dsf" >"$out/dsd_truncated.dsf"
python3 -I - "$out" <<'PYDSD'
import struct, sys
from pathlib import Path
root = Path(sys.argv[1])
b = bytearray((root/'dsd64_1k.dff').read_bytes())
p = b.index(b'CMPR')
assert b[p+12:p+16] == b'DSD '
b[p+12:p+16] = b'DST '
(root/'dsd_dst.dff').write_bytes(b)
def syncsafe(n):
    return bytes([(n >> 21) & 127, (n >> 14) & 127, (n >> 7) & 127, n & 127])
def frame(fid, body):
    return fid + syncsafe(len(body)) + b'\0\0' + body
frames = frame(b'TIT2', b'\3DSD Tone') + frame(b'TPE1', b'\3Sigma Delta')
for key, value in [('REPLAYGAIN_TRACK_GAIN', '-6.02 dB'), ('REPLAYGAIN_TRACK_PEAK', '0.5'),
                   ('REPLAYGAIN_ALBUM_GAIN', '-3.50 dB'), ('REPLAYGAIN_ALBUM_PEAK', '0.75')]:
    frames += frame(b'TXXX', b'\3' + key.encode() + b'\0' + value.encode())
tag = b'ID3\4\0\0' + syncsafe(len(frames)) + frames
d = bytearray((root/'dsd64_1k.dsf').read_bytes())
struct.pack_into('<QQ', d, 12, len(d) + len(tag), len(d))
(root/'tagged.dsf').write_bytes(d + tag)
(root/'tagged_cut.dsf').write_bytes((d + tag)[:-1])
PYDSD

# Lyrics (tests/unit/test_tags.c), 2 s of tone each: "First line\nSecond line" as MP4 ©lyr (plain.m4a), Vorbis
# LYRICS (plain.flac, plain.opus), UNSYNCEDLYRICS alone (unsynced.flac), and both (both.flac: UNSYNCEDLYRICS
# "unsynced text" first, then LYRICS, which wins); ID3v2.3 USLT frames, which ffmpeg does
# not write (its "lyrics" becomes a TXXX), added by uslt: UTF-16 with a byte order mark on each string and a
# descriptor "desc" (utf16.mp3, "café\n周杰伦"), and Latin-1 with no descriptor (latin1.mp3, "café"). none.m4a has
# no lyrics; side.m4a has a ©lyr "tag text" and a synced side.lrc beside it, which wins; latin.lrc (beside the
# untagged latin.m4a) is Latin-1 "caf\xe9".
lyr="$out/lyr"
rm -rf "$lyr"
mkdir -p "$lyr"
lyrtone() { # <codec> <outfile> [ffmpeg options...]
	local codec=$1 dst=$2 rate=44100
	shift 2
	[ "$codec" = libopus ] && rate=48000
	ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=$rate:d=2" -c:a "$codec" "$@" "$dst"
}
uslt() { # <in> <out> <encoding 0 or 1>: the v2.3 tag of <in> with a USLT frame added
	python3 -I - "$@" <<'PY'
import struct, sys

src, dst, enc = sys.argv[1], sys.argv[2], int(sys.argv[3])
data = open(src, "rb").read()
assert data[:3] == b"ID3" and data[3] == 3 and data[5] == 0, "a plain ID3v2.3 tag"
ss = lambda b: b[0] << 21 | b[1] << 14 | b[2] << 7 | b[3]
end = 10 + ss(data[6:10])
pos, frames = 10, b""
while pos + 10 <= end and data[pos] != 0:
    size = struct.unpack(">I", data[pos + 4:pos + 8])[0]
    frames += data[pos:pos + 10 + size]
    pos += 10 + size
if enc == 1:
    body = b"\x01eng" + "desc".encode("utf-16") + b"\0\0" + "café\n周杰伦".encode("utf-16")
else:
    body = b"\x00eng\x00" + "café".encode("latin-1")
frames += b"USLT" + struct.pack(">I", len(body)) + b"\0\0" + body
n = len(frames)
size = bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])
open(dst, "wb").write(data[:6] + size + frames + data[end:])
PY
}
lyrics=$'First line\nSecond line'
lyrtone aac "$lyr/plain.m4a" -metadata lyrics="$lyrics"
lyrtone flac "$lyr/plain.flac" -metadata LYRICS="$lyrics"
lyrtone flac "$lyr/unsynced.flac" -metadata UNSYNCEDLYRICS="$lyrics"
lyrtone flac "$lyr/both.flac"
metaflac --set-tag="UNSYNCEDLYRICS=unsynced text" --set-tag="LYRICS=$lyrics" "$lyr/both.flac"
lyrtone libopus "$lyr/plain.opus" -b:a 64k -metadata LYRICS="$lyrics"
lyrtone libmp3lame "$tmp/lyr.mp3" -b:a 128k -id3v2_version 3 -metadata title=Lyrics
uslt "$tmp/lyr.mp3" "$lyr/utf16.mp3" 1
uslt "$tmp/lyr.mp3" "$lyr/latin1.mp3" 0
lyrtone aac "$lyr/none.m4a"
lyrtone aac "$lyr/side.m4a" -metadata lyrics='tag text'
printf '[00:00.50]one\n[00:01.50]two\n' >"$lyr/side.lrc"
lyrtone aac "$lyr/latin.m4a"
printf 'caf\351' >"$lyr/latin.lrc"

# ID3 chapters (tests/unit/test_decoders.c), 2 s of tone each: chap_v23.mp3 and chap_v24.mp3 have two CHAP frames, the
# second added first so that the order is by start: "Intro" (a TIT2, UTF-16 in v2.3) at 0 ms and an untitled one at
# 1500 ms.
chap() { # <in> <out> <ver 3 or 4>: the tag of <in> with two CHAP frames added
	python3 -I - "$@" <<'PY'
import struct, sys

src, dst, ver = sys.argv[1], sys.argv[2], int(sys.argv[3])
data = open(src, "rb").read()
assert data[:3] == b"ID3" and data[3] == ver and data[5] == 0, "a plain ID3 tag of that version"
ss = lambda b: b[0] << 21 | b[1] << 14 | b[2] << 7 | b[3]
unss = lambda n: bytes([n >> 21 & 127, n >> 14 & 127, n >> 7 & 127, n & 127])
end = 10 + ss(data[6:10])
pos, frames = 10, b""
while pos + 10 <= end and data[pos] != 0:
    size = ss(data[pos + 4:pos + 8]) if ver == 4 else struct.unpack(">I", data[pos + 4:pos + 8])[0]
    frames += data[pos:pos + 10 + size]
    pos += 10 + size
def frame(typ, body):
    return typ + (unss(len(body)) if ver == 4 else struct.pack(">I", len(body))) + b"\0\0" + body
def chap(eid, start, end_ms, sub):
    return frame(b"CHAP", eid + b"\0" + struct.pack(">IIII", start, end_ms, 0xffffffff, 0xffffffff) + sub)
tit = frame(b"TIT2", b"\x03Intro" if ver == 4 else b"\x01" + "Intro".encode("utf-16"))
frames += chap(b"ch2", 1500, 2000, b"") + chap(b"ch1", 0, 1500, tit)
n = len(frames)
open(dst, "wb").write(data[:6] + unss(n) + frames + data[end:])
PY
}
lyrtone libmp3lame "$tmp/chap_v23.mp3" -b:a 128k -id3v2_version 3 -metadata title=Chapters
lyrtone libmp3lame "$tmp/chap_v24.mp3" -b:a 128k -id3v2_version 4 -metadata title=Chapters
chap "$tmp/chap_v23.mp3" "$out/chap_v23.mp3" 3
chap "$tmp/chap_v24.mp3" "$out/chap_v24.mp3" 4

# A book's series (tests/unit/test_tags.c), 0.5 s of tone each. mp4_items.py adds the items ffmpeg's mov muxer
# cannot write: mvn.m4b has ©mvn "The First Law" + ©mvi 2 (and a ©grp "Wrong", which they outrank); free.m4b has
# freeform SERIES "Malazan" (mean com.apple.iTunes) + series-part "1.5" (in lower case, under another mean); grp.m4b
# has a ©grp "The Heroes Set" alone. series.flac has SERIES=Dune + SERIES-PART=2/5 (and GROUPING=Wrong);
# movement.flac MOVEMENTNAME=Mistborn + MOVEMENT=3; none.flac a title alone.
ser="$out/series"
rm -rf "$ser"
mkdir -p "$ser"
sertone() { # <codec> <outfile> [ffmpeg options...]
	local codec=$1 dst=$2
	shift 2
	ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=0.5" -c:a "$codec" "$@" "$dst"
}
mp4_items() { python3 -I "$(dirname "$0")/mp4_items.py" "$@"; }
sertone aac "$tmp/mvn.m4b" -metadata grouping='Wrong'
mp4_items "$tmp/mvn.m4b" "$ser/mvn.m4b" 'text:©mvn=The First Law' 'int16:©mvi=2'
sertone aac "$tmp/free.m4b"
mp4_items "$tmp/free.m4b" "$ser/free.m4b" 'free:com.apple.iTunes:SERIES=Malazan' 'free:org.example:series-part=1.5'
sertone aac "$ser/grp.m4b" -metadata grouping='The Heroes Set'
sertone flac "$ser/series.flac" -metadata SERIES=Dune -metadata SERIES-PART=2/5 -metadata GROUPING=Wrong
sertone flac "$ser/movement.flac" -metadata MOVEMENTNAME=Mistborn -metadata MOVEMENT=3
sertone flac "$ser/none.flac" -metadata TITLE=None

# The library tree for the scanner tests (tests/unit/test_scan.c), made
# afresh each time: 0.5 s encodes tagged with -metadata. A scan finds 11 tracks (including rg_tagged.flac)
# in 8 albums by 8 artists and 4 book files in 3 books (Book: part1.m4a and
# part2.mp3; Book 2: book2.m4b; Chaptered: chaptered.m4b, aac_22k.m4b's three
# chapters One, Two and Three at 0, 2 and 4 s), and broken/garbage.flac fails; .hidden,
# cover.jpg and notes.txt are never indexed. Mojibake/track5 is an untagged
# m4a with no extension; the books have no artist. Artist A/One's tracks and
# Abbey Road embed c600.jpg; Untagged/folder.jpg is garbage. Genres: One
# Rock, Abbey Road rock (the same genre), Hits and Greatest Pop.
# playlists/mix.m3u8 (a BOM, CRLF) lists One 2 (relative), Come Together
# (/sdcard/...), Hit X (a drive letter and backslashes), a URL and a missing
# file: it plays three tracks, with one not found.
lib="$out/lib"
rm -rf "$lib"
mkdir -p "$lib/Artist A/One" "$lib/Artist B/One" "$lib/Compilations/Hits" "$lib/The Beatles/Abbey Road" \
	"$lib/Étienne/Été" "$lib/10cc/Greatest" "$lib/Mojibake" "$lib/.hidden" "$lib/Audiobooks/Book" "$lib/Untagged" \
	"$lib/broken" "$lib/playlists" "$lib/Audiobooks/Chaptered"
half() { # <codec> <outfile> [ffmpeg options...]: 0.5 s of tone
	local codec=$1 dst=$2
	shift 2
	ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=0.5" -c:a "$codec" "$@" "$dst"
}
for n in 1 2; do
	ff -f lavfi -i "aevalsrc=$(sine 440)|$(sine 660):s=44100:d=0.5" -i "$covers/c600.jpg" \
		-map 0:a -map 1:v -c:a aac -c:v copy -disposition:v:0 attached_pic \
		-metadata title="One $n" -metadata artist='Artist A' -metadata album_artist='Artist A' \
		-metadata album=One -metadata date=2001 -metadata track=$n -metadata genre=Rock "$lib/Artist A/One/0$n.m4a"
done
half aac "$lib/Artist B/One/01.m4a" -metadata title='Other One' -metadata artist='Artist B' \
	-metadata album_artist='Artist B' -metadata album=One -metadata track=1
half aac "$lib/Compilations/Hits/01.m4a" -metadata title='Hit X' -metadata artist=X -metadata album=Hits \
	-metadata track=1 -metadata genre=Pop
half aac "$lib/Compilations/Hits/02.m4a" -metadata title='Hit Y' -metadata artist=Y -metadata album=Hits \
	-metadata track=2 -metadata genre=Pop
half flac "$lib/The Beatles/Abbey Road/01.flac" -metadata title='Come Together' -metadata artist='The Beatles' \
	-metadata album='Abbey Road' -metadata genre=rock
metaflac --import-picture-from="$covers/c600.jpg" "$lib/The Beatles/Abbey Road/01.flac"
half libmp3lame "$lib/Étienne/Été/01.mp3" -b:a 128k -metadata title='Soleil' -metadata artist='Étienne' \
	-metadata album='Été'
half aac "$lib/10cc/Greatest/01.m4a" -metadata title="I'm Not in Love" -metadata artist=10cc -metadata album=Greatest \
	-metadata genre=Pop
half aac "$lib/Mojibake/track5" -f mp4
cp "$tmp/cover.jpg" "$lib/Mojibake/cover.jpg"
echo 'not audio' >"$lib/Mojibake/notes.txt"
half aac "$lib/.hidden/x.m4a" -metadata title=Hidden
half aac "$lib/Audiobooks/Book/part1.m4a" -metadata title='Part 1' -metadata album=Book
half libmp3lame "$lib/Audiobooks/Book/part2.mp3" -b:a 128k -metadata title='Part 2' -metadata album=Book -metadata track=2
half aac "$lib/Audiobooks/Book/book2.m4b" -metadata title='Book 2' -metadata album='Book 2'
book "$lib/Audiobooks/Chaptered/chaptered.m4b" -metadata album=Chaptered -metadata genre=Audiobook
half pcm_s16le "$lib/Untagged/song.wav"
cp "$out/rg_tagged.flac" "$lib/Untagged/rg_tagged.flac"
cp "$covers/garbage.jpg" "$lib/Untagged/folder.jpg"
cp "$out/garbage.flac" "$lib/broken/garbage.flac"
printf '\357\273\277#EXTM3U\r\n#EXTINF:1,Artist A - One 2\r\n../Artist A/One/02.m4a\r\n%s\r\n%s\r\n%s\r\n%s\r\n%s\r\n%s\r\n' \
	'#EXTINF:1,The Beatles - Come Together' '/sdcard/The Beatles/Abbey Road/01.flac' '#EXTINF:1,X - Hit X' \
	'C:\Compilations\Hits\01.m4a' 'http://example.com/stream.mp3' '../Missing/gone.flac' >"$lib/playlists/mix.m3u8"

echo "fixtures ready: $out"
