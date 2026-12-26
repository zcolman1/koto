/* koto: the library browser (Home, mini player), the hardware keys and the
 * engine, driving ALSA. The queue, track, position, shuffle and volume are
 * saved and come back (paused) at the next start; each audiobook's place is
 * kept in user.db, beside the library database.
 *   koto                     the saved queue, else none
 *   koto --describe-output   print what the sound card accepts, then exit
 *   koto --chapters <file>   print the file's chapters as "HH:MM:SS title", then exit
 *   koto --scan              index the library once, print what changed and the counts, then exit
 * Library root: R1_LIBRARY_ROOT, database R1_LIBRARY_DB.
 * DSP settings: R1_DSP, in dsp_settings_parse's text form (neutral if unset); its speed is the
 * queue's (book.speed for a book, else 1).
 * Host checks: R1_SLEEP_MINUTE_MS, the length of a sleep timer minute (book.c); R1_BT_FAKE=1,
 * btstack's fake in place of BlueZ (a second R1_PCM output stands in for the headset), and
 * R1_BT_WINDOW_SCALE, a factor on the Bluetooth policy's times (bt.c).
 * State directory: R1_STATE_DIR, else /data/koto (build/state on the host).
 * The rename from r1player: the first start moves /data/r1player to /data/koto (a link stays at the old
 * name) and the card's .r1player to .koto, when the defaults are in use (fs_move_old_dir). */

#include <errno.h>
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
#include <malloc.h>
#endif
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/alive.h"
#include "src/app/bt.h"
#include "src/core/uigate.h"
#include "src/device/charger.h"
#include "src/device/prof.h"
#include "src/app/btdac.h"
#include "src/app/clock.h"
#include "src/app/filemove.h"
#include "src/app/night.h"
#include "src/app/duties.h"
#include "src/app/player.h"
#include "src/app/spcovers.h"
#include "src/app/lsend.h"
#include "src/app/lastfm.h"
#include "src/app/podcasts.h"
#include "src/app/radio.h"
#include "src/app/spotify.h"
#include "src/app/spstream.h"
#include "src/app/state.h"
#include "src/app/system.h"
#include "src/app/update.h"
#include "src/app/usbdac.h"
#include "src/app/wifi.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/loop.h"
#include "src/app/defaults.h"
#include "src/core/prefs.h"
#include "src/device/display.h"
#include "src/decoders/decoder.h"
#include "src/engine/output.h"
#include "src/library/library.h"
#include "src/library/text.h"
#include "src/library/userdata.h"
#include "src/ui/thumbs.h"
#include "src/ui/touch.h"
#include "src/ui/ui.h"

#if defined(R1_HOST)
void verify_install(lv_display_t *disp); /* src/app/verify.c: R1_VERIFY=<script> */
#endif

#if defined(R1_TARGET)
#define DEFAULT_STATE_DIR "/data/koto" /* /data is a symlink to /usr/data (UBIFS) */
#define OLD_STATE_DIR "/data/r1player" /* before the rename: moved, a link left in its place */
#else
#define DEFAULT_STATE_DIR "build/state"
#endif
#if defined(R1_TARGET)
#define DEFAULT_LIBRARY_ROOT "/data/mnt/sd_0"
#define DEFAULT_LIBRARY_DB NULL /* <root>/.koto/library.db (.r1player before the rename: moved) */
#else
#define DEFAULT_LIBRARY_ROOT "build/fixtures/lib"
#define DEFAULT_LIBRARY_DB "build/state/library.db"
#endif
static library_t *lib; /* NULL: no card */
static volatile sig_atomic_t quit_requested;


static void on_library_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	lib_event_t ev;
	while (library_poll_event(lib, &ev)) {
		duties_library_event(&ev); /* a scan keeps standby off */
		lsend_library_event(&ev);  /* LocalSend's files that came during a scan */
		player_library_event(&ev); /* Folders' deletes during a scan: before the lists show its end */
		ui_library_event(&ev);
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
		if (ev.type == LIB_SCAN_DONE || ev.type == LIB_SCAN_FAILED) malloc_trim(0);
#endif
	}
}

static void on_thumbs_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	thumbs_dispatch();
}

static void on_spcovers_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	spcovers_dispatch();
	pod_covers_made(); /* a show's or a search result's cover */
	radio_covers_made(); /* a station's logo */
}

/* The finger, as the panel reports it. The frame's work from here: the loop goes on to LVGL's timers, which draw it. */
static void on_touch_fd(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents; /* an error too: the reading closes the node */
	(void)ud;
	uigate_busy(true);
	display_touch_readable();
}

static bool on_touch_watch(int old_fd, int new_fd, void *ud) {
	loop_t *loop = ud;
	loop_remove(loop, old_fd); /* -1 is ignored */
	return new_fd >= 0 && loop_add(loop, new_fd, POLLIN, on_touch_fd, NULL);
}

/* The automatic scan starts this long after the first frame: it checks the whole database, then reads every folder of
 * the card, on the one core and the one card that the first taps and the first pages of a list need too. */
#define SCAN_AFTER_MS 2000

/* Not when one runs already: the person, a copy or LocalSend was quicker (theirs never wait for this). */
static void scan_timer(lv_timer_t *t) {
	(void)t;
	if (lib && !library_scan_running(lib) && !library_scan_start(lib)) ui_toast(tr("Cannot start the library scan"));
}

static void on_first_frame(lv_event_t *e) {
	lv_display_t *d = lv_event_get_target(e);
	lv_display_remove_event_cb_with_user_data(d, on_first_frame, NULL);
	if (strcmp(prefs_get("setup.done", ""), "1") != 0) return; /* Setup's loading screen runs the initial scan */
	const char *no_scan = getenv("R1_NO_AUTOSCAN");
	if (no_scan && strcmp(no_scan, "1") == 0) return; /* perf/stress runs: keep synthetic library.db intact */
	size_t albums = 0, tracks = 0;
	if (lib) library_music_counts(lib, &albums, &tracks);
	/* With nothing to show yet, the scan is what the person waits for. */
	lv_timer_t *t = lv_timer_create(scan_timer, tracks ? SCAN_AFTER_MS : 0, NULL);
	lv_timer_set_repeat_count(t, 1);
}

/* ---- main ---------------------------------------------------------------- */

static void on_signal(int sig) {
	(void)sig;
	quit_requested = 1;
}

/* --chapters <file>: "HH:MM:SS title" per chapter. The count comes first
 * (cap 0), then a buffer of exactly that size. */
static int print_chapters(const char *path) {
	char err[256] = "";
	audio_format_t fmt;
	decoder_t *d = decoder_open(path, &fmt, err, sizeof err);
	if (!d) {
		fprintf(stderr, "koto: %s: %s\n", path, err[0] ? err : "cannot open");
		return 1;
	}
	int rc = 0;
	size_t n = decoder_chapters(d, NULL, NULL, 0);
	if (n > 0 && fmt.rate > 0) {
		uint64_t *start = malloc(n * sizeof *start);
		char (*title)[128] = malloc(n * sizeof *title);
		if (start && title) {
			n = decoder_chapters(d, start, title, n);
			for (size_t i = 0; i < n; i++) {
				unsigned long long s = start[i] / fmt.rate;
				printf("%02llu:%02llu:%02llu %s\n", s / 3600, s / 60 % 60, s % 60, title[i]);
			}
		} else {
			fprintf(stderr, "koto: out of memory\n");
			rc = 1;
		}
		free(start);
		free(title);
	}
	decoder_close(d);
	return rc;
}

/* The library root and database, from the environment or the defaults. */
static void library_paths(const char **root, char *db_buf, size_t db_len, const char **db) {
	*root = getenv("R1_LIBRARY_ROOT");
	if (!*root || !**root) *root = DEFAULT_LIBRARY_ROOT;
	*db = getenv("R1_LIBRARY_DB");
	if (!*db || !**db) *db = DEFAULT_LIBRARY_DB;
	if (!*db) {
		snprintf(db_buf, db_len, "%s/.koto/library.db", *root);
		*db = db_buf;
	}
}

/* The card's folder from before the rename, moved to .koto once (exFAT: no link), before the library
 * opens; only with the default database, and only on a mounted card (an unmounted one's empty
 * directory is the flash's). */
static void card_folder_move(const char *root) {
#if defined(R1_TARGET)
	const char *chosen = getenv("R1_LIBRARY_DB");
	if (chosen && *chosen) return;
	char old[1100], new_dir[1100];
	snprintf(old, sizeof old, "%s/.r1player", root);
	snprintf(new_dir, sizeof new_dir, "%s/.koto", root);
	fs_move_old_dir(old, new_dir, false);
#else
	(void)root; /* the host's database is build/state's */
#endif
}

/* The directory part of path ("." when it has none). */
static void dir_of(const char *path, char *out, size_t cap) {
	const char *slash = strrchr(path, '/');
	if (!slash) snprintf(out, cap, ".");
	else if (slash == path) snprintf(out, cap, "/");
	else snprintf(out, cap, "%.*s", (int)(slash - path), path);
}

/* An unmounted card leaves an empty directory behind: on the target the
 * default root must be a mount point (its device differs from its parent's).
 * A root chosen with R1_LIBRARY_ROOT (a folder of the card, say) is taken as
 * it is, and the host has no card to check. */
static bool root_is_mounted(const char *root) {
#if defined(R1_TARGET)
	const char *chosen = getenv("R1_LIBRARY_ROOT");
	if (chosen && *chosen) return true;
	char parent[1024];
	snprintf(parent, sizeof parent, "%s/..", root);
	struct stat a, b;
	return stat(root, &a) == 0 && stat(parent, &b) == 0 && a.st_dev != b.st_dev;
#else
	(void)root;
	return true;
#endif
}

/* --scan: one scan of the library, its totals, then the counts. */
static int scan_library(void) {
	const char *root, *db;
	char db_buf[1024];
	library_paths(&root, db_buf, sizeof db_buf, &db);
	if (!root_is_mounted(root)) {
		fprintf(stderr, "koto: %s is not a mount point, no card\n", root);
		return 1;
	}
	card_folder_move(root);
	char err[256] = "";
	library_t *l = library_open(root, db, err, sizeof err);
	if (!l) {
		fprintf(stderr, "koto: %s\n", err);
		return 1;
	}
	/* user.db, only when there is one: what the scan finds moved is followed there at koto's next start. */
	char dir[1024], ud_file[1100];
	dir_of(db, dir, sizeof dir);
	snprintf(ud_file, sizeof ud_file, "%s/user.db", dir);
	userdata_t *ud = access(ud_file, F_OK) == 0 ? userdata_open(dir, NULL) : NULL;
	filemove_watch_scans(l, ud);
	bool started = library_scan_start(l);
	filemove_watch_scans(l, NULL);
	userdata_close(ud);
	if (!started) {
		fprintf(stderr, "koto: cannot start the scan\n");
		library_close(l);
		return 1;
	}
	lib_event_t ev = {.type = LIB_SCAN_STARTED};
	struct pollfd p = {.fd = library_event_fd(l), .events = POLLIN};
	while (ev.type != LIB_SCAN_DONE && ev.type != LIB_SCAN_FAILED) {
		if (!library_poll_event(l, &ev) && poll(&p, 1, -1) < 0 && errno != EINTR) break;
	}
	int rc = 1;
	if (ev.type == LIB_SCAN_DONE) {
		printf("scan: %zu files, %zu added, %zu updated, %zu removed, %zu failed, %llu ms, journal %s\n", ev.files,
			   ev.added, ev.updated, ev.removed, ev.failed, (unsigned long long)ev.ms, library_journal_mode(l));
		lib_counts_t c;
		library_counts(l, &c);
		printf("albums %zu artists %zu tracks %zu books %zu\n", c.albums, c.artists, c.tracks, c.books);
		rc = 0;
	} else {
		fprintf(stderr, "koto: scan failed: %s\n", ev.type == LIB_SCAN_FAILED ? ev.message : "no answer");
	}
	library_close(l);
	return rc;
}

int main(int argc, char **argv) {
#if defined(__GLIBC__) && !defined(__SANITIZE_ADDRESS__)
	/* One core, 56 MiB RAM, no swap: one malloc arena avoids 5 x 1 MiB per-thread
	 * sub-heaps and cross-thread trapping; a fixed 64 KiB mmap threshold disables
	 * glibc's dynamic escalation so large image/queue buffers munmap immediately on free. */
	mallopt(M_ARENA_MAX, 1);
	mallopt(M_MMAP_THRESHOLD, 64 * 1024);
	mallopt(M_TRIM_THRESHOLD, 64 * 1024);
#endif
	setvbuf(stdout, NULL, _IOLBF, 0); /* a log file (deploy.sh --detach) gets whole lines as they come */
	signal(SIGPIPE, SIG_IGN); /* a detached run outlives its terminal */
	if (argc > 1 && strcmp(argv[1], "--scan") == 0) return scan_library();
	if (argc > 1 && strcmp(argv[1], "--chapters") == 0) {
		if (argc < 3) {
			fprintf(stderr, "usage: koto --chapters <file>\n");
			return 1;
		}
		return print_chapters(argv[2]);
	}
	if (argc > 1 && strcmp(argv[1], "--describe-output") == 0) {
		char buf[1024];
		int n = output_alsa_describe(NULL, buf, sizeof buf);
		fputs(buf, stdout);
		return n < 0 ? 1 : 0;
	}
	if (argc > 1) {
		fprintf(stderr, "usage: koto [--scan | --chapters <file> | --describe-output]\n");
		return 1;
	}
	/* Charging back on first, before anything that can fail: a crash or a forced power off in the USB
	 * DAC mode or under the charge limit left it held off, and the AXP2101 keeps that. They hold it
	 * again when they start. */
	bool charging;
	if (charger_get(&charging) && !charging) {
		printf("koto: charging was held off; resuming it\n");
		if (!charger_set(true)) printf("koto: cannot resume charging\n");
	}
	const char *state_dir = getenv("R1_STATE_DIR");
	if (!state_dir || !*state_dir) {
		state_dir = DEFAULT_STATE_DIR;
#if defined(R1_TARGET)
		fs_move_old_dir(OLD_STATE_DIR, DEFAULT_STATE_DIR, true); /* koto.sh has done it already, but a /tmp trial */
#endif
	}
	alive_init(state_dir); /* koto.sh's heartbeat from now: the start-up's own time counts */
	{ /* the device session's test of the start script's fallback */
		char flag[512];
		struct stat st;
		snprintf(flag, sizeof flag, "%s/crash-test", state_dir);
		if (stat(flag, &st) == 0) {
			fprintf(stderr, "koto: crash-test flag, exiting\n");
			return 1;
		}
	}
	prefs_load_with_defaults(state_dir, install_defaults); /* a bad file only means defaults */
	if (!lang_set(prefs_get("ui.lang", "en"))) fprintf(stderr, "koto: unknown ui.lang, English\n"); /* before any text */
	lib_set_strip_articles(strcmp(prefs_get("library.strip_articles", "1"), "0") != 0); /* before the library opens */
	lib_set_music_dir(prefs_get("library.music_dir", ""));
	lib_set_books_dir(prefs_get("library.books_dir", "Audiobooks"));
	system_set_state_dir(state_dir);
	clock_capture_system_offset(); /* the zone file's offset: the default until Setup */
	clock_apply_saved();
	night_init(); /* after the clock, before the UI reads it */
	player_load_state(state_dir);

	struct sigaction sa = {.sa_handler = on_signal}; /* no SA_RESTART: poll must return */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	loop_t *loop = loop_create();
	decoder_add_source(spstream_source(SVC_SPOTIFY)); /* before the engine: spotify:track: paths open through it */
	decoder_add_source(spstream_source(SVC_TIDAL));   /* tidal:track: paths */
	decoder_add_source(radio_source());    /* and radio: paths (stations) */
	if (!player_start_engine(loop)) return 1;

	lv_init();
	prof_start(); /* R1_PROFILE only */
	lv_display_t *disp = display_create();
	if (!disp) {
		fprintf(stderr, "koto: cannot create the display\n");
		return 1;
	}
	alive_start(disp);
	display_set_brightness(display_brightness_parse(prefs_get("display.brightness", NULL), display_brightness()));
	system_init_panel_cal(); /* the panel is on (or the first wake writes it) */
#if defined(R1_HOST)
	verify_install(disp); /* before anything wraps the pointer's read_cb */
#endif
	touch_install(display_pointer());
	display_set_frame_read(touch_reads_at_frame); /* the fast-scroll bar's and the A-Z strip's drags, the gestures' */
	display_touch_watch(on_touch_watch, loop);
	touch_set_activity(duties_touch);
#if LV_USE_PERF_MONITOR
	lv_sysmon_hide_performance(disp);
#endif

	const char *root, *db;
	char db_buf[1024], err[256] = "";
	library_paths(&root, db_buf, sizeof db_buf, &db);
	usbdac_boot_cleanup(); /* a crash in the USB DAC mode: the role, ADB's gadget (the charging: above) */
	/* The card: found, mounted or waited for here, at start-up only (step 5b). */
	if (!system_card_start(root)) {
		printf("library: no card online\n");
	} else if (!root_is_mounted(root)) {
		printf("library: %s is not a mount point, no card\n", root);
		system_card_failed(tr("Not a mount point"));
	} else if ((card_folder_move(root), !(lib = library_open(root, db, err, sizeof err)))) {
		fprintf(stderr, "koto: library: %s\n", err);
		system_card_failed(err);
	}
	/* user.db beside the database, and only with a library: never on the
	 * internal flash under a card that is not there. */
	userdata_t *ud = NULL;
	ud_open_t ud_how = UD_OPEN_FAILED;
	if (lib) {
		char ud_dir[1024];
		dir_of(db, ud_dir, sizeof ud_dir);
		if (!(ud = userdata_open_how(ud_dir, &ud_how))) fprintf(stderr, "koto: cannot open user.db in %s\n", ud_dir);
	}
	player_attach(lib, ud);
	ui_create(lib, ud, player_ui_actions());
	if (ud_how == UD_OPEN_RESET) ui_toast(tr("Favourites and book places reset"));
	else if (ud_how == UD_OPEN_NEWER) ui_toast(tr("Favourites need a newer koto"));
	if (lib) {
		loop_add(loop, library_event_fd(lib), POLLIN, on_library_fd, NULL);
		lv_display_add_event_cb(disp, on_first_frame, LV_EVENT_REFR_READY, NULL);
		if (thumbs_init(library_covers_dir(lib))) {
			loop_add(loop, thumbs_event_fd(), POLLIN, on_thumbs_fd, NULL);
			/* Spotify's covers: a directory of their own beside the library's, and only with a card. */
			char sdir[1100];
			dir_of(db, sdir, sizeof sdir);
			strncat(sdir, "/spotify-covers", sizeof sdir - strlen(sdir) - 1);
			thumbs_set_spotify_dir(sdir);
			if (spcovers_start(sdir)) loop_add(loop, spcovers_event_fd(), POLLIN, on_spcovers_fd, NULL);
		}
	}

	spotify_load_queue(); /* the queued Spotify titles, before the restore shows them */
	player_restore();
	if (strcmp(prefs_get("setup.done", ""), "1") != 0) ui_start_setup();
	bt_start(loop); /* before the duties: a restored bt.on keeps bt_suspend away */
	wifi_start(loop); /* up again if wifi.on */
	spotify_start(loop); /* prefs and the queue's titles; the helper starts when asked */
	lsend_start(loop); /* prefs and the id file; the helper starts when asked */
	if (ud) { /* the podcasts' work: covers are fetched beside the library database */
		char pdir[1024];
		dir_of(db, pdir, sizeof pdir);
		pod_start(loop, ud, pdir);
		lastfm_start(ud, lib);
		radio_start(loop, ud, pdir); /* logos beside the podcasts' covers */
		update_start(library_root(lib)); /* the last install's end; what the last check found */
	}
	if (!duties_start(loop)) printf("koto: the device duties run without their timer\n");
	system_start(loop); /* the card page, the USB cable now */
	prefs_defer(state_writer_prefs); /* a tap's setting is written by the state's thread from here to the loop's end */

	while (!quit_requested) {
		uigate_busy(true);
		prof_phase = 1;
		uint32_t next = lv_timer_handler();
		next = display_touch_settle(next);
		prof_phase = 0;
		uigate_busy(false);
		prof_poll();
		loop_run_once(loop, next == LV_NO_TIMER_READY ? -1 : (int)next);
	}
	prefs_defer(NULL); /* first: init may kill everything a second after its SIGTERM. A set below writes itself */
	int end = duties_exit_action();
	if (end == 1 || end == 2 || system_update_next()) ui_closing(end != 1); /* what follows takes seconds: said, and seen to go on */
	alive_beat(); /* and between the slow steps of the shutdown: koto.sh allows 90 s without one */

	usbdac_stop(); /* the USB back as it was (a re-execute too: the mode always starts off) */
	btdac_stop(); /* the receiver off, the pump's PCM closed (it, too, always starts off) */
	player_last_save();
	duties_shutdown(); /* the RTC, its fds */
	bt_shutdown(); /* the stack off (it can take seconds), a re-exec too: the next run starts clean */
	alive_beat();
	lastfm_shutdown(); /* a send's r1net goes with the podcasts' next: its plays stay */
	update_shutdown(); /* its download goes with the podcasts' next: its .part stays */
	radio_shutdown(); /* radio-play stopped, Wi-Fi off if the radio turned it on */
	pod_shutdown(); /* r1net stopped (a download's .part stays), Wi-Fi off if the podcasts turned it on */
	lsend_shutdown(); /* the LocalSend helper stopped */
	spotify_shutdown(); /* the helper stopped (it needs the network no more) */
	wifi_shutdown(); /* the same for Wi-Fi */
	alive_beat();

	loop_remove(loop, spcovers_event_fd());
	spcovers_shutdown();
	loop_remove(loop, thumbs_event_fd()); /* -1 (not started) is ignored */
	thumbs_shutdown();
	if (lib) {
		loop_remove(loop, library_event_fd(lib));
		library_close(lib);
	}
	userdata_close(ud); /* after the library, which has user.db attached: this one checkpoints it */
	alive_beat();
	player_shutdown();
	loop_destroy(loop);
	int action = duties_exit_action();
	if (action == 3) return system_finish(argv); /* the card's step, then execv: back on R1_NO_REEXEC or a failure */
	if (action) {
		sync();
		system_power(action == 2); /* the target returns only when it failed */
	}
	return 0;
}
