# koto build.
#   make host        SDL build for the PC:     build/host/{r1probe,koto,evrate}
#   make target      MIPS build for the R1:    build/target/{r1probe,koto,evrate} (+ check-abi)
#   make test        host unit tests with ASan/UBSan (generates the fixtures first) and the Rust helpers' cargo tests;
#                    build/test/unit_tests <suite>... runs only the named suites (test_main.c)
#   make check       everything make test runs + every tests/host check, in parallel (tools/check.sh): the
#                    full run, once, at the end of a piece of work
#   make sysroot     build/sysroot (target only): alsa-lib, static libogg/libopus/libopusfile,
#                    fdk-aac 2.0.1 headers and libfdk-aac.so.2 rebuilt with the MIPS clz
#                    (shipped in the image), the stock libdbus-1.so.3 from R1_STOCK_UPT
#                    (default ../r1-2.0.upt), and the stock libfdk-aac.so.2 apart, in
#                    build/fdk-stock, for A/B checks
#   make release     at a tag v<x.y.z>: build/release/{r1.upt,update.txt}, signed, to attach to the GitHub release
#   make fixtures    generate test audio into build/fixtures
# R1_COLOR_DEPTH (16 or 32) must match the device framebuffer.
# Builds use every core (-j below); pass -j1 to see a failing compile's output alone.

MAKEFLAGS += -j$(shell nproc)

R1_COLOR_DEPTH ?= 16
TOOLCHAIN ?= $(HOME)/x-tools/mipsel-r1-linux-gnu
CROSS ?= $(TOOLCHAIN)/bin/mipsel-r1-linux-gnu-
DEVICE_GLIBC := 2.22

HOST_CC ?= cc
TARGET_CC := $(CROSS)gcc
# gcc-ar, not ar: the archive's index must see into LTO objects.
TARGET_AR := $(CROSS)gcc-ar
TARGET_STRIP := $(CROSS)strip
TARGET_READELF := $(CROSS)readelf

COMMON_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 -Wall -Wextra -I. -Ithird_party/lvgl -Ithird_party/dr_libs \
	-isystem third_party/jpeg \
	-DLV_CONF_INCLUDE_SIMPLE -DR1_COLOR_DEPTH=$(R1_COLOR_DEPTH) -MMD -MP
# PERF=1: build LVGL's FPS/CPU monitor in (it keeps the refresh timer awake at idle, so off by default).
ifdef PERF
COMMON_CFLAGS += -DR1_PERF_MONITOR
endif
# Opus: the host's float libopus + opusfile; the target links the fixed-point
# static ones that make sysroot builds (only .a files there, so nothing dynamic).
HOST_OPUS_CFLAGS := $(shell pkg-config --cflags opusfile)
HOST_OPUS_LDLIBS := $(shell pkg-config --libs opusfile)
HOST_CFLAGS := $(COMMON_CFLAGS) -DR1_HOST -O2 -g $(shell sdl2-config --cflags) $(shell pkg-config --cflags fdk-aac) $(HOST_OPUS_CFLAGS) \
	$(shell pkg-config --cflags dbus-1)
HOST_ALSA_CFLAGS := $(shell pkg-config --cflags alsa)
HOST_LDLIBS := $(shell sdl2-config --libs) -lm
HOST_ALSA_LDLIBS := $(shell pkg-config --libs alsa) -lpthread -lm
# AAC: the host's fdk-aac; the target links the libfdk-aac.so.2 that make
# sysroot rebuilds (fdk-aac 2.0.1 with the MIPS clz, the stock version and
# ABI), which the image installs over the stock file.
HOST_FDK_CFLAGS := $(shell pkg-config --cflags fdk-aac)
HOST_FDK_LDLIBS := $(shell pkg-config --libs fdk-aac)
# D-Bus: the host's libdbus; the target links the stock libdbus-1.so.3 (dbus
# 1.12.16, from make sysroot) with the headers vendored in third_party/dbus.
HOST_DBUS_CFLAGS := $(shell pkg-config --cflags dbus-1)
HOST_DBUS_LDLIBS := $(shell pkg-config --libs dbus-1)
SYSROOT := build/sysroot
# The target alone is optimized as one program (-flto: GCC 7, so the link is given its number of jobs) and keeps only
# the sections something reaches. Not the host's or the tests' builds: the unit tests' -Wl,--wrap cannot reach a call
# LTO has inlined. The link repeats what code generation needs: LTO compiles there.
TARGET_ARCH_FLAGS := -march=mips32r2 -mno-shared -mplt -O2
TARGET_LTO := -flto
TARGET_CFLAGS := $(COMMON_CFLAGS) -DR1_TARGET $(TARGET_ARCH_FLAGS) $(TARGET_LTO) -ffunction-sections -fdata-sections -isystem $(SYSROOT)/usr/include -isystem $(SYSROOT)/usr/include/opus -isystem third_party/dbus
TARGET_LDFLAGS := $(TARGET_ARCH_FLAGS) $(TARGET_LTO:-flto=-flto=$(shell nproc)) -Wl,--gc-sections -Wl,-O1 -L$(SYSROOT)/usr/lib
TARGET_LDLIBS := -lm
TARGET_ALSA_LDLIBS := -lasound -lpthread -lm
TARGET_FDK_LDLIBS := -lfdk-aac
TARGET_OPUS_LDLIBS := -lopusfile -lopus -logg
TARGET_DBUS_LDLIBS := -ldbus-1
TEST_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -D_FILE_OFFSET_BITS=64 -Wall -Wextra -I. -Ithird_party/dr_libs -isystem third_party/jpeg \
	-O1 -g -fsanitize=address,undefined \
	-fno-omit-frame-pointer -MMD -MP $(HOST_FDK_CFLAGS) $(HOST_OPUS_CFLAGS) $(HOST_DBUS_CFLAGS)
TEST_CFLAGS += -Ithird_party/lvgl -DLV_CONF_INCLUDE_SIMPLE -DR1_COLOR_DEPTH=$(R1_COLOR_DEPTH)
ifdef PERF
TEST_CFLAGS += -DR1_PERF_MONITOR
endif

# LVGL is the pinned upstream commit plus third_party/lvgl-patches (tools/lvgl_patch.sh).
ifneq ($(shell tools/lvgl_patch.sh 1>&2; echo $$?),0)
$(error tools/lvgl_patch.sh failed)
endif
LVGL_SRCS := $(shell find third_party/lvgl/src -name '*.c')
CORE_SRCS := $(wildcard src/core/*.c)
# output_capture.c is the unit tests' sink: it is never linked into the app.
# sonic (speed, in the DSP chain) is vendored code: no -Wall -Wextra. It is
# compiled through sonic_adapter.c, which includes sonic.c (one local patch:
# third_party/sonic/VERSION).
SONIC_SRC := src/engine/sonic_adapter.c
ENGINE_SRCS := $(filter-out src/engine/output_alsa.c src/engine/output_bt.c src/engine/output_capture.c $(SONIC_SRC),$(wildcard src/engine/*.c)) \
	$(SONIC_SRC)
# Need alsa-lib: linked into the app. The unit tests link only output_alsa.c (its constructor, never an open).
ALSA_SRCS := src/engine/output_alsa.c src/engine/output_bt.c src/device/volume_alsa.c src/device/btsink.c
DEVICE_SRCS := src/device/volume.c src/device/keys.c src/device/touchpanel.c src/device/uevent.c src/device/battery.c src/device/jack.c src/device/rtc.c src/device/power.c src/device/child.c src/device/radio.c src/device/storage.c src/device/usbgadget.c src/device/hidkeys.c src/device/otgnak.c src/device/panelcal.c \
	src/device/uacnode.c src/device/charger.c src/device/wpactrl.c src/device/wpajoin.c \
	src/device/btdbus.c src/device/btstack.c src/device/btstack_fake.c src/device/aap.c \
	src/device/wifistack.c src/device/wifistack_fake.c
# Apple's ALAC decoder (third_party/alac, unchanged) is vendored code: no
# -Wall -Wextra, and no multi-character constant warnings (ALACAudioTypes.h's
# 'alac'). -fwrapv: its predictor's signed arithmetic, which corrupt input can
# overflow, wraps by definition. EndianPortable.c is not built (VERSION).
# src/decoders/alac_frame.c, our C port of its frame layer, is ours.
ALAC_SRCS := $(filter-out third_party/alac/EndianPortable.c,$(wildcard third_party/alac/*.c))
ALAC_QUIET := -Wno-multichar -fwrapv
DECODER_SRCS := $(wildcard src/decoders/*.c) $(ALAC_SRCS)
# The library index and SQLite (built with SQLITE_FLAGS, without -Wall -Wextra).
# stb_vorbis (src/decoders/vendor_impl.c) and stb_image (tests/unit/stb_image_ref.c,
# the tests' reference decoder only) are vendored code too: no -Wall -Wextra.
SQLITE_SRC := third_party/sqlite/sqlite3.c
STB_SRC := tests/unit/stb_image_ref.c
VENDOR_SRC := src/decoders/vendor_impl.c
# IJG libjpeg 9f's decompressor (third_party/jpeg/VERSION), JPEG covers at a
# reduced scale: vendored code, no -Wall -Wextra. Its memory module is ours
# (src/library/thumb_jmem.c), and our files include its headers through
# -isystem third_party/jpeg.
JPEG_SRCS := $(wildcard third_party/jpeg/*.c)
# libspng 0.7.4 inflating with miniz 3.1.2 (their VERSION files), PNG covers a row at a time
# (src/library/thumb_png.c): vendored code, no -Wall -Wextra, both with PNG_FLAGS (spng.c includes
# miniz.h, whose options must match miniz.c's). Their asserts are compiled out (none in spng.c; miniz's
# MZ_ASSERTs check its own state), as dr_libs' are.
PNG_SRCS := third_party/spng/spng.c third_party/miniz/miniz.c
PNG_FLAGS := -DSPNG_USE_MINIZ -DSPNG_STATIC -DSPNG_DISABLE_OPT -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_APIS \
	-DNDEBUG -isystem third_party/miniz
# The host's glibc makes memchr(const void *) return const void *, which spng.c assigns to a pointer to its own
# buffer (as sqlite3.c does with strrchr).
PNG_HOST_QUIET := -Wno-discarded-qualifiers
# stb_vorbis asserts on damaged files (seek_to_sample_coarse): compiled out, the callers guard instead.
VENDOR_DEFS := -DNDEBUG
UI_SRCS := $(wildcard src/ui/*.c) $(wildcard src/ui/fonts/*.c)
LIBRARY_SRCS := $(wildcard src/library/*.c) $(SQLITE_SRC) $(JPEG_SRCS) $(PNG_SRCS)
SQLITE_FLAGS := -DSQLITE_THREADSAFE=2 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_DQS=0 \
	-DSQLITE_OMIT_DEPRECATED -DSQLITE_OMIT_SHARED_CACHE -DSQLITE_DEFAULT_WAL_SYNCHRONOUS=1
NO_WARN := -Wall -Wextra
# The host's glibc makes strrchr(const char *) return const char *, which
# sqlite3.c assigns to a char * (it writes only through its own buffer).
SQLITE_HOST_QUIET := -Wno-discarded-qualifiers
EVRATE_SRCS := src/tools/evrate.c src/tools/evrate_count.c src/probe/ratemeter.c
PROBE_SRCS := src/probe/main.c src/probe/fbinfo.c src/probe/ratemeter.c src/device/display.c src/device/panelcal.c src/device/prof.c src/core/uigate.c src/device/touchpanel.c src/ui/nighttint.c
APP_SRCS := src/app/main.c src/app/alive.c src/app/player.c src/app/folder.c src/app/state.c src/app/playpoint.c src/app/playcount.c src/app/listen.c src/app/bookmark.c src/app/book.c src/app/chapters.c src/app/sleeptimer.c src/app/sleep.c src/app/bookspeed.c src/app/sound.c src/app/eqstore.c src/app/eqimport.c src/app/standby.c src/app/btpolicy.c src/app/bt.c src/app/wifi.c src/app/clicks.c src/app/keyrepeat.c src/app/keybind.c src/app/keyact.c src/app/clock.c src/app/duties.c src/app/system.c src/app/sysrules.c src/app/dacpump.c src/app/usbdac.c src/app/btdacvol.c src/app/btdac.c src/app/spstream.c src/app/spotify.c src/app/spcovers.c src/app/sprules.c src/app/lsend.c src/app/lsrules.c src/app/fileop.c src/app/filemove.c src/app/podnet.c src/app/podcasts.c src/app/podlogic.c src/app/lastfm.c src/app/lastfmlogic.c src/app/update.c src/app/updlogic.c src/app/radiologic.c src/app/radiostream.c src/app/radio.c src/app/amblogic.c src/app/recapsnd.c src/app/recapsound.c src/app/ambient.c src/device/display.c src/device/prof.c $(DEVICE_SRCS) $(ALSA_SRCS) $(CORE_SRCS) $(ENGINE_SRCS) $(DECODER_SRCS) $(LIBRARY_SRCS) $(UI_SRCS) src/app/night.c
TEST_SRCS := tests/unit/test_main.c src/app/corewait.c tests/unit/test_ratemeter.c tests/unit/test_lang.c \
	tests/unit/test_focus.c \
	tests/unit/test_msgq.c tests/unit/test_loop.c tests/unit/test_pcm.c tests/unit/test_resample.c tests/unit/test_decoders.c tests/unit/test_mp4.c tests/unit/test_aac.c tests/unit/test_adts.c tests/unit/test_alac.c tests/unit/test_dsd.c tests/unit/test_ogg.c tests/unit/test_playqueue.c tests/unit/test_xfade.c tests/unit/test_ambient.c tests/unit/test_engine.c tests/unit/test_output_bt.c tests/unit/test_output_alsa.c \
	tests/unit/test_volume.c tests/unit/test_keys.c tests/unit/test_touchpanel.c tests/unit/test_folder.c tests/unit/test_evrate.c tests/unit/test_state.c tests/unit/test_playpoint.c tests/unit/test_playcount.c tests/unit/test_listen.c tests/unit/test_utf8.c tests/unit/test_tags.c tests/unit/test_text.c tests/unit/test_library.c tests/unit/test_scan.c tests/unit/test_ui_pure.c tests/unit/test_kbdlogic.c tests/unit/test_vlist.c tests/unit/test_thumb.c tests/unit/test_thumb_png.c $(STB_SRC) tests/unit/test_prefs.c tests/unit/test_swipe.c tests/unit/test_nav.c tests/unit/test_userdata.c tests/unit/test_bookmark.c tests/unit/test_dirlist.c tests/unit/test_fname.c tests/unit/test_folderpath.c tests/unit/test_m3u.c tests/unit/test_lrc.c tests/unit/test_plfile.c tests/unit/test_search.c tests/unit/test_dsp.c tests/unit/test_dsp_fixed.c tests/unit/test_standby.c tests/unit/test_btpolicy.c tests/unit/test_wpactrl.c tests/unit/test_btdbus.c tests/unit/test_btstack.c tests/unit/test_wifistack.c tests/unit/test_clicks.c tests/unit/test_keyrepeat.c tests/unit/test_device.c tests/unit/test_clock.c tests/unit/test_zones.c tests/unit/test_fsutil.c tests/unit/test_logcap.c tests/unit/test_uptcheck.c tests/unit/test_display.c tests/unit/test_storage.c tests/unit/test_hidkeys.c tests/unit/test_sysrules.c tests/unit/test_palette.c tests/unit/test_style.c tests/unit/test_book.c tests/unit/test_sound.c src/app/sound.c tests/unit/test_eqstore.c src/app/eqstore.c src/app/eqimport.c src/device/volume_alsa.c src/app/chapters.c src/app/sleeptimer.c src/app/bookspeed.c src/app/sysrules.c src/app/clock.c src/app/folder.c src/app/state.c src/app/playpoint.c src/app/playcount.c src/app/listen.c src/app/bookmark.c src/app/standby.c src/app/btpolicy.c src/app/clicks.c src/app/keyrepeat.c src/tools/evrate_count.c tests/unit/test_dacpump.c src/app/dacpump.c tests/unit/test_btdacvol.c src/app/btdacvol.c tests/unit/test_otgnak.c tests/unit/test_btsink.c tests/unit/test_locklogic.c tests/unit/test_recaplogic.c tests/unit/test_recapplay.c tests/unit/test_cptiles.c tests/unit/test_nighttint.c tests/unit/test_closering.c tests/unit/test_backdrop.c tests/unit/test_flowdraw.c tests/unit/test_libshuffle.c tests/unit/test_keybind.c src/app/keybind.c \
	tests/unit/test_spproto.c tests/unit/test_spstream.c src/app/spstream.c tests/unit/test_spotify.c src/app/sprules.c tests/unit/test_lsend.c tests/unit/test_lstext.c tests/unit/test_helperjson.c tests/unit/test_nptext.c tests/unit/test_nightset.c tests/unit/test_wavhdr.c tests/unit/test_aiffhdr.c src/app/lsrules.c tests/unit/test_night.c src/app/night.c tests/unit/test_fileop.c src/app/fileop.c tests/unit/test_filemove.c src/app/filemove.c tests/unit/test_podlogic.c tests/unit/test_lastfmlogic.c tests/unit/test_radiologic.c src/app/podlogic.c src/app/lastfmlogic.c src/app/radiologic.c tests/unit/test_updlogic.c src/app/updlogic.c tests/unit/pod_stub.c \
	tests/unit/test_radiostream.c src/app/radiostream.c tests/unit/test_amblogic.c src/app/amblogic.c tests/unit/test_recapsnd.c src/app/recapsnd.c \
	src/probe/ratemeter.c src/engine/output_capture.c src/engine/output_alsa.c src/engine/output_bt.c src/device/btsink.c $(DEVICE_SRCS) $(CORE_SRCS) $(ENGINE_SRCS) $(DECODER_SRCS)  \
	$(LIBRARY_SRCS) $(UI_SRCS)

# The string table (src/core/lang.c): tools/lang/po2c.py compiles each lang/<code>.po into build/gen/lang/<code>.c,
# and lang_all.c lists them (just NULL with none). The unit tests link the fixture language xx instead.
PO2C := tools/lang/po2c.py
LANG_CODES := $(sort $(patsubst lang/%.po,%,$(wildcard lang/*.po)))
LANG_GEN := $(LANG_CODES:%=build/gen/lang/%.c) build/gen/lang/lang_all.c
TEST_LANG_GEN := build/gen/test-lang/xx.c build/gen/test-lang/lang_all.c
.SECONDARY: $(LANG_GEN) $(TEST_LANG_GEN)

HOST_LVGL_OBJS := $(LVGL_SRCS:%.c=build/host/%.o)
HOST_PROBE_OBJS := $(PROBE_SRCS:%.c=build/host/%.o)
TARGET_LVGL_OBJS := $(LVGL_SRCS:%.c=build/target/%.o)
TARGET_PROBE_OBJS := $(PROBE_SRCS:%.c=build/target/%.o)
HOST_EVRATE_OBJS := $(EVRATE_SRCS:%.c=build/host/%.o)
TARGET_EVRATE_OBJS := $(EVRATE_SRCS:%.c=build/target/%.o)
# verify.c (R1_VERIFY scripts) and corewait.c are host-only.
HOST_APP_OBJS := $(APP_SRCS:%.c=build/host/%.o) build/host/src/app/verify.o build/host/src/app/corewait.o $(LANG_GEN:%.c=build/host/%.o)
# The fake Bluetooth and Wi-Fi stacks (R1_BT_FAKE, R1_WIFI_FAKE) are for host builds only.
TARGET_APP_OBJS := $(filter-out build/target/src/device/btstack_fake.o build/target/src/device/wifistack_fake.o,$(APP_SRCS:%.c=build/target/%.o)) \
	$(LANG_GEN:%.c=build/target/%.o)
TEST_OBJS := $(TEST_SRCS:%.c=build/test/%.o) $(TEST_LANG_GEN:%.c=build/test/%.o)
TEST_LVGL_OBJS := $(LVGL_SRCS:%.c=build/test/%.o)

# The names koto's helper binary runs under (below).
HELPERS := r1spot r1tidal r1send r1net
.PHONY: pot host target test check check-abi check-sonic32 clean prune-cargo sysroot fixtures image release
host: build/host/r1probe build/host/koto build/host/evrate $(HELPERS:%=build/host/%)
target: build/target/r1probe build/target/koto build/target/evrate $(HELPERS:%=build/target/%) check-abi
test: build/test/unit_tests fixtures
	./build/test/unit_tests
	$(CARGO_HOST) test --manifest-path spotify/Cargo.toml --target-dir build/cargo-host

check: host fixtures build/test/unit_tests
	$(CARGO_HOST) test --manifest-path spotify/Cargo.toml --target-dir build/cargo-host
	tools/check.sh

# --- the helpers (Rust, vendored librespot) -----------------------------------
# rustc 8006091eb (2026-10-17) is the channel nightly-2026-10-18 (spotify/rust-toolchain.toml).
# -Zbuild-std is passed here, not in a .cargo/config.toml, which would break the host cargo test.
RUST_TOOLCHAIN := nightly-2026-10-18
# Cargo's intermediate files live in the main checkout's build/ for every worktree (only the vendored librespot
# and r1helper, path crates, compile again per worktree); each worktree's --target-dir keeps its own binary.
CARGO_SHARED := $(or $(patsubst %/.git,%,$(shell git rev-parse --path-format=absolute --git-common-dir 2>/dev/null)),.)/build
# KOTO_CHECKOUT: they also share the build script's output, the sealed keys, so it runs again when another checkout
# was built last (spotify/build.rs).
CARGO_HOST := CARGO_BUILD_BUILD_DIR=$(CARGO_SHARED)/cargo-host KOTO_CHECKOUT="$(CURDIR)" cargo +$(RUST_TOOLCHAIN)
HELPER_SRCS := spotify/build.rs $(shell find spotify/src third_party/librespot -name '*.rs') spotify/Cargo.toml spotify/Cargo.lock
# One binary for koto's four helpers, which runs as the name it is started under (spotify/src/main.rs). r1spot
# (Spotify), r1tidal (TIDAL), r1send (LocalSend) and r1net (podcasts, radio, covers, Last.fm) are links to it, here and in the image
# (there from the r1player overlay).
$(HELPERS:%=build/host/%): build/host/r1helper
	ln -sf r1helper $@
$(HELPERS:%=build/target/%): build/target/r1helper
	ln -sf r1helper $@

# Cargo reads both key files directly. Track the directory for removals.
build/host/r1helper build/target/r1helper: $(wildcard tidal.key lastfm.key) .

build/host/r1helper: $(HELPER_SRCS)
	$(CARGO_HOST) build --release --manifest-path spotify/Cargo.toml --target-dir build/cargo-host
	@mkdir -p $(@D)
	cp build/cargo-host/release/r1helper $@

build/target/r1helper: $(HELPER_SRCS)
	RUSTFLAGS="-C target-cpu=mips32r2 --remap-path-prefix=$(HOME)=/home --remap-path-prefix=$(CURDIR)=/src" \
		CARGO_TARGET_MIPSEL_UNKNOWN_LINUX_GNU_LINKER=$(CROSS)gcc \
		CC_mipsel_unknown_linux_gnu=$(CROSS)gcc \
		CARGO_BUILD_BUILD_DIR=$(CARGO_SHARED)/cargo-target \
		KOTO_CHECKOUT="$(CURDIR)" \
		cargo +$(RUST_TOOLCHAIN) build --release -Zbuild-std=std,panic_abort --target mipsel-unknown-linux-gnu \
		--manifest-path spotify/Cargo.toml --target-dir build/cargo-target
	@mkdir -p $(@D)
	cp build/cargo-target/mipsel-unknown-linux-gnu/release/r1helper $@

# --- sysroot and fixtures ---------------------------------------------------
sysroot:
	CROSS=$(CROSS) tools/sysroot.sh

FIXTURES_STAMP := build/fixtures/.stamp
HE_AAC_ENC := build/tools/he_aac_enc
DSD_ENC := build/tools/dsd_enc
fixtures: $(FIXTURES_STAMP)
$(FIXTURES_STAMP): tests/fixtures/make_fixtures.sh tests/fixtures/make_big_mp4.py tests/fixtures/mp4_items.py $(HE_AAC_ENC) $(DSD_ENC)
	tests/fixtures/make_fixtures.sh build/fixtures $(HE_AAC_ENC) $(DSD_ENC)
	@touch $@

# Host-only fixture tool: the fdk-aac encoder, for an HE-AAC (SBR) track.
$(HE_AAC_ENC): tests/fixtures/he_aac_enc.c
	@mkdir -p $(@D)
	$(HOST_CC) -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O2 $(HOST_FDK_CFLAGS) -o $@ $< $(HOST_FDK_LDLIBS) -lm

# Host-only fixture tool: a sigma-delta modulator, for the DSF and DFF tracks.
$(DSD_ENC): tests/fixtures/dsd_enc.c
	@mkdir -p $(@D)
	$(HOST_CC) -std=c11 -D_DEFAULT_SOURCE -Wall -Wextra -O2 -o $@ $< -lm

# --- languages --------------------------------------------------------------
# A table is remade when its PO or po2c.py changes; lang_all.c when po2c.py or the set of codes changes (the codes
# stamp is rewritten only when its text does, the way version.h is).
build/gen/lang/%.c: lang/%.po $(PO2C)
	python3 $(PO2C) table $< -o $@
build/gen/lang/codes: FORCE
	@mkdir -p $(@D)
	@echo '$(LANG_CODES)' >$@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi
build/gen/lang/lang_all.c: build/gen/lang/codes $(PO2C)
	python3 $(PO2C) index -o $@ $(LANG_CODES)
build/gen/test-lang/xx.c: tests/fixtures/lang/xx.po $(PO2C)
	python3 $(PO2C) table $< -o $@
build/gen/test-lang/lang_all.c: $(PO2C)
	python3 $(PO2C) index -o $@ xx

# The template a translator starts from: every tr/trc/trn/TR_MARK literal under src/, with `/* TR: */` notes.
# check.py regenerates it into build/ with `make pot POT=build/lang/koto.pot`.
POT := lang/koto.pot
# The note each SET_WORDS string (src/ui/setfind.h) gets.
SET_WORDS_NOTE := "TR: More words the search of Settings finds a setting by, never shown, separated by commas. Give what people would type for it in your language, as many or as few as you like, not a word for each of these."
pot:
	@mkdir -p $(dir $(POT))
	xgettext --from-code=UTF-8 --language=C -k -ktr -ktrc:1c,2 -ktrn:1,2 -kTR_MARK -kSET_WORDS:1,'$(SET_WORDS_NOTE)' --add-comments=TR: --no-location \
		--sort-output --package-name=koto -o $(POT) $$(find src -name '*.c' | sort)
	sed -i -e 's/charset=CHARSET/charset=UTF-8/' -e '/^"POT-Creation-Date:/d' $(POT)

# --- host -------------------------------------------------------------------
build/host/%.o: %.c lv_conf.h
	@mkdir -p $(@D)
	$(HOST_CC) $(HOST_CFLAGS) -c $< -o $@

build/host/liblvgl.a: $(HOST_LVGL_OBJS)
	@echo "AR $@"; $(AR) rcs $@ $^

build/host/r1probe: $(HOST_PROBE_OBJS) build/host/liblvgl.a
	$(HOST_CC) -o $@ $^ $(HOST_LDLIBS)

build/host/evrate: $(HOST_EVRATE_OBJS)
	$(HOST_CC) -o $@ $^

build/host/src/engine/output_alsa.o build/host/src/engine/output_bt.o build/host/src/device/volume_alsa.o build/host/src/device/btsink.o: HOST_CFLAGS += $(HOST_ALSA_CFLAGS)
# About's version and build date, in build/version.h (system.c only). The version is git describe over the v<x.y.z>
# tags, without the v: the tag v1.0.0 shows "1.0.0", three commits on it "1.0.0-3-gabc1234", no such tag (pre-snap is
# not one) the commit's hash; "-dirty" after it while tracked files have uncommitted changes; "unknown" without git.
# The file is rewritten only when its text changes (every make looks), so system.o rebuilds when HEAD moves, when the
# tree turns dirty or clean, and at a new date, and not otherwise.
R1_VERSION := $(patsubst v%,%,$(shell git describe --tags --match 'v[0-9]*' --always --dirty 2>/dev/null || echo unknown))
R1_BUILD_DATE := $(shell date -u +%Y-%m-%d)
VERSION_H := build/version.h
.PHONY: FORCE
$(VERSION_H): FORCE
	@mkdir -p $(@D)
	@printf '#define R1_VERSION "%s"\n#define R1_BUILD_DATE "%s"\n' '$(R1_VERSION)' '$(R1_BUILD_DATE)' >$@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; echo "version: $(R1_VERSION) ($(R1_BUILD_DATE))"; fi
build/host/src/app/system.o build/target/src/app/system.o: $(VERSION_H)
build/host/$(SQLITE_SRC:.c=.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS)) $(SQLITE_FLAGS) $(SQLITE_HOST_QUIET)
build/host/$(VENDOR_SRC:.c=.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS))
build/host/$(VENDOR_SRC:.c=.o): HOST_CFLAGS += $(VENDOR_DEFS)
build/host/$(SONIC_SRC:.c=.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS))
$(JPEG_SRCS:%.c=build/host/%.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS))
$(PNG_SRCS:%.c=build/host/%.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS)) $(PNG_FLAGS) $(PNG_HOST_QUIET)
$(ALAC_SRCS:%.c=build/host/%.o): HOST_CFLAGS := $(filter-out $(NO_WARN),$(HOST_CFLAGS)) $(ALAC_QUIET)

build/host/koto: $(HOST_APP_OBJS) build/host/liblvgl.a
	$(HOST_CC) -o $@ $^ $(HOST_LDLIBS) $(HOST_ALSA_LDLIBS) $(HOST_FDK_LDLIBS) $(HOST_OPUS_LDLIBS) $(HOST_DBUS_LDLIBS)

# --- target -----------------------------------------------------------------
build/target/%.o: %.c lv_conf.h
	@mkdir -p $(@D)
	$(TARGET_CC) $(TARGET_CFLAGS) -c $< -o $@

build/target/$(SQLITE_SRC:.c=.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS)) $(SQLITE_FLAGS)
build/target/$(VENDOR_SRC:.c=.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS))
build/target/$(VENDOR_SRC:.c=.o): TARGET_CFLAGS += $(VENDOR_DEFS)
build/target/$(SONIC_SRC:.c=.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS))
$(JPEG_SRCS:%.c=build/target/%.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS))
$(PNG_SRCS:%.c=build/target/%.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS)) $(PNG_FLAGS)
$(ALAC_SRCS:%.c=build/target/%.o): TARGET_CFLAGS := $(filter-out $(NO_WARN),$(TARGET_CFLAGS)) $(ALAC_QUIET)
# The Bluetooth rate converter's inner loop: unrolled, 6.3 -> 4.8 % of the R1's CPU at 44.1 -> 48 kHz.
build/target/src/engine/btsrc.o: TARGET_CFLAGS += -funroll-loops
# Dither and the pack, over every sample of a pass: 1% of the chain's instructions for 1.5 KB.
build/target/src/engine/pcm.o: TARGET_CFLAGS += -funroll-loops
# The loops over every pixel of a frame: LVGL's RGB565 blends, masks and glyphs, the app's backdrop, Cover Flow, album
# zoom and cover scaler. Kept to these: the R1 has 16 KB of instruction cache.
HOT_PIXEL_OBJS := third_party/lvgl/src/draw/sw/blend/lv_draw_sw_blend_to_rgb565.o third_party/lvgl/src/draw/sw/lv_draw_sw_mask.o \
	third_party/lvgl/src/draw/sw/lv_draw_sw_letter.o src/ui/backdrop.o src/ui/flowdraw.o src/ui/heromorph.o src/ui/pxscale.o
$(HOT_PIXEL_OBJS:%=build/target/%): TARGET_CFLAGS += -O3 -funroll-loops
# LVGL reads and writes pixels both as uint16_t and, two at a time, as uint32_t. Compiled apart, the calls between its
# files kept those in order; LTO inlines them.
$(TARGET_LVGL_OBJS) $(UI_SRCS:%.c=build/target/%.o): TARGET_CFLAGS += -fno-strict-aliasing

build/target/liblvgl.a: $(TARGET_LVGL_OBJS)
	@echo "AR $@"; $(TARGET_AR) rcs $@ $^

build/target/r1probe: $(TARGET_PROBE_OBJS) build/target/liblvgl.a
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ $(TARGET_LDLIBS) -lpthread
	$(TARGET_STRIP) $@

# -z now: every library function is looked up at start, so never in a child_start child, which runs in koto's memory.
build/target/koto: $(TARGET_APP_OBJS) build/target/liblvgl.a
	$(TARGET_CC) $(TARGET_LDFLAGS) -Wl,-z,now -o $@ $^ $(TARGET_OPUS_LDLIBS) $(TARGET_ALSA_LDLIBS) $(TARGET_FDK_LDLIBS) $(TARGET_DBUS_LDLIBS)
	$(TARGET_STRIP) $@

build/target/evrate: $(TARGET_EVRATE_OBJS)
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^
	$(TARGET_STRIP) $@

# The panel tuner's helper (tools/paneltune.py builds and pushes it; not in the image).
build/target/paneltune: build/target/src/tools/paneltune.o build/target/src/device/panelcal.o
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^
	$(TARGET_STRIP) $@

# Touch replay for tools/perf (not part of make target): make build/target/r1touch
build/target/r1touch: src/tools/r1touch.c
	@mkdir -p $(dir $@)
	$(TARGET_CC) -O2 -Wall -Wextra -march=mips32r2 -o $@ $<
	$(TARGET_STRIP) $@

# Step 5a's device probe (not part of make target): make build/target/suspendprobe
build/target/suspendprobe: build/target/src/tools/suspendprobe.o build/target/$(SQLITE_SRC:.c=.o)
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ -lpthread -ldl -lm
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)

# The AAC bit-identity and timing probe (tools/aac_ab.sh; not part of make target): make build/target/aacprobe
build/target/aacprobe: build/target/src/probe/aacprobe.o build/target/src/decoders/dec_aac.o build/target/src/decoders/mp4.o build/target/src/core/utf8.o
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ $(TARGET_FDK_LDLIBS) -lm
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)

# The DSP stage bench (dsp_configure and dsp_process per setting; not part of make target): make build/target/dsp_bench
build/target/dsp_bench: build/target/tools/bench/dsp_bench.o build/target/src/engine/dsp.o build/target/$(SONIC_SRC:.c=.o)
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ -lm
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)

# The per-pass chain (ReplayGain, EQ, dither, pack) now against CHAIN_BENCH_BASE's, timed and checked sample
# for sample (tools/bench/chain_bench.c; not part of make target): make build/target/chain_bench (or build/host/...)
CHAIN_BENCH_BASE ?= cfb08a85
CHAIN_BENCH_OBJS = src/engine/dsp.o src/engine/pcm.o $(SONIC_SRC:.c=.o) tools/bench/chain_bench.o bench/old_chain.o
build/target/chain_bench: $(addprefix build/target/,$(CHAIN_BENCH_OBJS))
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ -lm
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)
build/target/bench/old_chain.o: tools/bench/old_objs.sh
	@mkdir -p $(@D)
	NM=$(CROSS)nm OBJCOPY=$(CROSS)objcopy tools/bench/old_objs.sh $(CHAIN_BENCH_BASE) $@ $(TARGET_CC) $(filter-out $(TARGET_LTO),$(TARGET_CFLAGS))
build/host/chain_bench: $(addprefix build/host/,$(CHAIN_BENCH_OBJS))
	$(HOST_CC) -o $@ $^ -lm
build/host/bench/old_chain.o: tools/bench/old_objs.sh
	@mkdir -p $(@D)
	tools/bench/old_objs.sh $(CHAIN_BENCH_BASE) $@ $(HOST_CC) $(HOST_CFLAGS)

# The DAC relay's EQ (dacpump's dsp_process + pcm_quantize per 10 ms block) at 44.1-384 kHz, and one biquad's
# fixed, double and float paths (tools/bench/relay_bench.c; not part of make target): make build/target/relay_bench
# (or build/host/...)
RELAY_BENCH_OBJS = src/engine/dsp.o src/engine/pcm.o $(SONIC_SRC:.c=.o) tools/bench/relay_bench.o
build/target/relay_bench: $(addprefix build/target/,$(RELAY_BENCH_OBJS))
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^ -lm
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)
build/host/relay_bench: $(addprefix build/host/,$(RELAY_BENCH_OBJS))
	$(HOST_CC) -o $@ $^ -lm

# Step 5b's device probe (not part of make target): make build/target/ueventlog
build/target/ueventlog: build/target/src/tools/ueventlog.o build/target/src/device/uevent.o
	$(TARGET_CC) $(TARGET_LDFLAGS) -o $@ $^
	$(TARGET_STRIP) $@
	READELF=$(TARGET_READELF) tools/check_glibc.sh $@ $(DEVICE_GLIBC)

check-abi: build/target/r1probe build/target/koto build/target/evrate build/target/r1helper
	READELF=$(TARGET_READELF) tools/check_glibc.sh build/target/r1probe $(DEVICE_GLIBC)
	READELF=$(TARGET_READELF) tools/check_glibc.sh build/target/koto $(DEVICE_GLIBC)
	READELF=$(TARGET_READELF) tools/check_glibc.sh build/target/evrate $(DEVICE_GLIBC)
	READELF=$(TARGET_READELF) tools/check_glibc.sh build/target/r1helper $(DEVICE_GLIBC)

# --- tests ------------------------------------------------------------------
build/test/%.o: %.c
	@mkdir -p $(@D)
	$(HOST_CC) $(TEST_CFLAGS) -c $< -o $@

# -O1: SQLite, stb_image, stb_vorbis, sonic, libjpeg, libspng and miniz under the sanitizers are slow at -O0.
build/test/src/engine/output_alsa.o build/test/src/device/btsink.o build/test/src/device/volume_alsa.o build/test/tests/unit/test_output_alsa.o: TEST_CFLAGS += $(HOST_ALSA_CFLAGS)
build/test/$(SQLITE_SRC:.c=.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) $(SQLITE_FLAGS) $(SQLITE_HOST_QUIET) -O1
build/test/$(STB_SRC:.c=.o) build/test/$(VENDOR_SRC:.c=.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) -O1
build/test/$(VENDOR_SRC:.c=.o): TEST_CFLAGS += $(VENDOR_DEFS)
# stb_vorbis shifts negative values on damaged input (UBSan: stb_vorbis.c:1586); it is
# vendored unmodified, so UBSan is off for this TU alone (ASan stays on).
build/test/$(VENDOR_SRC:.c=.o): TEST_CFLAGS += -fno-sanitize=undefined
build/test/$(SONIC_SRC:.c=.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) -O1
# libjpeg shifts negative coefficients left (its IDCTs, the progressive Huffman
# decoder) and shifts its signed bit buffer past the top: GCC defines both (see
# ALAC's below), only UBSan's shift-base check reports them; every other check stays on.
$(JPEG_SRCS:%.c=build/test/%.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) -O1 -fno-sanitize=shift-base
$(PNG_SRCS:%.c=build/test/%.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) $(PNG_FLAGS) $(PNG_HOST_QUIET) -O1
# dsp.c keeps a per-sample chain in double, the reference for test_dsp_fixed_matches_reference (the test build only).
build/test/src/engine/dsp.o: TEST_CFLAGS += -DDSP_REFERENCE
# test_dsp_fixed runs the fixed-point kernel over every filter the settings allow, for seconds of audio each.
build/test/tests/unit/test_dsp_fixed.o: TEST_CFLAGS += -O2
# test_thumb_png makes its PNGs (up to 3000 x 3000) and their references pixel by pixel.
build/test/tests/unit/test_thumb_png.o: TEST_CFLAGS += -O2
# Apple's code sign-extends by shifting negative values left, which GCC defines
# (its manual: it does not use C11's latitude to leave signed << undefined) and
# only UBSan's shift-base check reports; every other check stays on.
$(ALAC_SRCS:%.c=build/test/%.o): TEST_CFLAGS := $(filter-out $(NO_WARN),$(TEST_CFLAGS)) $(ALAC_QUIET) -fno-sanitize=shift-base

build/test/liblvgl.a: $(TEST_LVGL_OBJS)
	@echo "AR $@"; $(AR) rcs $@ $^

# test_dsp.c defines the __wrap_ functions: allocation counting and injected sonic failures.
build/test/unit_tests: $(TEST_OBJS) build/test/liblvgl.a
	$(HOST_CC) $(TEST_CFLAGS) -o $@ $^ $(HOST_FDK_LDLIBS) $(HOST_OPUS_LDLIBS) $(HOST_DBUS_LDLIBS) $(HOST_ALSA_LDLIBS) \
		-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free \
		-Wl,--wrap=snd_pcm_info,--wrap=snd_pcm_info_get_card,--wrap=snd_ctl_open,--wrap=snd_ctl_close,--wrap=snd_ctl_elem_info,--wrap=snd_ctl_elem_write \
		-Wl,--wrap=pwrite64,--wrap=snd_pcm_writei,--wrap=snd_pcm_drop,--wrap=snd_pcm_close \
		-Wl,--wrap=snd_pcm_state,--wrap=snd_pcm_delay,--wrap=snd_pcm_rewindable,--wrap=snd_pcm_rewind,--wrap=snd_pcm_avail_update,--wrap=snd_pcm_prepare,--wrap=snd_pcm_hw_params_set_period_time_near \
		-Wl,--wrap=sonicWriteShortToStream,--wrap=sonicFlushStream

# Optional (needs gcc -m32 multilib; not part of make test): sonic built with a
# 32-bit long, as on the R1, must time-stretch exactly as the native build does.
SONIC32_CHECK := tests/host/sonic32_check.c
SONIC32_CFLAGS := -std=c11 -D_DEFAULT_SOURCE -O2 -I.
build/sonic32/native: $(SONIC32_CHECK) $(SONIC_SRC) third_party/sonic/sonic.c third_party/sonic/sonic.h
	@mkdir -p $(@D)
	$(HOST_CC) $(SONIC32_CFLAGS) -o $@ $(SONIC32_CHECK) $(SONIC_SRC) -lm
build/sonic32/m32: $(SONIC32_CHECK) $(SONIC_SRC) third_party/sonic/sonic.c third_party/sonic/sonic.h
	@mkdir -p $(@D)
	$(HOST_CC) $(SONIC32_CFLAGS) -m32 -msse2 -mfpmath=sse -o $@ $(SONIC32_CHECK) $(SONIC_SRC) -lm
check-sonic32: build/sonic32/native build/sonic32/m32
	build/sonic32/native >build/sonic32/native.raw
	build/sonic32/m32 >build/sonic32/m32.raw
	cmp build/sonic32/native.raw build/sonic32/m32.raw
	@echo "check-sonic32: ok ($$(wc -c <build/sonic32/native.raw) bytes identical)"

# The firmware image: stock + koto (build/target/koto as /usr/bin/koto). R1_STOCK_UPT is HiBy's r1.upt, version 2.0
# (the touch driver and bluealsa patchers refuse any other).
# The rebuilt libfdk-aac replaces the stock one, so first: it is the clz build
# (make sysroot's stamp), it defines every symbol the stock one does under the
# same soname, and it needs no glibc newer than the device's.
R1_STOCK_UPT ?= ../r1-2.0.upt
FDK_LIB := $(SYSROOT)/usr/lib/libfdk-aac.so.2.0.1
# The stock touch driver with its report rate doubled and its wake's spin gone
# (patch_touch.py; device notes "Touch rate").
TOUCH_KO := build/touch-driver/cst8xx_touch.ko
$(TOUCH_KO): tools/packer/patch_touch.py $(R1_STOCK_UPT)
	python3 tools/packer/patch_touch.py --stock $(R1_STOCK_UPT) --out $@
# The stock bluealsa offering HF indicators, for headphones that report their
# battery only that way (patch_bluealsa.py; device notes "Headphone battery").
BLUEALSA_BIN := build/bluealsa/bluealsa
$(BLUEALSA_BIN): tools/packer/patch_bluealsa.py tools/packer/upt.py $(R1_STOCK_UPT)
	python3 tools/packer/patch_bluealsa.py --stock $(R1_STOCK_UPT) --out $@
# The stock S80_bt_init (stock's Bluetooth start-up), kept under a name rcS does not run before the overlay stubs it
# (koto runs Bluetooth itself): koto.sh starts it for the stock player (run_stock).
STOCK_BT_INIT := usr/libexec/koto/stock-bt-init
# Left out so the image fits its partition with room to grow: a network speed test, and a second Bluetooth stack
# (Broadcom's BSA) that nothing in the stock firmware starts.
STOCK_DROP := usr/bin/iperf3 usr/lib/libiperf.so.0 usr/lib/libiperf.so.0.0.0 usr/bin/bsa_server usr/bin/bt_enable_bsa.sh
# An image carries its version in About: one built from uncommitted changes ("-dirty") is refused before anything
# builds, unless ALLOW_DIRTY=1 (a trial image).
ifneq ($(filter image release,$(MAKECMDGOALS)),)
ifneq ($(filter %-dirty,$(R1_VERSION)),)
ifneq ($(ALLOW_DIRTY),1)
$(error image: the tree has uncommitted changes ($(R1_VERSION)); commit them, or make image ALLOW_DIRTY=1 for a trial image)
endif
endif
endif
# So is one whose helper lacks the TIDAL or Last.fm key, unless ALLOW_NO_KEYS=1.
image: target $(TOUCH_KO) $(BLUEALSA_BIN)
	@echo "image: koto $(R1_VERSION)"
ifneq ($(ALLOW_NO_KEYS),1)
	tools/check_keys.sh build/target/r1helper tidal.key lastfm.key
endif
	@test -f $(SYSROOT)/usr/lib/.fdk-aac-2.0.1-clz || \
		{ echo "image: $(FDK_LIB) is not the clz build (run make sysroot)" >&2; exit 1; }
	CROSS=$(CROSS) tools/check_fdk_abi.sh build/fdk-stock/libfdk-aac.so.2.0.1 $(FDK_LIB)
	READELF=$(TARGET_READELF) tools/check_glibc.sh $(FDK_LIB) $(DEVICE_GLIBC)
	python3 tools/packer/pack.py --stock $(R1_STOCK_UPT) --out build/koto.upt \
		--overlay tools/packer/overlays/r1player \
		--keep-stock etc/init.d/S80_bt_init:$(STOCK_BT_INIT) \
		$(addprefix --drop ,$(STOCK_DROP)) \
		--stage-binary build/target/koto:usr/bin/koto \
		--stage-binary build/target/r1helper:usr/bin/r1helper \
		--stage-binary $(FDK_LIB):usr/lib/libfdk-aac.so.2.0.1 \
		--stage-binary $(TOUCH_KO):module_driver/cst8xx_touch.ko \
		--stage-binary $(BLUEALSA_BIN):usr/bin/bluealsa \
		--stage-binary third_party/fdk-aac/NOTICE:usr/share/koto/licenses/fdk-aac.txt

# A release's two files, build/release/{r1.upt,update.txt}: the image, and what koto's own update reads, signed
# (tools/release.py; the key is not in the repository). Only at a tag v<x.y.z>: that version is what an R1 compares.
ifneq ($(filter release,$(MAKECMDGOALS)),)
ifneq ($(shell printf '%s' '$(R1_VERSION)' | grep -cxE '[0-9]+\.[0-9]+\.[0-9]+'),1)
$(error release: HEAD is $(R1_VERSION), not a release: tag it first (git tag -a v<x.y.z>))
endif
endif
release: image
	python3 tools/release.py sign --image build/koto.upt --version $(R1_VERSION) --out build/release
	@echo "release: to publish: git push origin v$(R1_VERSION) && gh release create v$(R1_VERSION) build/release/r1.upt build/release/update.txt"

# Drop accumulated per-worktree path-crate hashes and incremental caches while keeping compiled crates.io deps.
prune-cargo:
	rm -rf $(CARGO_SHARED)/cargo-host/debug/incremental \
		$(CARGO_SHARED)/cargo-host/debug/build/r1helper \
		$(CARGO_SHARED)/cargo-host/debug/build/librespot-* \
		$(CARGO_SHARED)/cargo-host/release/build/r1helper \
		$(CARGO_SHARED)/cargo-host/release/build/librespot-* \
		$(CARGO_SHARED)/cargo-target/mipsel-unknown-linux-gnu/release/build/r1helper \
		$(CARGO_SHARED)/cargo-target/mipsel-unknown-linux-gnu/release/build/librespot-* \
		$(CARGO_SHARED)/cargo-target/release/build/r1helper \
		$(CARGO_SHARED)/cargo-target/release/build/librespot-*

clean:
	rm -rf build/host build/target build/test build/gen build/sonic32 build/cargo-host build/cargo-target

-include $(shell find build -type f -name '*.d' 2>/dev/null)
