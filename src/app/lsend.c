/* The LocalSend glue (lsend.h): the helper r1send's lifecycle and app channel (as spotify.c's), its offers as the
 * accept sheet, its progress as the page's state, the Wi-Fi rules, the busy flag, the rescan and the folder pref.
 * The pure rules are lsrules.c's. */
#include "src/app/lsend.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/duties.h"
#include "src/app/lsrules.h"
#include "src/app/podcasts.h"
#include "src/app/radio.h"
#include "src/app/spotify.h"
#include "src/app/system.h"
#include "src/app/wifi.h"
#include "src/core/bgprio.h"
#include "src/core/fsutil.h"
#include "src/core/lang.h"
#include "src/core/lsproto.h"
#include "src/core/prefs.h"
#include "src/core/spproto.h"
#include "src/core/utf8.h"
#include "src/device/child.h"
#include "src/library/library.h"

#define APP_FD 3
#define DEFAULT_HELPER "/usr/bin/r1send"
#define DEFAULT_PORT 53317
#define ALIAS "HiBy R1"
#define PREF_DIR "localsend.dir"
#define PREF_EXISTING "localsend.existing" /* keep, replace or skip (ls_existing_parse) */
#define DEFAULT_DIR "LocalSend"
#define MAX_NAMES 200 /* an OFFER's file records, at most */
#define MAX_REAP 4
#define TERM_AFTER_MS 2000
#define KILL_AFTER_MS 5000
#define REAP_TICK_MS 200
#define WRITE_TRIES 4
#define HELLO_LIMIT_MS 5000 /* a helper that has not answered HELLO by then has failed */
#define RATE_WINDOW_MS 2000 /* the page's rate is over the last 2 s */
#define RATE_SAMPLES 16     /* PROGRESS comes at most every 250 ms: 8 in the window */

typedef enum { SESS_NONE, SESS_OFFER, SESS_RECEIVING } sess_t;

typedef struct {
	pid_t pid;
	uint64_t t0;
	bool termed;
} reap_t;

static struct {
	loop_t *loop;
	char id_file[600]; /* <state dir>/localsend/id */
	pid_t pid;
	int fd;
	bool hello_ok;
	uint32_t hello_id, next_id;
	uint8_t *rx;
	size_t rx_len, rx_cap;
	lv_timer_t *hello_timer;
	reap_t reap[MAX_REAP];
	lv_timer_t *reap_timer;
	unsigned gen;          /* bumped at every teardown: a loop over one helper's frames stops when it changes */
	char helper_ip[16];    /* the address the helper serves on */
	bool page_shown;
	bool dark;             /* the screen is off: a shown page is not visible (the helper stops when idle) */
	bool left_to_wifi;     /* the page was left by its Choose network */
	bool ours;             /* LocalSend turned Wi-Fi on, and the person has not touched it since */
	bool active;           /* the page is visible, a session is open or the helper runs: receiving */
	bool card;             /* a card with a library */
	bool failed;           /* the helper could not start or stopped twice: not started again until asked */
	char error[128];
	uint64_t last_loss_ms; /* the last unplanned loss, 0 none */
	sess_t sess;
	uint32_t offer_id;     /* the open OFFER's frame id, 0 when there is none to answer */
	uint32_t answered_id;  /* the accepted OFFER's frame id: a GONE for it crossed the Accept */
	char alias[64];
	int files_done, files_total; /* done: settled, received or failed */
	int received;          /* files received so far, for a session that ends here */
	uint64_t bytes_done, bytes_total;
	char name[128];
	struct {
		uint64_t ms, bytes;
	} rate[RATE_SAMPLES];
	size_t nrate;          /* samples taken this session (the last RATE_SAMPLES kept) */
	bool finished;         /* a session ended: the page shows its result until the next offer */
	char result[96];
	char folder[256];      /* the destination's label */
	bool scan_pending;     /* files came while a scan ran: another starts when it ends */
	bool notify_pending;
} ls = {.fd = -1, .next_id = 1};

static uint64_t now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u + 1; /* never 0: 0 is "none" */
}

/* The page and Home read again: deferred and coalesced, never inside an action. */
static void notify_cb(void *ud) {
	(void)ud;
	ls.notify_pending = false;
	ui_ls_changed();
}

static void notify(void) {
	if (ls.notify_pending) return;
	ls.notify_pending = true;
	if (lv_async_call(notify_cb, NULL) != LV_RESULT_OK) ls.notify_pending = false;
}

static void copy_text(char *dst, size_t cap, const char *src, size_t len) {
	utf8_sanitize(src, len, dst, cap); /* valid UTF-8, cut on a character boundary */
}

/* R1_LSEND_IP (host checks): the address to serve on, in place of the Wi-Fi's; NULL when unset. */
static const char *env_ip(void) {
	const char *v = getenv("R1_LSEND_IP");
	return v && *v ? v : NULL;
}

/* Whether there is a network to serve on; ip (16 bytes) gets its address. */
static bool connected(char *ip) {
	const char *e = env_ip();
	if (e) {
		snprintf(ip, 16, "%s", e);
		return true;
	}
	ui_wifi_state_t w;
	wifi_state(&w);
	snprintf(ip, 16, "%s", w.ip);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED && w.ip[0];
}

static const char *library_dir(void) {
	library_t *l = ui_library();
	return l ? library_root(l) : NULL;
}

/* ---- the helper's end: reaping ---------------------------------------------------------------- */

/* Reaps the helpers that left; SIGTERM to one 2 s after its channel closed, SIGKILL after 5 s. Returns how many
 * still run. */
static size_t reap_poll(void) {
	uint64_t now = now_ms();
	size_t live = 0;
	for (size_t i = 0; i < MAX_REAP; i++) {
		reap_t *r = &ls.reap[i];
		if (r->pid <= 0) continue;
		if (waitpid(r->pid, NULL, WNOHANG) != 0) {
			r->pid = 0;
			continue;
		}
		if (now - r->t0 >= KILL_AFTER_MS) {
			kill(r->pid, SIGKILL);
		} else if (now - r->t0 >= TERM_AFTER_MS && !r->termed) {
			kill(r->pid, SIGTERM);
			r->termed = true;
			printf("localsend: helper %d did not exit: SIGTERM\n", (int)r->pid);
		}
		live++;
	}
	return live;
}

static void reap_tick(lv_timer_t *t) {
	if (reap_poll()) return;
	lv_timer_delete(t);
	ls.reap_timer = NULL;
}

static void reap_wait(void) {
	while (reap_poll()) {
		struct timespec ts = {0, 10 * 1000000L};
		nanosleep(&ts, NULL);
	}
}

static void reap_add(pid_t pid) {
	for (size_t i = 0; i < MAX_REAP; i++) {
		if (ls.reap[i].pid > 0) continue;
		ls.reap[i] = (reap_t){.pid = pid, .t0 = now_ms()};
		if (!ls.reap_timer) ls.reap_timer = lv_timer_create(reap_tick, REAP_TICK_MS, NULL);
		return;
	}
	kill(pid, SIGKILL); /* too many at once: do not leave one running unseen */
	waitpid(pid, NULL, 0);
}

/* ---- the session ------------------------------------------------------------------------------ */

static void session_clear(void) {
	ls.sess = SESS_NONE;
	ls.offer_id = 0;
	ls.answered_id = 0;
	ls.nrate = 0;
}

static void rate_add(uint64_t ms, uint64_t bytes) {
	size_t i = ls.nrate++ % RATE_SAMPLES;
	ls.rate[i].ms = ms;
	ls.rate[i].bytes = bytes;
}

/* KB/s over the last 2 s: from the oldest sample in the window (or the one before it, when the window holds only
 * the newest) to now, so that a stalled transfer falls to 0. */
static uint32_t rate_kbs(uint64_t now) {
	size_t n = ls.nrate < RATE_SAMPLES ? ls.nrate : RATE_SAMPLES;
	if (n < 2) return 0;
	size_t newest = (ls.nrate - 1) % RATE_SAMPLES, base = newest;
	if (now - ls.rate[newest].ms > RATE_WINDOW_MS) return 0; /* nothing came for 2 s */
	for (size_t k = 1; k < n; k++) {
		size_t i = (ls.nrate - 1 - k) % RATE_SAMPLES;
		if (now - ls.rate[i].ms > RATE_WINDOW_MS) {
			if (base == newest) base = i;
			break;
		}
		base = i;
	}
	if (base == newest || now <= ls.rate[base].ms || ls.rate[newest].bytes < ls.rate[base].bytes) return 0;
	uint64_t bytes = ls.rate[newest].bytes - ls.rate[base].bytes;
	return (uint32_t)(bytes * 1000u / (now - ls.rate[base].ms) / 1024u);
}

/* The folder label of an absolute destination ("LocalSend", "Music › New", "SD card"). */
static void folder_label(const char *abs, char *out, size_t cap) {
	const char *root = library_dir();
	char rel[512];
	if (root && ls_folder_rel(root, abs, rel, sizeof rel)) ls_folder_label(rel, out, cap);
	else snprintf(out, cap, "%s", abs);
}

/* A session ended: its result for the page (and a toast when the page is hidden), a rescan when files came.
 * skipped: the files left out because they existed (only DONE knows them). */
static void finish(int received, int failed, int skipped, const char *reason, const char *folder_abs) {
	ls_result_text(received, failed, skipped, reason, ls.alias, ls.result, sizeof ls.result);
	if (folder_abs && *folder_abs) folder_label(folder_abs, ls.folder, sizeof ls.folder);
	printf("localsend: session ended: %d received, %d failed, %d skipped%s%s\n", received, failed, skipped,
		   *reason ? ", " : "", reason);
	ls.files_done = received;
	ls.files_total = received + failed;
	session_clear();
	ls.finished = true;
	library_t *lib = ui_library();
	if (received > 0 && ls.card && lib) {
		if (library_scan_start(lib)) {
			printf("localsend: library scan started\n");
		} else {
			printf("localsend: a library scan runs: another starts when it ends\n");
			ls.scan_pending = true;
		}
	}
	if (!ls.page_shown) ui_toast("%s", ls.result);
}

/* The helper goes with a session open: an offer's sheet closes (no toast: the sender did not give up), a transfer
 * ends with what it got. */
static void session_lost(void) {
	if (ls.sess == SESS_OFFER) {
		session_clear();
		ui_ls_offer_gone(NULL);
	} else if (ls.sess == SESS_RECEIVING) {
		finish(ls.received, ls.files_total - ls.received, 0, "error", NULL);
	}
}

/* ---- the app channel ------------------------------------------------------------------------ */

static void update(void);
static void helper_lost(const char *why);

static bool write_all(const uint8_t *buf, size_t n) {
	size_t done = 0;
	for (int tries = 0; done < n && tries < WRITE_TRIES;) {
		ssize_t w = write(ls.fd, buf + done, n - done);
		if (w > 0) {
			done += (size_t)w;
			continue;
		}
		if (w < 0 && errno == EINTR) continue;
		if (w < 0 && errno == EAGAIN) {
			struct pollfd p = {.fd = ls.fd, .events = POLLOUT};
			poll(&p, 1, 50);
			tries++;
			continue;
		}
		return false;
	}
	return done == n;
}

/* A frame of n text fields (none: no payload). False: not sent (a failed write loses the helper). */
static bool send_fields(uint8_t type, uint32_t id, const char *const *fields, size_t n_fields) {
	if (ls.fd < 0) return false;
	uint8_t buf[1024];
	size_t n = n_fields ? sp_encode_fields(buf, sizeof buf, type, id, fields, n_fields)
						: sp_encode(buf, sizeof buf, type, id, "", 0);
	if (!n) return false;
	if (!write_all(buf, n)) {
		helper_lost("write failed");
		return false;
	}
	return true;
}

/* A frame of one text field (NULL: no payload). */
static bool send_frame(uint8_t type, uint32_t id, const char *field) {
	return send_fields(type, id, &field, field ? 1 : 0);
}

static uint64_t field_u64(const char *s, size_t len) {
	char b[24];
	copy_text(b, sizeof b, s, len);
	return strtoull(b, NULL, 10);
}

/* The default destination: the remembered folder, or LocalSend/ when it is gone. */
static void default_folder(const char *root, char *out, size_t cap) {
	struct stat st;
	if (ls_folder_abs(root, prefs_get(PREF_DIR, DEFAULT_DIR), out, cap) && stat(out, &st) == 0 && S_ISDIR(st.st_mode))
		return;
	ls_folder_abs(root, DEFAULT_DIR, out, cap);
}

static void on_offer(const sp_frame_t *f) {
	const char *root = library_dir();
	if (ls.sess != SESS_NONE || !root) { /* the helper sends one at a time; this is only a guard */
		printf("localsend: an offer while %s: declined\n", root ? "a session is open" : "there is no card");
		send_frame(LS_ERR, f->id, "declined");
		return;
	}
	const uint8_t *p = f->payload, *rec;
	size_t left = f->len, rec_len;
	const char *s[4];
	size_t sl[4];
	if (!sp_next_record(&p, &left, &rec, &rec_len) || sp_fields(rec, rec_len, s, sl, 4) < 4) {
		printf("localsend: an offer not understood: declined\n");
		send_frame(LS_ERR, f->id, "declined");
		return;
	}
	copy_text(ls.alias, sizeof ls.alias, s[0], sl[0]);
	if (!ls.alias[0]) copy_text(ls.alias, sizeof ls.alias, s[1], sl[1]); /* no alias: the model */
	ls.files_total = (int)field_u64(s[2], sl[2]);
	ls.bytes_total = field_u64(s[3], sl[3]);
	char(*names)[256] = calloc(MAX_NAMES, sizeof *names);
	const char **np = calloc(MAX_NAMES, sizeof *np);
	size_t n = 0;
	while (names && np && n < MAX_NAMES && sp_next_record(&p, &left, &rec, &rec_len)) {
		if (sp_fields(rec, rec_len, s, sl, 2) < 1) continue;
		copy_text(names[n], sizeof names[n], s[0], sl[0]);
		np[n] = names[n];
		n++;
	}
	ui_ls_offer_t o;
	memset(&o, 0, sizeof o);
	struct statvfs v;
	uint64_t free_bytes = statvfs(root, &v) == 0 ? (uint64_t)v.f_bavail * v.f_frsize : 0;
	snprintf(o.title, sizeof o.title, "%s wants to send", ls.alias);
	ls_offer_body(np, n, ls.files_total, ls.bytes_total, free_bytes, o.body, sizeof o.body);
	o.fits = ls_fits(ls.bytes_total, free_bytes);
	default_folder(root, o.folder_abs, sizeof o.folder_abs);
	o.existing = ls_existing_parse(prefs_get(PREF_EXISTING, "skip"));
	free(names);
	free(np);
	ls.sess = SESS_OFFER;
	ls.offer_id = f->id;
	ls.files_done = 0;
	ls.received = 0;
	ls.bytes_done = 0;
	ls.name[0] = '\0';
	ls.finished = false;
	printf("localsend: %s offers %d files, %llu bytes%s\n", ls.alias, ls.files_total,
		   (unsigned long long)ls.bytes_total, o.fits ? "" : " (not enough space)");
	duties_wake(); /* the sheet is to be seen */
	ui_ls_offer(&o);
	notify();
}

static void on_gone(const sp_frame_t *f) {
	char b[16];
	copy_text(b, sizeof b, (const char *)f->payload, f->len);
	uint32_t id = (uint32_t)strtoul(b, NULL, 10);
	if (ls.sess == SESS_RECEIVING && id && id == ls.answered_id) {
		/* The sender went as the Accept went out: the helper made no session of it, so no DONE comes. */
		printf("localsend: %s gave up as the offer was accepted\n", ls.alias);
		finish(0, ls.files_total, 0, "sender_cancelled", NULL);
		update();
		return;
	}
	if (ls.sess != SESS_OFFER || id == 0 || id != ls.offer_id) return; /* answered already, or not ours */
	printf("localsend: %s gave up the offer\n", ls.alias);
	session_clear();
	ui_ls_offer_gone(ls.alias);
	update();
}

static void on_progress(const sp_frame_t *f) {
	const char *s[6];
	size_t sl[6];
	size_t n = ls.sess == SESS_RECEIVING ? sp_fields(f->payload, f->len, s, sl, 6) : 0;
	if (n < 5) return;
	ls.files_done = (int)field_u64(s[0], sl[0]);
	ls.files_total = (int)field_u64(s[1], sl[1]);
	ls.bytes_done = field_u64(s[2], sl[2]);
	ls.bytes_total = field_u64(s[3], sl[3]);
	copy_text(ls.name, sizeof ls.name, s[4], sl[4]);
	if (n >= 6) ls.received = (int)field_u64(s[5], sl[5]);
	rate_add(now_ms(), ls.bytes_done);
	notify();
}

static void on_done(const sp_frame_t *f) {
	const char *s[5];
	size_t sl[5];
	size_t n = sp_fields(f->payload, f->len, s, sl, 5);
	if (n < 4) {
		printf("localsend: DONE not understood\n");
		return;
	}
	int skipped = n >= 5 ? (int)field_u64(s[4], sl[4]) : 0; /* a helper before the skipped count sends four */
	char reason[24], folder[512];
	copy_text(reason, sizeof reason, s[2], sl[2]);
	copy_text(folder, sizeof folder, s[3], sl[3]);
	if (ls.sess != SESS_RECEIVING) return; /* the session was given up here already */
	finish((int)field_u64(s[0], sl[0]), (int)field_u64(s[1], sl[1]), skipped, reason, folder);
	update(); /* a hidden page's helper stops now */
}

static void on_hello_reply(const sp_frame_t *f) {
	ls.hello_id = 0;
	if (ls.hello_timer) lv_timer_delete(ls.hello_timer);
	ls.hello_timer = NULL;
	if (f->type != LS_OK) {
		ls.failed = true;
		copy_text(ls.error, sizeof ls.error, (const char *)f->payload, f->len);
		if (!ls.error[0]) snprintf(ls.error, sizeof ls.error, "%s", TR_MARK("refused"));
		printf("localsend: the helper refused HELLO: %s\n", ls.error);
		update();
		return;
	}
	ls.hello_ok = true;
	printf("localsend: helper ready on %s\n", ls.helper_ip);
	notify();
}

static void on_frame(const sp_frame_t *f) {
	switch (f->type) {
	case LS_OK:
	case LS_ERR:
		if (ls.hello_id && f->id == ls.hello_id) on_hello_reply(f);
		break;
	case LS_OFFER: on_offer(f); break;
	case LS_GONE: on_gone(f); break;
	case LS_PROGRESS: on_progress(f); break;
	case LS_DONE: on_done(f); break;
	case LS_PEER: {
		char alias[64];
		copy_text(alias, sizeof alias, (const char *)f->payload, f->len);
		printf("localsend: peer %s\n", alias);
		break;
	}
	default: printf("localsend: frame type 0x%02x ignored\n", f->type); break;
	}
}

static void on_app_fd(int fd, short revents, void *ud) {
	(void)ud;
	(void)revents;
	unsigned gen = ls.gen;
	for (;;) {
		if (ls.rx_cap - ls.rx_len < 16384) {
			size_t cap = ls.rx_cap ? ls.rx_cap * 2 : 65536;
			uint8_t *n = realloc(ls.rx, cap);
			if (!n) {
				helper_lost("out of memory");
				return;
			}
			ls.rx = n;
			ls.rx_cap = cap;
		}
		ssize_t r = read(fd, ls.rx + ls.rx_len, ls.rx_cap - ls.rx_len);
		if (r == 0) {
			helper_lost("channel closed");
			return;
		}
		if (r < 0) {
			if (errno == EINTR) continue;
			if (errno == EAGAIN) break;
			helper_lost("channel broken");
			return;
		}
		ls.rx_len += (size_t)r;
		size_t at = 0;
		for (;;) {
			sp_frame_t f;
			int used = sp_decode(ls.rx + at, ls.rx_len - at, &f);
			if (used < 0) {
				helper_lost("channel out of step");
				return;
			}
			if (used == 0) break;
			on_frame(&f);
			if (ls.gen != gen) return; /* the frame ended the helper */
			at += (size_t)used;
		}
		if (at) {
			memmove(ls.rx, ls.rx + at, ls.rx_len - at);
			ls.rx_len -= at;
		}
	}
	if (ls.rx_len == 0 && ls.rx_cap > 262144) {
		free(ls.rx);
		ls.rx = NULL;
		ls.rx_cap = 0;
	}
}

/* ---- starting and stopping ------------------------------------------------------------------ */

/* The channel closed and the process left to be reaped. The session is the caller's. */
static void teardown(void) {
	if (ls.pid <= 0 && ls.fd < 0) return;
	ls.gen++;
	if (ls.fd >= 0) {
		loop_remove(ls.loop, ls.fd);
		close(ls.fd);
	}
	ls.fd = -1;
	if (ls.pid > 0) reap_add(ls.pid);
	ls.pid = 0;
	ls.rx_len = 0;
	ls.hello_ok = false;
	ls.hello_id = 0;
	if (ls.hello_timer) lv_timer_delete(ls.hello_timer);
	ls.hello_timer = NULL;
	duties_set_lsend(false);
	printf("localsend: helper stopped\n");
}

/* The helper could not start: the page shows why, with Retry. */
static void fail(const char *why) {
	printf("localsend: couldn't start: %s\n", why);
	ls.failed = true;
	snprintf(ls.error, sizeof ls.error, "%s", why); /* English; lsend_ui_state translates it */
	session_lost();
	teardown();
}

static void hello_late(lv_timer_t *t) {
	lv_timer_delete(t);
	ls.hello_timer = NULL;
	fail(TR_MARK("no reply"));
	update();
}

/* The helper went by itself: one that never answered HELLO failed to start; a second loss within a minute stops
 * it until the person retries; else it starts again if it is still wanted. */
static void helper_lost(const char *why) {
	if (ls.pid <= 0 && ls.fd < 0) return;
	printf("localsend: helper lost: %s\n", why);
	if (!ls.hello_ok) {
		fail(TR_MARK("stopped at start"));
	} else {
		uint64_t now = now_ms();
		session_lost();
		teardown();
		if (sp_second_loss(ls.last_loss_ms, now)) {
			printf("localsend: lost twice within a minute: not started again until asked\n");
			ls.failed = true;
			snprintf(ls.error, sizeof ls.error, "%s", TR_MARK("stopped"));
		}
		ls.last_loss_ms = now;
	}
	update();
}

/* The helper's channel is fd 3, nothing else of ours. */
static void helper_setup(void *arg) {
	int a = fcntl(*(const int *)arg, F_DUPFD, APP_FD + 1);
	if (a < 0 || dup2(a, APP_FD) < 0) _exit(127);
	child_close_from(APP_FD + 1);
	setsid();
	bgprio_child();
}

static bool spawn(char *ip) {
	if (ls.pid > 0) return true;
	const char *bin = getenv("R1_LSEND_BIN");
	if (!bin || !*bin) bin = DEFAULT_HELPER;
	const char *pv = getenv("R1_LSEND_PORT");
	char port[8];
	snprintf(port, sizeof port, "%d", pv && atoi(pv) > 0 && atoi(pv) < 65536 ? atoi(pv) : DEFAULT_PORT);
	const char *argv[12];
	int n = 0;
	argv[n++] = "r1send";
	argv[n++] = "--port";
	argv[n++] = port;
	argv[n++] = "--ip";
	argv[n++] = ip;
	argv[n++] = "--alias";
	argv[n++] = ALIAS;
	argv[n++] = "--id-file";
	argv[n++] = ls.id_file;
	const char *nm = getenv("R1_LSEND_NO_MULTICAST");
	if (nm && *nm && strcmp(nm, "0") != 0) argv[n++] = "--no-multicast";
	argv[n] = NULL;
	char dir[600];
	snprintf(dir, sizeof dir, "%s", ls.id_file);
	char *slash = strrchr(dir, '/');
	if (slash) *slash = '\0';
	fs_make_dirs(dir); /* the helper makes the id file in it */
	int app[2];
	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, app) < 0) {
		fail(TR_MARK("no channel"));
		return false;
	}
	fflush(stdout);
	pid_t pid = child_start(bin, argv, helper_setup, &app[1]);
	if (pid < 0) {
		close(app[0]);
		close(app[1]);
		fail(TR_MARK("cannot run r1send"));
		return false;
	}
	close(app[1]);
	fcntl(app[0], F_SETFL, fcntl(app[0], F_GETFL) | O_NONBLOCK);
	ls.pid = pid;
	ls.fd = app[0];
	ls.hello_ok = false;
	snprintf(ls.helper_ip, sizeof ls.helper_ip, "%s", ip);
	duties_set_lsend(true); /* no suspend while it runs */
	if (!loop_add(ls.loop, ls.fd, POLLIN, on_app_fd, NULL)) {
		fail(TR_MARK("cannot watch the channel"));
		return false;
	}
	printf("localsend: helper started (pid %d) on %s:%s\n", (int)pid, ip, port);
	uint32_t id = ls.next_id++;
	if (!ls.next_id) ls.next_id = 1;
	ls.hello_id = id;
	if (send_frame(LS_HELLO, id, "1") && ls.pid > 0) ls.hello_timer = lv_timer_create(hello_late, HELLO_LIMIT_MS, NULL);
	return ls.pid > 0;
}

/* Receiving stopped (the page hidden or the screen off, no session, no helper): Wi-Fi goes back off if LocalSend
 * turned it on, unless the person went to the Wi-Fi page or Spotify or a station uses it; while podcast work runs, it
 * is the podcasts' to turn off after it. Decided once the page is left: ours is kept for a return from the Wi-Fi page,
 * and at a screen off that Spotify or a station kept on, for the page's leaving. */
static void receiving_stopped(void) {
	pod_wifi_recheck(); /* Wi-Fi the podcasts turned on, left on for the helper, goes off now */
	if (!ls.ours || ls.left_to_wifi) return;
	if (pod_wifi_adopt()) { /* a refresh or a download runs on it */
		ls.ours = false;
		return;
	}
	ui_wifi_state_t w;
	wifi_state(&w);
	bool spotify = spotify_helper_running(), radio = radio_running();
	bool off = ls_wifi_back_off(ls.ours, w.on, ls.left_to_wifi, spotify, radio);
	ls.ours = ls_wifi_still_ours(ls.ours, w.on, ls.left_to_wifi, spotify, radio, ls.page_shown);
	if (!off) return;
	printf("localsend: Wi-Fi back off\n");
	wifi_set_on(false);
}

/* Starts or stops the helper as the rules say, then tells the page. Safe to re-enter (wifi_set_on calls back). */
static void update(void) {
	char ip[16];
	bool conn = connected(ip);
	bool want = !ls.failed && ls_helper_wanted(ls.page_shown, !ls.dark, ls.sess == SESS_OFFER,
										   ls.sess == SESS_RECEIVING, conn, ls.card);
	if (want && ls.pid <= 0) {
		spawn(ip);
	} else if (!want && ls.pid > 0) {
		printf("localsend: stopping the helper: %s\n",
			   !ls.card ? "no card" : !conn ? "no network" : ls.failed ? ls.error : "not needed");
		session_lost();
		teardown();
	}
	bool active = (ls.page_shown && !ls.dark) || ls.sess != SESS_NONE || ls.pid > 0;
	bool stopped = ls.active && !active;
	ls.active = active;
	if (stopped) receiving_stopped();
	notify();
}

/* ---- lsend.h -------------------------------------------------------------------------------- */

void lsend_start(loop_t *loop) {
	ls.loop = loop;
	snprintf(ls.id_file, sizeof ls.id_file, "%s/localsend/id", system_state_dir());
	ls.card = ui_library() != NULL;
}

void lsend_shutdown(void) {
	ls.page_shown = false;
	session_clear();
	teardown();
	reap_wait();
	if (ls.reap_timer) lv_timer_delete(ls.reap_timer);
	ls.reap_timer = NULL;
	free(ls.rx);
	ls.rx = NULL;
	ls.rx_cap = 0;
	if (ls.active) receiving_stopped(); /* Wi-Fi as it was before the page, for the next run too */
	ls.active = false;
}

void lsend_wifi_changed(bool connected_now, const char *ip) {
	if (!env_ip() && connected_now && ls.pid > 0 && strcmp(ip ? ip : "", ls.helper_ip) != 0) {
		printf("localsend: the address changed: restarting the helper\n");
		session_lost();
		teardown();
	}
	update();
}

void lsend_library_event(const lib_event_t *ev) {
	if (ev->type != LIB_SCAN_DONE && ev->type != LIB_SCAN_FAILED) return;
	if (!ls.scan_pending) return;
	ls.scan_pending = false;
	library_t *lib = ui_library();
	if (!lib || !ls.card) return;
	if (library_scan_start(lib)) printf("localsend: library scan started (for the files received)\n");
	else printf("localsend: the library scan did not start\n");
}

void lsend_wifi_touched(void) {
	ls.ours = false;
}

void lsend_card_changed(bool online) {
	bool card = online && ui_library() != NULL;
	if (card != ls.card) {
		ls.card = card;
		if (!card) ls.scan_pending = false;
		if (!card && ls.sess == SESS_RECEIVING) {
			send_frame(LS_CANCEL, 0, NULL);
			finish(ls.received, ls.files_total - ls.received, 0, "cancelled", NULL);
		}
		update(); /* no card: the helper stops (an open offer's sheet closes) */
	}
	ui_ls_changed(); /* an open page shows the card's state now */
}

/* The shown page becomes visible (shown, or the screen came on under it): Wi-Fi on if it is off. */
static void page_visible(void) {
	ls.left_to_wifi = false;
	ui_wifi_state_t w;
	wifi_state(&w);
	if (!env_ip() && !w.on) {
		printf("localsend: turning Wi-Fi on\n");
		ls.ours = true;
		wifi_set_on_for_work(); /* calls lsend_wifi_changed; not saved as the person's wifi.on */
	}
}

void lsend_screen(bool on) {
	if (ls.dark == !on) return;
	ls.dark = !on;
	/* Hidden, only an open offer cares: it does not hold the helper in the dark (its sheet closes). */
	if (!ls.page_shown && ls.sess != SESS_OFFER) return;
	if (on && ls.page_shown) { /* as a fresh show, but a result that came in the dark stays for the person to see */
		ls.failed = false;
		ls.last_loss_ms = 0;
		page_visible();
	} else if (!on && ls.sess != SESS_RECEIVING) {
		printf("localsend: the screen is off: receiving stops until it is on\n");
	}
	update();
}

/* ---- the UI's actions ---------------------------------------------------------------------- */

void lsend_ui_page(bool shown, bool to_wifi) {
	if (shown) {
		if (!ls.page_shown) { /* a fresh show: a failed start is tried again, an old result goes */
			ls.failed = false;
			ls.last_loss_ms = 0;
			if (ls.sess == SESS_NONE) ls.finished = false;
		}
		ls.page_shown = true;
		page_visible();
	} else {
		ls.page_shown = false;
		ls.left_to_wifi = to_wifi;
	}
	update();
}

void lsend_ui_state(ui_ls_state_t *out) {
	memset(out, 0, sizeof *out);
	ui_wifi_state_t w;
	wifi_state(&w);
	char ip[16];
	bool conn = connected(ip);
	if (!ls.card) out->phase = UI_LS_NO_CARD;
	else if (!conn)
		out->phase = w.on && (w.starting || w.conn == UI_WIFI_CONN_CONNECTING || w.conn == UI_WIFI_CONN_ADDRESSING)
						 ? UI_LS_WIFI_STARTING
						 : UI_LS_NO_NETWORK;
	else if (ls.failed) out->phase = UI_LS_FAILED;
	else if (ls_helper_wanted(ls.page_shown, !ls.dark, ls.sess == SESS_OFFER, ls.sess == SESS_RECEIVING, conn,
							  ls.card) &&
			 (ls.pid <= 0 || !ls.hello_ok))
		out->phase = UI_LS_STARTING;
	else if (ls.sess == SESS_OFFER) out->phase = UI_LS_OFFER;
	else if (ls.sess == SESS_RECEIVING) out->phase = UI_LS_RECEIVING;
	else if (ls.finished) out->phase = UI_LS_FINISHED;
	else out->phase = UI_LS_WAITING;
	snprintf(out->alias, sizeof out->alias, "%s", ls.alias);
	snprintf(out->ssid, sizeof out->ssid, "%s", w.ssid);
	snprintf(out->ip, sizeof out->ip, "%s", ls.pid > 0 ? ls.helper_ip : ip);
	/* TR: a short technical reason shown under a failed LocalSend start: "no channel", "cannot run r1send", "stopped at start", "refused", "stopped", "no reply", "cannot watch the channel". */
	snprintf(out->error, sizeof out->error, "%s", tr(ls.error)); /* the helper's own text passes as it is */
	out->files_done = ls.files_done;
	out->files_total = ls.files_total;
	out->bytes_done = ls.bytes_done;
	out->bytes_total = ls.bytes_total;
	out->rate_kbs = ls.sess == SESS_RECEIVING ? rate_kbs(now_ms()) : 0;
	snprintf(out->name, sizeof out->name, "%s", ls.name);
	snprintf(out->result, sizeof out->result, "%s", ls.result);
	snprintf(out->folder, sizeof out->folder, "%s", ls.folder);
	out->session = ls.sess != SESS_NONE;
}

void lsend_ui_answer(bool accept, const char *folder_abs, ui_ls_existing_t existing) {
	if (ls.sess != SESS_OFFER || !ls.offer_id || ls.fd < 0) {
		printf("localsend: an answer to an offer that is gone: ignored\n");
		return;
	}
	uint32_t id = ls.offer_id;
	ls.offer_id = 0;
	const char *root = library_dir();
	char rel[512];
	if (accept && folder_abs && root && ls_folder_rel(root, folder_abs, rel, sizeof rel) && fs_make_dirs(folder_abs)) {
		const char *ok[2] = {folder_abs, ls_existing_name(existing)};
		if (!send_fields(LS_OK, id, ok, 2)) return; /* the helper is lost: so is the offer */
		prefs_set(PREF_DIR, rel);
		prefs_set(PREF_EXISTING, ok[1]);
		folder_label(folder_abs, ls.folder, sizeof ls.folder);
		ls.sess = SESS_RECEIVING;
		ls.answered_id = id;
		ls.nrate = 0;
		rate_add(now_ms(), 0);
		printf("localsend: accepted into %s (if a file exists: %s)\n", folder_abs, ok[1]);
	} else {
		if (accept) printf("localsend: the folder %s cannot be used: declined\n", folder_abs ? folder_abs : "(none)");
		else printf("localsend: declined\n");
		session_clear();
		send_frame(LS_ERR, id, "declined");
	}
	update();
}

void lsend_ui_cancel(void) {
	if (ls.sess != SESS_RECEIVING) return;
	printf("localsend: cancel\n");
	send_frame(LS_CANCEL, 0, NULL); /* the helper's DONE ends the session */
}

void lsend_ui_retry(void) {
	ls.failed = false;
	ls.error[0] = '\0';
	ls.last_loss_ms = 0;
	update();
}

bool lsend_helper_running(void) {
	return ls.pid > 0;
}
