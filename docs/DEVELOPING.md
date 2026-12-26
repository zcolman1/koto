# Developing koto

This is the guide for building and testing koto. For installing and using it, see the
[README](../README.md).

koto used to be called r1player; some internal names (the D-Bus name, the overlay folder,
the state file headers) still use the old name. Measured device facts are in
`docs/device-notes.md`.

## What gets built

| Output | What it is |
|---|---|
| `build/target/koto` | koto itself (C + LVGL 9). The image installs it as `/usr/bin/koto`. |
| `build/target/r1helper` | The network helpers in one binary (Rust), which runs as the name it is started under: |
| `build/target/r1spot` | - Spotify (vendored librespot); a link to it, as the next three |
| `build/target/r1tidal` | - TIDAL, over r1spot's protocol (`spotify/src/tidal/`) |
| `build/target/r1send` | - LocalSend receiver |
| `build/target/r1net` | - Fetcher for podcasts, radio search, covers and Last.fm |
| `build/koto.upt` | The firmware image: stock firmware + koto, ready for update from SD |

`make host` builds the same programs for the PC (SDL window), for the host checks.

## Prerequisites (Arch Linux)

```bash
sudo pacman -S --needed squashfs-tools cdrtools p7zip fakeroot qemu-user python-pytest \
    python-cryptography imagemagick
```

The host build and the tests also use SDL2, alsa-lib, fdk-aac, opusfile and dbus (through
`pkg-config`), Docker (for the cross toolchain), rustup, and for `make fixtures` ffmpeg (with
libmp3lame, libvorbis and libopus), flac, libjpeg-turbo's `jpegtran` and ImageMagick. `make sysroot`
needs autoconf, automake and libtool, `make pot` needs gettext, and `make release` needs openssl.

Submodules (LVGL and dr_libs):

```bash
git submodule update --init
```

LVGL is the pinned upstream commit plus the patches in `third_party/lvgl-patches`, applied by
`tools/lvgl_patch.sh` when `make` starts.

Rust: the helpers build with `nightly-2026-10-18` and the `rust-src` component
(`spotify/rust-toolchain.toml`); the target build uses `-Zbuild-std`. rustup installs the
toolchain on first use.

The stock firmware is not part of this repository. The image build and some tests look for it at
`../r1-2.0.upt`, HiBy's R1 firmware **2.0** (override with `R1_STOCK_UPT=/path/to/r1.upt`). Tests that need it are skipped when
it is missing. The touch-driver and bluealsa patchers (`tools/packer/patch_touch.py`,
`tools/packer/patch_bluealsa.py`) check the md5 of the stock files they patch and refuse any
other stock image.

### Release credentials

The helper build encrypts each service's key and secret separately with
ChaCha20-Poly1305. The helper also contains the decryption keys, so anyone
with the firmware can recover the credentials. The image check uses Python's
`cryptography` package to verify both pairs and reject plaintext credentials.

### Last.fm API key

Scrobbling needs a Last.fm API key. Put it in `lastfm.key` at the repository root (gitignored):
the key on line 1, the secret on line 2. Without it, `r1net` is built without a key and Last.fm
sign-in answers `no_key`. Register your own key at last.fm/api if you build from source.

### Tidal API key

Tidal's OAuth client credentials live in `tidal.key` at the
repository root (gitignored): the client id on line 1, the client secret on line 2.
Without the file, TIDAL's sign-in shows
"Couldn't load". `docs/tidal-api.md` has the endpoints.

## Cross toolchain

```bash
toolchain/build.sh        # needs Docker; ~10 min; installs ~/x-tools/mipsel-r1-linux-gnu
```

crosstool-ng 1.26.0 in a Debian 12 container: GCC 7.5.0, binutils 2.31.1, Linux 4.4 headers,
MIPS32r2 little-endian hard-float. **glibc 2.19**: ct-ng 1.26 does not offer the device's 2.22,
and 2.19 is the nearest version that is not newer, so everything built here runs on the device.
glibc's minimum kernel is pinned to 3.10 (the device runs 4.4.94).

`tools/check_glibc.sh <elf> 2.22` fails if a binary needs a newer glibc symbol (set `READELF` to
the cross readelf); `make target` runs it.

## Sysroot and fixtures

```bash
make sysroot     # target headers and libraries (see below)
make fixtures    # generates test audio into build/fixtures (make test does this too)
```

`tools/sysroot.sh` downloads alsa-lib, libogg 1.3.6, opus 1.6.1, opusfile 0.12 and fdk-aac 2.0.1
(cached in `~/.cache/r1player-sysroot`), checks them against `tools/sysroot.sha256` and skips
libraries already built. Opus and opusfile use fixed-point arithmetic on the target; the Ogg/Opus
libraries are linked statically. fdk-aac is rebuilt with a MIPS `clz` patch
(`tools/patches/fdk-aac-2.0.1-clz.patch`) and shipped in the image in place of the stock
`libfdk-aac.so.2`. The stock `libdbus-1.so.3` is taken from `R1_STOCK_UPT`.

## Build and test

```bash
make host        # SDL build for the PC
make target      # MIPS build for the R1 (also checks the glibc ABI)
make test        # unit tests with ASan/UBSan, plus the Rust helpers' cargo tests
make check       # make test + every tests/host check, in parallel
make image       # build/koto.upt (needs make sysroot and the stock r1.upt)
```

`make check` calls `tools/check.sh [-j N] [--host-only|--unit-only]`: logs go to
`build/check/<name>.log`, and it ends with a pass/fail table and the wall time.
`build/test/unit_tests <suite>...` runs only the named unit suites.

The packer and the other tools have their own tests:

```bash
python -m pytest tools/packer tools/tests -q
```

## The firmware image

`make image` runs `tools/packer/pack.py` on the stock `r1.upt` with one overlay and the built
binaries:

- `tools/packer/overlays/r1player`:
  - `S90adb` starts ADB at boot (stock ships `T90adb`, which `rcS` never runs), but only while
    `/usr/data/enableadb` exists. Settings > System > ADB makes and removes that file; a fresh
    install has ADB off.
  - `S92_03_start_music_player` runs `/usr/bin/koto.sh` in place of the stock player, and at
    shutdown stops it before init unmounts `/data`.
  - `/usr/bin/koto.sh` starts koto and falls back to the stock player (see "Automatic fallback"
    in the README; the details are in the script's header).
  - `S80_bt_init` is a no-op: koto runs Bluetooth itself.
  - a D-Bus policy for koto.
- staged binaries: koto, r1helper (with the overlay's links r1spot, r1tidal, r1send and r1net), the rebuilt libfdk-aac, the patched touch driver
  and bluealsa, and the fdk-aac notice.

The rootfs is unpacked, overlaid and repacked inside one `fakeroot` session, so owners, device
nodes and symlinks survive; the stock kernel is copied unchanged. Each `--overlay` directory
mirrors the rootfs from `/`. Overlay files are installed as root:root; directories that already
exist keep their stock mode. `--max-rootfs-bytes N` refuses an image whose rootfs would not fit
the flash partition. `--drop PATH` leaves a stock file out (the Makefile's `STOCK_DROP`, for room).
The packer keeps stock's `ota_compatibility.in` and never adds one. The packer refuses any image that is not an R1 firmware.

An ADB-only image (stock plus ADB at every boot, for development only) is useful for exploring the device:

```bash
python tools/packer/pack.py --stock ../r1-2.0.upt --out build/r1-adb.upt \
    --overlay tools/packer/overlays/adb
```

To flash any image: copy it to the root of the SD card **named `r1.upt`**, then use update from
SD card (koto: Settings > System > Update from SD card). To recover, flash the stock `r1.upt` the
same way.

About shows the version and the build date, from `build/version.h`: `git describe --tags --match
'v[0-9]*' --always --dirty` without the leading `v`. Tag a release `v1.0.0` (annotated) and About
shows `1.0.0`; commits after it show `1.0.0-3-gabc1234`; with no such tag, the commit's hash.
`-dirty` means tracked files had uncommitted changes. `version.h` is rewritten only when its text
changes, so `system.o` rebuilds by itself when the commit moves.

`make image` refuses a tree with uncommitted changes. For a trial image, `make image ALLOW_DIRTY=1`.

Koto's Update from SD card checks the whole `r1.upt` before recovery sees it (`src/core/uptcheck.c`):
the ISO layout, exactly the kernel and SquashFS rootfs within their partitions, and every MD5
the format carries. Stock LZO images identify the R1 in `usr/resource/config.json`. Custom images
such as Hydos can omit that file if `ota_v0/ota_compatibility.in` contains exactly
`compatibility=hiby_r1_x1600_auto_rf_auto`. Gzip SquashFS requires this marker. When both device
identifiers are present they must agree. An unreadable config still fails the check. The marker
identifies the model family and does not verify the hardware revision or publisher.

## Releases and updates over Wi-Fi

koto updates itself from this repository's GitHub releases (`src/app/update.c`,
`spotify/src/net/update.rs`). A release needs two files, under exactly these names:

- `r1.upt`, the image.
- `update.txt`, its version, size and SHA-256, with an Ed25519 signature. koto reads
  `releases/latest/download/update.txt`, checks the signature against the public key it was built
  with, then downloads `releases/download/v<version>/r1.upt` and checks its hash.

To make a release:

```bash
git tag -a v0.10.0 -m "koto 0.10.0"
make release     # make image, then build/release/{r1.upt,update.txt}
git push origin v0.10.0
gh release create v0.10.0 build/release/r1.upt build/release/update.txt
```

Create the release with both files at once. A release marked as a pre-release is not offered, as
GitHub's "latest" leaves it out; the version must be `x.y.z`.

The private key is `~/.config/koto/update-key.pem` (or `$KOTO_UPDATE_KEY`), made once by
`tools/release.py keygen`. **Keep a copy, and never commit it.** An installed koto takes only updates
signed with the key it was built with: if the key is lost, everyone has to update from the SD card
once. If it leaks, make a new key, put its public half in `update.rs`, and sign one last release with
the old key. A fork needs its own key and its own `BASE` address in `update.rs`.

`tests/host/check_update.py` runs the whole path against a local server.

## Running on the device

The device needs a koto image with ADB switched on (Settings > System > ADB; it is off by default). Then:

```bash
make target
tools/deploy.sh build/target/koto              # run in the foreground over ADB
tools/deploy.sh --detach build/target/koto     # survives the cable leaving; log in /data/koto/koto.log
tools/deploy.sh --restore                          # reboot the R1
```

`deploy.sh` pushes the binary to `/tmp`, stops the start scripts (`koto.sh` would restart the
player; the stock `hiby_player.sh` reboots the device as soon as the player exits), stops the
running player and runs the binary. Every `R1_*` variable in the host environment is passed on to
it.

## The rename from r1player

The player was called r1player. The image installs it as `/usr/bin/koto`, started by
`/usr/bin/koto.sh`. Its folders are `/data/koto` on the device (settings, places, Wi-Fi networks,
the Spotify and TIDAL logins, the log `koto.log`) and `.koto` on the card (`library.db`, `user.db`, covers).
On its first start koto moves `/data/r1player` and the card's `.r1player` there, once: a
whole-folder rename before anything is opened, never over a koto folder that holds anything
(`fs_move_old_dir`, `src/core/fsutil.c`). It does the same in `koto.sh` and in
`deploy.sh --detach`. `/data/r1player` stays as a link to `/data/koto`; the card (exFAT) takes no
link. So a build from before the rename, run after the move, finds its settings but no library:
it rescans the card into a new, empty `.r1player`, and the two folders then go their own ways
(favourites, plays and places made there stay there).

## Trademarks and credits

Spotify is a trademark of Spotify AB. This project is not affiliated with, endorsed by or
sponsored by Spotify. The Spotify logo (on Online, the Spotify page and Now Playing) is Spotify's
own icon from its design guidelines (https://developer.spotify.com/documentation/design), drawn
into the icon font by `tools/fonts/own_icons.py`.
TIDAL is a trademark of its owner. This project is not affiliated with, endorsed by or sponsored by
TIDAL. The TIDAL mark (on Online, the TIDAL page and Now Playing) is drawn for koto, also in
`tools/fonts/own_icons.py`.
