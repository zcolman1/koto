/* The Wi-Fi stack: wifistack.h's calls, the event queue, and the real stack
 * on wpa_supplicant, udhcpc and netlink. The fake is wifistack_fake.c.
 *
 * Threads: the app thread owns the connection state, the join (wpajoin), the
 * attached event socket, the netlink socket and the join's 1 s tick, all in
 * the loop. One worker thread runs the jobs: bring-up and teardown, every
 * request on the request socket (2 s replies), ntpdate. The worker never
 * waits on the app thread: what it learns comes back as messages on a queue
 * in the loop (the event and netlink sockets it opens are handed over that
 * way), and the data behind them (scan rows, saved networks, STATUS) in a
 * snapshot under a mutex. A power generation, bumped by every off, makes
 * stale jobs and messages give up. */
#include "src/core/msgq.h"
#include "src/device/child.h"
#include "src/device/radio.h"
#include "src/device/rtc.h"
#include "src/device/wifistack_impl.h"
#include "src/device/wpajoin.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EVENT_CAPACITY 64

/* --- wifistack.h: the calls, the event queue ----------------------------------- */

static const wfs_ops_t *ops;
static msgq_t *events;
static atomic_bool state_queued, scan_queued;

bool wifistack_start(loop_t *loop) {
	if (ops) return true;
	events = msgq_create(sizeof(wifi_event_t), EVENT_CAPACITY);
	if (!events) return false;
	const wfs_ops_t *o = &wfs_real;
#ifndef R1_TARGET
	const char *fake = getenv("R1_WIFI_FAKE");
	if (fake && strcmp(fake, "1") == 0) o = &wfs_fake;
#endif
	atomic_store(&state_queued, false);
	atomic_store(&scan_queued, false);
	if (!o->start(loop)) {
		msgq_destroy(events);
		events = NULL;
		return false;
	}
	ops = o;
	return true;
}

void wifistack_power(bool on) {
	if (ops) ops->power(on);
}

bool wifistack_down_now(int limit_ms) {
	return ops ? ops->down_now(limit_ms) : true;
}

void wifistack_scan(void) {
	if (ops) ops->scan();
}

size_t wifistack_networks(wifi_net_t *out, size_t cap) {
	return ops && out ? ops->networks(out, cap) : 0;
}

void wifistack_status(wifi_status_t *out) {
	if (!out) return;
	memset(out, 0, sizeof *out);
	if (ops) ops->status(out);
}

void wifistack_join(const char *ssid, const char *pass) {
	if (!ops) return;
	if (!ssid || !ssid[0] || strlen(ssid) > WPA_SSID_MAX) {
		wfs_post_join(WIFI_JOIN_FAILED);
		return;
	}
	ops->join(ssid, pass);
}

void wifistack_join_cancel(void) {
	if (ops) ops->join_cancel();
}

void wifistack_forget(const char *ssid) {
	if (ops && ssid && ssid[0] && strlen(ssid) <= WPA_SSID_MAX) ops->forget(ssid);
}

void wifistack_set_clock(void) {
	if (ops) ops->set_clock();
}

int wifistack_event_fd(void) {
	return events ? msgq_fd(events) : -1;
}

bool wifistack_poll_event(wifi_event_t *ev) {
	if (!events || !msgq_pop(events, ev)) return false;
	if (ev->type == WIFI_EV_STATE) atomic_store(&state_queued, false);
	if (ev->type == WIFI_EV_SCAN) atomic_store(&scan_queued, false);
	return true;
}

void wifistack_stop(void) {
	if (!ops) return;
	ops->stop();
	ops = NULL;
	msgq_destroy(events);
	events = NULL;
}

bool wifistack_fake_script(const char *line) {
	return ops && ops->script && line ? ops->script(line) : false;
}

void wfs_post(const wifi_event_t *ev) {
	if (!events) return;
	atomic_bool *once = ev->type == WIFI_EV_STATE ? &state_queued : ev->type == WIFI_EV_SCAN ? &scan_queued : NULL;
	if (once && atomic_exchange(once, true)) return;
	if (!msgq_push(events, ev)) {
		fprintf(stderr, "wifi: event queue full, event %d dropped\n", (int)ev->type);
		if (once) atomic_store(once, false);
	}
}

void wfs_post_simple(wifi_event_type_t type, bool ok, const char *error) {
	wifi_event_t ev = {.type = type, .ok = ok};
	if (error) snprintf(ev.error, sizeof ev.error, "%s", error);
	wfs_post(&ev);
}

void wfs_post_join(wifi_join_t result) {
	wifi_event_t ev = {.type = WIFI_EV_JOIN_DONE, .ok = result == WIFI_JOIN_OK, .join = result};
	wfs_post(&ev);
}

size_t wfs_list(const wpa_bss_t *rows, size_t n, const char *exclude, const char (*saved)[WPA_SSID_MAX + 1],
				size_t nsaved, wifi_net_t *out, size_t cap) {
	wpa_bss_t list[20];
	size_t m = wpa_scan_list(rows, n, exclude, list, cap < 20 ? cap : 20);
	for (size_t i = 0; i < m; i++) {
		wifi_net_t *w = &out[i];
		memset(w, 0, sizeof *w);
		memcpy(w->ssid, list[i].ssid, sizeof w->ssid);
		w->level = list[i].level;
		w->sec = list[i].sec;
		for (size_t k = 0; k < nsaved && !w->saved; k++) w->saved = strcmp(saved[k], w->ssid) == 0;
	}
	return m;
}

bool wfs_cmdline_wlan0(const char *cmdline, size_t len) {
	size_t i = 0;
	while (cmdline && i < len) {
		const char *arg = cmdline + i;
		size_t n = strnlen(arg, len - i);
		if ((n == 5 && memcmp(arg, "wlan0", 5) == 0) || (n == 7 && memcmp(arg, "-iwlan0", 7) == 0)) return true;
		i += n + 1;
	}
	return false;
}


/* --- the real stack: constants, shared state ------------------------------------ */

#ifdef R1_TARGET
static const bool on_device = true;
#else
static const bool on_device = false;
#endif

#define IFACE "wlan0"
#define CTRL_DIR "/tmp/r1-wpa"
#define CONF_DIR "/data/koto" /* main.c moved /data/r1player here; a link keeps the old name */
#define CONF_PATH CONF_DIR "/wpa_supplicant.conf"
#define CONF_TEXT "ctrl_interface=" CTRL_DIR "\nupdate_config=1\nap_scan=1\n"
#define WPA_SUPPLICANT "/usr/sbin/wpa_supplicant"
#define UDHCPC "/sbin/udhcpc"
#define IFCONFIG "/sbin/ifconfig"
#define RFKILL "/usr/sbin/rfkill"
#define NTPDATE "/usr/bin/ntpdate"
#define DHCP_SCRIPT "/usr/share/udhcpc/default.script"
#define RESOLV_CONF "/etc/resolv.conf"

#define REPLY_MS 2000		/* a control request's reply */
#define SOCKET_WAIT_MS 3000 /* wpa_supplicant's socket after it starts */
#define CHILD_MS 5000		/* rfkill, ifconfig, wpa_supplicant -B */
#define IFUP_MS 10000		/* ifconfig wlan0 up: the driver loads the firmware */
#define TERMINATE_MS 1000	/* after TERMINATE, then SIGKILL */
#define KILL_GRACE_MS 1000	/* after SIGTERM, then SIGKILL */
#define CLOCK_MS 10000		/* ntpdate */
#define UDHCPC_MS 1000		/* for udhcpc to show in /proc */
#define WATCH_MS 10000		/* while up and idle: PING, to notice a daemon that died */
#define TICK_MS 1000		/* the join's deadline check */
#define DNS_POLL_MS 100		/* resolv.conf while the address waits for its name server */
#define DNS_WAIT_MS 3000	/* then connected without one: a network that gives none */
#define POLL_STEP_MS 50

#define SCAN_ROWS 64 /* generous: wpa_parse_scan_results cuts in scan order */
#define SAVED_MAX 32
#define REPLY_CAP 8192 /* wpa_supplicant's replies are at most 4096 */
#define JOB_CAPACITY 32
#define MSG_CAPACITY 32

typedef enum { J_LEFTOVER, J_UP, J_DOWN, J_SCAN, J_RESULTS, J_STATUS, J_JOIN, J_ACTS, J_FORGET, J_CLOCK, J_RENEW, J_RELEASE, J_QUIT } job_type_t;

typedef struct {
	job_type_t type;
	unsigned gen;  /* the power generation it was asked in */
	unsigned seq;  /* J_JOIN: the join's; J_DOWN: the down's (0: no one waits) */
	bool quiet;	   /* J_DOWN: no WIFI_EV_POWERED (a loss, or down already) */
	int id;		   /* J_ACTS: the network */
	unsigned acts; /* J_ACTS: WJ_ACT_* bits */
	char ssid[WPA_SSID_MAX + 1];
	bool has_pass;
	char pass[64];
} job_t;

typedef enum { M_UP, M_LOST, M_SCAN, M_STATUS, M_SAVED, M_JOIN } msg_type_t;

typedef struct {
	msg_type_t type;
	unsigned gen, seq;
	bool ok;
	int fd_ev, fd_nl; /* M_UP: the app thread's from now on */
	int id;			  /* M_JOIN: the network joined */
	bool added;		  /* M_JOIN: ADD_NETWORK made it */
	char error[96];	  /* M_UP !ok */
} msg_t;

/* What the worker learned, for the app thread (under mu). */
static struct {
	pthread_mutex_t mu;
	wpa_bss_t rows[SCAN_ROWS];
	size_t nrows;
	wpa_network_t saved[SAVED_MAX];
	size_t nsaved;
	wpa_status_t st;
	int rssi; /* 0: unknown */
} snap = {.mu = PTHREAD_MUTEX_INITIALIZER};

/* The worker's own. */
static struct {
	int req;		  /* the request socket, -1 */
	int ev, nl;		  /* opened by the bring-up until handed to the app thread, -1 */
	char req_path[108], ev_path[108];
	unsigned sock_n;  /* client socket names */
	bool touched;	  /* something came up since the last teardown */
	bool up;		  /* the bring-up finished */
	unsigned up_gen;  /* its generation */
	bool lost;		  /* a request found the daemon gone */
	unsigned join_active; /* the join whose SELECT_NETWORK is in effect (its seq), 0: none */
	int join_added;		  /* its ADD_NETWORK block, -1 */
	bool save_pending;	  /* a forget's SAVE_CONFIG, held until that join ends */
} ws = {.req = -1, .ev = -1, .nl = -1, .join_added = -1};

/* The app thread's, but for gen (any thread) and the down handshake (under mu). */
static struct rstate {
	loop_t *loop;
	bool running;
	pthread_t thread;
	msgq_t *jobs, *msgs;
	atomic_uint gen;
	pthread_mutex_t mu;
	pthread_cond_t cv;
	unsigned down_seq, down_done;
	/* the app thread's */
	bool on, starting;
	int fd_ev, fd_nl, fd_tick;
	unsigned ifindex;
	bool assoc;		 /* associated: CTRL-EVENT-CONNECTED, until DISCONNECTED */
	bool trying;	 /* not associated, wpa_supplicant trying a saved network */
	bool have_addr;	 /* wlan0 has an IPv4 address */
	bool dns_ok;	 /* and resolv.conf a name server, or DNS_WAIT_MS passed: CONNECTED */
	bool dns_waited; /* "waiting for a name server" logged for this address */
	int64_t addr_ms; /* when this address showed */
	int cur_id;		 /* the network block associated (CONNECTED's id), -1 */
	int lease_id;	 /* the one the address was got on, -1 */
	char ip[16];
	char net_ssid[WPA_SSID_MAX + 1]; /* the network we are on, or trying */
	wifi_status_t shown;			 /* the last state posted (level filled in on reading) */
	wpajoin_t wj;
	unsigned link_seq; /* bumped by each CONNECTED and DISCONNECTED: older STATUS gives way */
	bool join_asked;  /* a J_JOIN not yet answered (M_JOIN) */
	bool join_assoc;  /* the join's network associated since it started */
	unsigned join_seq;
	atomic_uint join_live; /* the join still wanted (its seq), 0: none; the worker skips or undoes others */
	int tick_ms; /* the tick's period, 0 off */
	char join_ssid[WPA_SSID_MAX + 1];
	bool test_addr; /* test mode: wfs_test_addr's */
	char test_ip[16];
} rs = {.fd_ev = -1, .fd_nl = -1, .fd_tick = -1};

const char *wfs_test_ctrl_dir;
const char *wfs_test_resolv;

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void pause_ms(int ms) {
	struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000};
	while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {}
}

/* memset that the compiler keeps: passwords leave memory once used. */
static void wipe(void *p, size_t n) {
	volatile unsigned char *v = p;
	while (n--) *v++ = 0;
}

static const char *ctrl_dir(void) {
	return wfs_test_ctrl_dir ? wfs_test_ctrl_dir : CTRL_DIR;
}

/* The R1's daemons, radio and netlink: on the R1 and not under test. */
static bool daemons(void) {
	return on_device && !wfs_test_ctrl_dir;
}

static bool stale(unsigned gen) {
	return atomic_load(&rs.gen) != gen;
}

/* An SSID for the log: control bytes as '?'. */
static const char *loggable(const char *ssid, char out[WPA_SSID_MAX + 1]) {
	size_t i = 0;
	for (; ssid[i] && i < WPA_SSID_MAX; i++) out[i] = (unsigned char)ssid[i] < 0x20 || ssid[i] == 0x7f ? '?' : ssid[i];
	out[i] = '\0';
	return out;
}

/* --- processes and files (the worker, on the R1) --------------------------------- */

static bool read_small(const char *path, char *buf, size_t cap, size_t *len) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return false;
	ssize_t n = read(fd, buf, cap - 1);
	close(fd);
	if (n < 0) return false;
	buf[n] = '\0';
	if (len) *len = (size_t)n;
	return true;
}

/* /proc/<pid>/status says it catches sig (SigCgt): its handlers are set up. */
static bool catches(const char *pid, int sig) {
	char path[64], buf[2048];
	snprintf(path, sizeof path, "/proc/%.20s/status", pid);
	if (!read_small(path, buf, sizeof buf, NULL)) return false;
	const char *c = strstr(buf, "SigCgt:");
	return c && (strtoull(c + 7, NULL, 16) >> (sig - 1) & 1);
}

/* Each process called name (comm, cut to 15) whose command line names wlan0
 * gets sig (0: just counted); handled: only one that catches sig (a signal
 * whose default is to end it must not reach it before its handlers). */
static int each_daemon_if(const char *name, int sig, bool handled) {
	DIR *dir = opendir("/proc");
	if (!dir) return 0;
	int n = 0;
	struct dirent *de;
	while ((de = readdir(dir))) {
		if (!isdigit((unsigned char)de->d_name[0])) continue;
		char path[64], buf[1024];
		size_t len;
		snprintf(path, sizeof path, "/proc/%.20s/comm", de->d_name);
		if (!read_small(path, buf, sizeof buf, NULL)) continue;
		buf[strcspn(buf, "\n")] = '\0';
		if (strncmp(buf, name, 15) != 0) continue;
		snprintf(path, sizeof path, "/proc/%.20s/cmdline", de->d_name);
		if (!read_small(path, buf, sizeof buf, &len) || !wfs_cmdline_wlan0(buf, len)) continue; /* a zombie's is empty */
		pid_t pid = (pid_t)atoi(de->d_name);
		if (pid <= 1 || (handled && !catches(de->d_name, sig))) continue;
		n++;
		if (sig) kill(pid, sig);
	}
	closedir(dir);
	return n;
}

static int each_daemon(const char *name, int sig) {
	return each_daemon_if(name, sig, false);
}

/* ntpdate, if the clock job runs one: killed, so a down is not held up by it
 * (child_run then returns at once). The app thread, on the R1. */
static void kill_ntpdate(void) {
	if (!daemons()) return;
	DIR *dir = opendir("/proc");
	if (!dir) return;
	struct dirent *de;
	while ((de = readdir(dir))) {
		char path[64], comm[32];
		if (!isdigit((unsigned char)de->d_name[0])) continue;
		snprintf(path, sizeof path, "/proc/%.20s/comm", de->d_name);
		if (!read_small(path, comm, sizeof comm, NULL) || strncmp(comm, "ntpdate\n", 8) != 0) continue;
		pid_t pid = (pid_t)atoi(de->d_name);
		if (pid > 1 && kill(pid, SIGKILL) == 0) printf("wifi: ntpdate stopped for the down\n");
	}
	closedir(dir);
}

/* first (0: none) to each, up to grace_ms for them to go, then SIGKILL. True once none is left. */
static bool stop_daemons(const char *name, int first, int grace_ms) {
	if (!each_daemon(name, first)) return true;
	int64_t end = now_ms() + grace_ms;
	while (each_daemon(name, 0) && now_ms() < end) pause_ms(POLL_STEP_MS);
	if (!each_daemon(name, 0)) return true;
	printf("wifi: %s killed\n", name);
	each_daemon(name, SIGKILL);
	end = now_ms() + KILL_GRACE_MS;
	while (each_daemon(name, 0) && now_ms() < end) pause_ms(POLL_STEP_MS);
	bool gone = !each_daemon(name, 0);
	if (!gone) printf("wifi: %s will not stop\n", name);
	return gone;
}

static int run(const char *const argv[], int limit_ms) {
	char line[160];
	int rc = child_run(argv, limit_ms, line, sizeof line);
	if (rc != 0) printf("wifi: %s %s: %d%s%s\n", argv[0], argv[1] ? argv[1] : "", rc, line[0] ? ": " : "", line);
	return rc;
}

/* Created on first use, mode 0600 (spec 4.2); an existing one is set 0600. */
static bool write_config(void) {
	struct stat st;
	if (stat(CONF_PATH, &st) == 0) return (st.st_mode & 0777) == 0600 || chmod(CONF_PATH, 0600) == 0;
	if (!dev_mkdir_p(CONF_DIR)) return false;
	const char *tmp = CONF_PATH ".new";
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0) return false;
	size_t n = strlen(CONF_TEXT);
	bool ok = fchmod(fd, 0600) == 0 && write(fd, CONF_TEXT, n) == (ssize_t)n && fsync(fd) == 0;
	ok = close(fd) == 0 && ok && rename(tmp, CONF_PATH) == 0;
	if (!ok) unlink(tmp);
	printf("wifi: %s %s\n", CONF_PATH, ok ? "created" : "couldn't be created");
	return ok;
}

/* --- the control sockets (the worker) ------------------------------------------- */

static void close_ctrl(int *fd, char *path) {
	if (*fd >= 0) close(*fd);
	*fd = -1;
	if (path[0]) unlink(path);
	path[0] = '\0';
}

/* A datagram socket bound to <dir>/r1-<pid>-<n>, connected to <dir>/wlan0; -1 on failure. */
static int open_ctrl(char *path, size_t cap) {
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un me = {.sun_family = AF_UNIX}, daemon = {.sun_family = AF_UNIX};
	int n = snprintf(me.sun_path, sizeof me.sun_path, "%s/r1-%d-%u", ctrl_dir(), (int)getpid(), ws.sock_n++);
	int m = snprintf(daemon.sun_path, sizeof daemon.sun_path, "%s/" IFACE, ctrl_dir());
	if (n <= 0 || (size_t)n >= sizeof me.sun_path || m <= 0 || (size_t)m >= sizeof daemon.sun_path) {
		close(fd);
		return -1;
	}
	unlink(me.sun_path);
	if (bind(fd, (struct sockaddr *)&me, sizeof me) < 0) {
		close(fd);
		return -1;
	}
	snprintf(path, cap, "%s", me.sun_path);
	if (connect(fd, (struct sockaddr *)&daemon, sizeof daemon) < 0) {
		close_ctrl(&fd, path);
		return -1;
	}
	return fd;
}

/* A crash's client sockets (ours are named r1-*). */
static void unlink_stale_clients(void) {
	DIR *dir = opendir(ctrl_dir());
	if (!dir) return;
	struct dirent *de;
	while ((de = readdir(dir))) {
		if (strncmp(de->d_name, "r1-", 3) != 0) continue;
		char path[400];
		snprintf(path, sizeof path, "%s/%s", ctrl_dir(), de->d_name);
		unlink(path);
	}
	closedir(dir);
}

static bool gone_errno(int e) {
	return e == ECONNREFUSED || e == ENOENT || e == ENOTCONN || e == ECONNRESET;
}

/* Sends cmd on fd and waits up to REPLY_MS for the reply (unsolicited "<N>"
 * messages skipped). False when silent or gone (ws.lost says which). */
static bool request_on(int fd, const char *cmd, char *reply, size_t cap) {
	if (fd < 0) return false;
	char junk[64];
	while (recv(fd, junk, sizeof junk, MSG_DONTWAIT) > 0) {} /* a reply that came after its request gave up */
	if (send(fd, cmd, strlen(cmd), MSG_NOSIGNAL) < 0) {
		ws.lost = ws.lost || gone_errno(errno);
		return false;
	}
	int64_t end = now_ms() + REPLY_MS;
	for (;;) {
		int64_t left = end - now_ms();
		if (left <= 0) return false;
		struct pollfd p = {.fd = fd, .events = POLLIN};
		int r = poll(&p, 1, (int)left);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) return false;
		ssize_t n = recv(fd, reply, cap - 1, MSG_DONTWAIT);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN) continue;
			ws.lost = ws.lost || gone_errno(errno);
			return false;
		}
		reply[n] = '\0';
		if (reply[0] != '<') return true;
	}
}

static char reply[REPLY_CAP]; /* the worker's */

static bool request(const char *cmd) {
	return request_on(ws.req, cmd, reply, sizeof reply);
}

/* The request, its reply "OK"; failures logged by the command's name only (a psk never). */
static bool request_ok(const char *cmd) {
	if (request(cmd) && strncmp(reply, "OK", 2) == 0) return true;
	printf("wifi: %.*s failed\n", (int)strcspn(cmd, " "), cmd);
	return false;
}

static bool requestf_ok(const char *fmt, int id) {
	char cmd[64];
	snprintf(cmd, sizeof cmd, fmt, id);
	return request_ok(cmd);
}

/* LIST_NETWORKS; false when it went unanswered (the list is unknown, not empty). */
static bool list_networks(wpa_network_t *nets, size_t cap, size_t *n) {
	*n = 0;
	if (!request("LIST_NETWORKS") || strncmp(reply, "network id", 10) != 0) return false;
	*n = wpa_parse_list_networks(reply, nets, cap);
	return true;
}

static void snap_saved(unsigned gen, const wpa_network_t *nets, size_t n) {
	pthread_mutex_lock(&snap.mu);
	if (!stale(gen)) {
		memcpy(snap.saved, nets, n * sizeof nets[0]);
		snap.nsaved = n;
	}
	pthread_mutex_unlock(&snap.mu);
}

static void send_msg(msg_type_t type, unsigned gen, bool ok) {
	msg_t m = {.type = type, .gen = gen, .ok = ok, .fd_ev = -1, .fd_nl = -1, .id = -1};
	if (!msgq_push(rs.msgs, &m)) fprintf(stderr, "wifi: message queue full\n");
}

/* --- bring-up and teardown (the worker) -------------------------------------------- */

/* After SAVE_CONFIG: wpa_supplicant writes the file with the umask's mode. */
static void config_private(void) {
	if (daemons()) chmod(CONF_PATH, 0600);
}

static bool fail(char *err, size_t cap, const char *what) {
	snprintf(err, cap, "%s", what);
	return false;
}

static void step_done(const char *what, int64_t t0) {
	printf("wifi: %s (%lld ms)\n", what, (long long)(now_ms() - t0));
}

/* Up to SOCKET_WAIT_MS for <dir>/wlan0, or until the bring-up goes stale. */
static bool wait_socket(unsigned gen) {
	char path[160];
	snprintf(path, sizeof path, "%s/" IFACE, ctrl_dir());
	int64_t end = now_ms() + SOCKET_WAIT_MS;
	for (;;) {
		struct stat st;
		if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) return true;
		if (now_ms() >= end || stale(gen)) return false;
		pause_ms(POLL_STEP_MS);
	}
}

/* Spec 4.2's Up, each step bounded; false with where in err. */
static bool bring_up(unsigned gen, char *err, size_t cap) {
	int64_t t0 = now_ms();
	if (!on_device && !wfs_test_ctrl_dir) return fail(err, cap, "no Wi-Fi radio in this build");
	ws.touched = true;
	ws.lost = false;
	if (daemons()) {
		/* 1. A crash's daemons, and their socket */
		stop_daemons("wpa_supplicant", SIGTERM, KILL_GRACE_MS);
		stop_daemons("udhcpc", SIGTERM, KILL_GRACE_MS);
		unlink(CTRL_DIR "/" IFACE);
		if (stale(gen)) return fail(err, cap, "cancelled");
		/* 2. The radio; an AIC has no wlan0 until its driver is loaded */
		if (radio_aic() && !radio_run(RADIO_WIFI_LOAD)) return fail(err, cap, "the Wi-Fi radio didn't start");
		if (stale(gen)) return fail(err, cap, "cancelled");
		const char *unblock[] = {RFKILL, "unblock", "wifi", NULL};
		if (run(unblock, CHILD_MS) != 0) printf("wifi: rfkill unblock failed, going on\n");
		if (stale(gen)) return fail(err, cap, "cancelled");
		const char *up[] = {IFCONFIG, IFACE, "up", NULL};
		if (run(up, IFUP_MS) != 0) return fail(err, cap, "wlan0 didn't come up");
		step_done("wlan0 up", t0);
		if (stale(gen)) return fail(err, cap, "cancelled");
		/* 3. wpa_supplicant */
		if (!write_config()) return fail(err, cap, "the network list couldn't be written");
		const char *wpa[] = {WPA_SUPPLICANT, "-Dnl80211", "-i", IFACE, "-c", CONF_PATH, "-B", NULL};
		if (run(wpa, CHILD_MS) != 0) return fail(err, cap, "wpa_supplicant didn't start");
		if (stale(gen)) return fail(err, cap, "cancelled");
	}
	if (!wait_socket(gen)) return fail(err, cap, stale(gen) ? "cancelled" : "wpa_supplicant didn't start");
	step_done("wpa_supplicant up", t0);
	/* 4. The control connections: requests, and events (attached) */
	unlink_stale_clients();
	ws.req = open_ctrl(ws.req_path, sizeof ws.req_path);
	ws.ev = open_ctrl(ws.ev_path, sizeof ws.ev_path);
	if (ws.req < 0 || ws.ev < 0) return fail(err, cap, "wpa_supplicant's control socket didn't open");
	char ok[16];
	if (!request("PING") || strncmp(reply, "PONG", 4) != 0) return fail(err, cap, "wpa_supplicant didn't answer");
	if (stale(gen)) return fail(err, cap, "cancelled");
	if (!request_on(ws.ev, "ATTACH", ok, sizeof ok) || strncmp(ok, "OK", 2) != 0) {
		return fail(err, cap, "wpa_supplicant didn't answer");
	}
	fcntl(ws.ev, F_SETFL, fcntl(ws.ev, F_GETFL) | O_NONBLOCK);
	step_done("control socket", t0);
	if (stale(gen)) return fail(err, cap, "cancelled");
	if (daemons()) {
		/* 5. udhcpc, in the background: it renews leases, writes resolv.conf and the route */
		const char *dhcp[] = {UDHCPC, "-b", "-i", IFACE, "-x", "hostname:HiBy-R1", "-s", DHCP_SCRIPT, NULL};
		int64_t end = now_ms() + UDHCPC_MS;
		/* (udhcpc -b stays in the foreground until its first lease or its first tries fail: child_run would wait) */
		bool started = child_detach(dhcp);
		while (started && !each_daemon("udhcpc", 0) && now_ms() < end) pause_ms(POLL_STEP_MS);
		if (!started || !each_daemon("udhcpc", 0)) return fail(err, cap, "udhcpc didn't start");
		step_done("udhcpc started", t0);
		if (stale(gen)) return fail(err, cap, "cancelled");
		/* 6. wlan0's IPv4 addresses */
		ws.nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE);
		struct sockaddr_nl sa = {.nl_family = AF_NETLINK, .nl_groups = RTMGRP_IPV4_IFADDR};
		if (ws.nl < 0 || bind(ws.nl, (struct sockaddr *)&sa, sizeof sa) < 0) {
			return fail(err, cap, "the address watch didn't start");
		}
	}
	return !stale(gen) || fail(err, cap, "cancelled");
}

/* Spec 4.2's Down, each step whatever the last did. The app thread has
 * closed the sockets it was handed. */
static void teardown(void) {
	if (ws.ev >= 0) close(ws.ev); /* never handed over */
	if (ws.nl >= 0) close(ws.nl);
	ws.ev = ws.nl = -1;
	if (!ws.touched) {
		ws.up = false;
		return;
	}
	int64_t t0 = now_ms();
	if (ws.save_pending && ws.req >= 0 && !ws.lost) { /* a forget held for a join: saved without the join's state */
		if (ws.join_added >= 0) requestf_ok("REMOVE_NETWORK %d", ws.join_added);
		request_ok("ENABLE_NETWORK all");
		if (request_ok("SAVE_CONFIG")) config_private();
	}
	ws.save_pending = false;
	ws.join_active = 0;
	ws.join_added = -1;
	if (ws.req >= 0 && !ws.lost) request("TERMINATE");
	close_ctrl(&ws.req, ws.req_path);
	if (ws.ev_path[0]) unlink(ws.ev_path);
	ws.ev_path[0] = '\0';
	if (daemons()) {
		stop_daemons("wpa_supplicant", 0, TERMINATE_MS);
		stop_daemons("udhcpc", SIGTERM, KILL_GRACE_MS);
		if (radio_aic()) {
			radio_run(RADIO_WIFI_OFF); /* wlan0 goes with its driver */
		} else {
			const char *noaddr[] = {IFCONFIG, IFACE, "0.0.0.0", NULL};
			const char *down[] = {IFCONFIG, IFACE, "down", NULL};
			const char *block[] = {RFKILL, "block", "wifi", NULL};
			run(noaddr, CHILD_MS);
			run(down, CHILD_MS);
			run(block, CHILD_MS);
		}
	}
	ws.touched = ws.up = ws.lost = false;
	step_done("down", t0);
}

/* The daemon went while up: the app thread hears, and all of it comes down. */
static void lost(void) {
	printf("wifi: wpa_supplicant stopped\n");
	send_msg(M_LOST, ws.up_gen, false);
	teardown();
}

/* --- the jobs (the worker) --------------------------------------------------------- */

static void job_up(const job_t *j) {
	if (stale(j->gen)) return; /* an off came after it */
	msg_t m = {.type = M_UP, .gen = j->gen, .fd_ev = -1, .fd_nl = -1, .id = -1};
	if (ws.up) teardown(); /* cannot happen: the app thread asks once */
	if (bring_up(j->gen, m.error, sizeof m.error)) {
		m.ok = true;
		m.fd_ev = ws.ev;
		m.fd_nl = ws.nl;
		if (msgq_push(rs.msgs, &m)) {
			ws.ev = ws.nl = -1; /* the app thread's now */
			ws.up = true;
			ws.up_gen = j->gen;
			printf("wifi: on\n");
			return;
		}
		snprintf(m.error, sizeof m.error, "busy");
		m.ok = false;
		m.fd_ev = m.fd_nl = -1;
	}
	printf("wifi: bring-up failed: %s\n", m.error);
	teardown();
	if (!stale(j->gen) && !msgq_push(rs.msgs, &m)) fprintf(stderr, "wifi: message queue full\n");
}

static void job_down(const job_t *j) {
	teardown();
	if (!j->quiet) {
		printf("wifi: off\n");
		wfs_post_simple(WIFI_EV_POWERED, false, NULL);
	}
	if (!j->seq) return;
	pthread_mutex_lock(&rs.mu);
	rs.down_done = j->seq;
	pthread_cond_broadcast(&rs.cv);
	pthread_mutex_unlock(&rs.mu);
}

/* A crash left daemons on wlan0, or an AIC's driver loaded: all of it down, quietly; a power-on after starts clean. */
static void job_leftover(void) {
	if (!daemons()) return;
	bool driver = radio_aic() && if_nametoindex(IFACE) != 0;
	if (!driver && !each_daemon("wpa_supplicant", 0) && !each_daemon("udhcpc", 0)) return;
	printf("wifi: a crash's %s found, taken down\n", driver ? "driver" : "daemons");
	ws.touched = true;
	teardown();
}

static void job_results(const job_t *j) {
	if (stale(j->gen) || !ws.up || !request("SCAN_RESULTS")) return;
	static wpa_bss_t rows[SCAN_ROWS];
	size_t n = wpa_parse_scan_results(reply, rows, SCAN_ROWS);
	pthread_mutex_lock(&snap.mu);
	if (!stale(j->gen)) {
		memcpy(snap.rows, rows, n * sizeof rows[0]);
		snap.nrows = n;
	}
	pthread_mutex_unlock(&snap.mu);
	send_msg(M_SCAN, j->gen, true);
}

/* STATUS, SIGNAL_POLL's RSSI, LIST_NETWORKS. */
static void job_status(const job_t *j) {
	if (stale(j->gen) || !ws.up) return;
	wpa_status_t st;
	if (!request("STATUS") || !wpa_parse_status(reply, &st)) return;
	int rssi = 0;
	if (strcmp(st.state, "COMPLETED") == 0 && request("SIGNAL_POLL")) {
		const char *r = strstr(reply, "RSSI=");
		if (r && (r == reply || r[-1] == '\n')) rssi = atoi(r + 5);
	}
	wpa_network_t nets[SAVED_MAX];
	size_t n;
	bool listed = list_networks(nets, SAVED_MAX, &n);
	pthread_mutex_lock(&snap.mu);
	if (!stale(j->gen)) {
		snap.st = st;
		snap.rssi = rssi;
		if (listed) {
			memcpy(snap.saved, nets, n * sizeof nets[0]);
			snap.nsaved = n;
		}
	}
	pthread_mutex_unlock(&snap.mu);
	msg_t m = {.type = M_STATUS, .gen = j->gen, .seq = j->seq, .ok = true, .fd_ev = -1, .fd_nl = -1, .id = -1};
	if (!msgq_push(rs.msgs, &m)) fprintf(stderr, "wifi: message queue full\n");
}

/* Spec 4.5: a saved network (pass NULL) is selected; else one is added
 * (ssid, psk or key_mgmt NONE) and selected, which disables the others. */
static bool join_start(const job_t *j, int *id, bool *added) {
	char cmd[160];
	*id = -1;
	*added = false;
	if (!j->has_pass) {
		wpa_network_t nets[SAVED_MAX];
		size_t n;
		if (!list_networks(nets, SAVED_MAX, &n)) return false;
		for (size_t i = 0; i < n && *id < 0; i++)
			if (strcmp(nets[i].ssid, j->ssid) == 0) *id = nets[i].id;
		if (*id >= 0) return requestf_ok("SELECT_NETWORK %d", *id);
	}
	if (!request("ADD_NETWORK") || !isdigit((unsigned char)reply[0])) {
		printf("wifi: ADD_NETWORK failed\n");
		return false;
	}
	int nid = atoi(reply);
	bool ok = wpa_req_set_ssid(cmd, sizeof cmd, nid, j->ssid) > 0 && request_ok(cmd);
	if (ok && j->has_pass) ok = wpa_req_set_psk(cmd, sizeof cmd, nid, j->pass) > 0 && request_ok(cmd);
	else if (ok) ok = requestf_ok("SET_NETWORK %d key_mgmt NONE", nid);
	wipe(cmd, sizeof cmd);
	if (ok) ok = requestf_ok("SELECT_NETWORK %d", nid);
	if (!ok) {
		requestf_ok("REMOVE_NETWORK %d", nid);
		request_ok("ENABLE_NETWORK all");
		return false;
	}
	*id = nid;
	*added = true;
	return true;
}

static bool superseded(unsigned seq) {
	return seq != atomic_load(&rs.join_live);
}

/* The forget held for the join that just ended. */
static void save_held(void) {
	if (!ws.save_pending) return;
	ws.save_pending = false;
	if (request_ok("SAVE_CONFIG")) config_private();
}

/* The worker's join undone: its new block removed, the others enabled. */
static void undo_join(void) {
	if (ws.join_added >= 0) requestf_ok("REMOVE_NETWORK %d", ws.join_added);
	request_ok("ENABLE_NETWORK all");
	ws.join_active = 0;
	ws.join_added = -1;
	save_held();
}

/* A join the app no longer wants (replaced or cancelled) is skipped, or
 * undone at once if that happened while it started: no undo of it can then
 * land after the next join's SELECT_NETWORK. */
static void job_join(const job_t *j) {
	if (superseded(j->seq)) {
		printf("wifi: a replaced join skipped\n");
		return;
	}
	msg_t m = {.type = M_JOIN, .gen = j->gen, .seq = j->seq, .fd_ev = -1, .fd_nl = -1, .id = -1};
	if (!stale(j->gen) && ws.up) m.ok = join_start(j, &m.id, &m.added);
	if (!m.ok) {
		if (msgq_push(rs.msgs, &m)) return;
		fprintf(stderr, "wifi: message queue full\n");
		return;
	}
	ws.join_active = j->seq;
	ws.join_added = m.added ? m.id : -1;
	if (superseded(j->seq)) {
		printf("wifi: a replaced join undone\n");
		undo_join();
		m.ok = false; /* stale for the app: nothing more to undo */
	}
	if (msgq_push(rs.msgs, &m)) return;
	fprintf(stderr, "wifi: message queue full\n");
	if (m.ok) undo_join();
}

/* The joined network kept: above every saved network's priority, older
 * entries of the same SSID gone (the new password wins), SAVE_CONFIG. */
static void save_network(int id, const char *ssid) {
	wpa_network_t nets[SAVED_MAX];
	size_t n;
	list_networks(nets, SAVED_MAX, &n);
	int top = 0;
	for (size_t i = 0; i < n; i++) {
		if (nets[i].id == id) continue;
		if (strcmp(nets[i].ssid, ssid) == 0) {
			requestf_ok("REMOVE_NETWORK %d", nets[i].id);
			continue;
		}
		char cmd[48];
		snprintf(cmd, sizeof cmd, "GET_NETWORK %d priority", nets[i].id);
		if (request(cmd) && isdigit((unsigned char)reply[0]) && atoi(reply) > top) top = atoi(reply);
	}
	char cmd[64];
	snprintf(cmd, sizeof cmd, "SET_NETWORK %d priority %d", id, top + 1);
	request_ok(cmd);
	request_ok("SAVE_CONFIG");
}

static void refresh_saved(unsigned gen) {
	wpa_network_t nets[SAVED_MAX];
	size_t n;
	if (!list_networks(nets, SAVED_MAX, &n)) return;
	snap_saved(gen, nets, n);
	send_msg(M_SAVED, gen, true);
}

/* wpajoin's actions. Run while the socket is open even when stale: a join's
 * save is the person's. */
static void job_acts(const job_t *j) {
	if (ws.req < 0) return;
	if (j->acts & WJ_ACT_REMOVE) requestf_ok("REMOVE_NETWORK %d", j->id);
	if (j->seq && j->seq == ws.join_active) {
		if (j->acts & WJ_ACT_ENABLE_ALL) request_ok("ENABLE_NETWORK all");
		if (j->acts & WJ_ACT_SAVE) {
			save_network(j->id, j->ssid);
			config_private();
			ws.save_pending = false; /* that SAVE_CONFIG had it */
		}
		ws.join_active = 0;
		ws.join_added = -1;
		save_held();
	} else if (j->acts & (WJ_ACT_ENABLE_ALL | WJ_ACT_SAVE)) {
		/* an older join's end, after a newer one selected its network: that one's end enables the rest */
		printf("wifi: an older join's end: its block removed only\n");
	}
	refresh_saved(j->gen);
}

/* Every entry with the SSID; wpa_supplicant moves on by itself. */
static void job_forget(const job_t *j) {
	if (ws.req < 0) return;
	wpa_network_t nets[SAVED_MAX];
	size_t n;
	list_networks(nets, SAVED_MAX, &n);
	bool any = false;
	for (size_t i = 0; i < n; i++) {
		if (strcmp(nets[i].ssid, j->ssid) == 0) any = requestf_ok("REMOVE_NETWORK %d", nets[i].id) || any;
	}
	if (any && ws.join_active) { /* SAVE_CONFIG now would keep the join's block and the others disabled */
		ws.save_pending = true;
		printf("wifi: forget saved once the join ends\n");
	} else if (any && request_ok("SAVE_CONFIG")) {
		config_private();
	}
	refresh_saved(j->gen);
}

static void job_clock(const job_t *j) {
	bool ok = false;
	const char *why = "no ntpdate in this build";
	if (stale(j->gen)) {
		why = "Wi-Fi went off"; /* never holds up the down behind it */
	} else if (daemons()) {
		const char *argv[] = {NTPDATE, "-u", "pool.ntp.org", "time.google.com", NULL};
		int64_t t0 = now_ms();
		ok = run(argv, CLOCK_MS) == 0;
		why = "ntpdate failed";
		if (ok && !rtc_write(time(NULL))) printf("wifi: the RTC wasn't written\n");
		printf("wifi: clock %s (%lld ms)\n", ok ? "set from the network" : "not set", (long long)(now_ms() - t0));
	}
	wfs_post_simple(WIFI_EV_CLOCK, ok, ok ? NULL : why);
}

/* udhcpc on each association: renew now (SIGUSR1: in its first tries it
 * asks at once instead of waiting 20 s); release first (SIGUSR2: the
 * script's deconfig drops the address) when the address came from another
 * network. A udhcpc still starting is left alone: it asks by itself. */
static void job_dhcp(const job_t *j, bool renew) {
	if (stale(j->gen) || !ws.up || !daemons()) return;
	if (each_daemon_if("udhcpc", renew ? SIGUSR1 : SIGUSR2, true)) printf("wifi: dhcp %s\n", renew ? "renew" : "release");
}

static void *worker(void *ud) {
	(void)ud;
	job_t j;
	for (;;) {
		if (!msgq_pop_wait(rs.jobs, &j, ws.up ? WATCH_MS : -1)) {
			if (ws.up && !stale(ws.up_gen) && (!request("PING") || strncmp(reply, "PONG", 4) != 0) && ws.lost) lost();
			continue;
		}
		switch (j.type) {
		case J_QUIT: wipe(&j, sizeof j); return NULL;
		case J_LEFTOVER: job_leftover(); break;
		case J_UP: job_up(&j); break;
		case J_DOWN: job_down(&j); break;
		case J_SCAN:
			if (!stale(j.gen) && ws.up && !request_ok("SCAN") && strncmp(reply, "FAIL-BUSY", 9) == 0) {
				printf("wifi: a scan is running already\n");
			}
			break;
		case J_RESULTS: job_results(&j); break;
		case J_STATUS: job_status(&j); break;
		case J_JOIN: job_join(&j); break;
		case J_ACTS: job_acts(&j); break;
		case J_FORGET: job_forget(&j); break;
		case J_CLOCK: job_clock(&j); break;
		case J_RENEW: job_dhcp(&j, true); break;
		case J_RELEASE: job_dhcp(&j, false); break;
		}
		wipe(&j, sizeof j);
		if (ws.up && ws.lost) lost();
	}
}

/* --- the app thread: jobs, the connection state, the join ------------------------- */

static bool push(job_type_t type, unsigned seq) {
	job_t j = {.type = type, .gen = atomic_load(&rs.gen), .seq = seq, .id = -1};
	if (msgq_push(rs.jobs, &j)) return true;
	fprintf(stderr, "wifi: job queue full\n");
	return false;
}

/* STATUS, SIGNAL_POLL and LIST_NETWORKS, tagged with the link events seen so far. */
static void ask_status(void) {
	push(J_STATUS, rs.link_seq);
}

static bool joining(void) {
	return rs.join_asked || rs.wj.phase == WJ_WAITING;
}

/* Saved networks, but the join's new one until it is saved. */
static size_t saved_ssids(char (*out)[WPA_SSID_MAX + 1], size_t cap) {
	size_t n = 0;
	pthread_mutex_lock(&snap.mu);
	for (size_t i = 0; i < snap.nsaved && n < cap; i++) {
		if (rs.wj.phase == WJ_WAITING && rs.wj.added && snap.saved[i].id == rs.wj.id) continue;
		memcpy(out[n++], snap.saved[i].ssid, sizeof out[0]);
	}
	pthread_mutex_unlock(&snap.mu);
	return n;
}

static size_t saved_count(void) {
	char ssids[SAVED_MAX][WPA_SSID_MAX + 1];
	return saved_ssids(ssids, SAVED_MAX);
}

/* Drops id (or, id -1, every entry with ssid) from the snapshot before the worker's list says so. */
static void snap_forget(int id, const char *ssid) {
	pthread_mutex_lock(&snap.mu);
	size_t k = 0;
	for (size_t i = 0; i < snap.nsaved; i++) {
		bool drop = id >= 0 ? snap.saved[i].id == id : strcmp(snap.saved[i].ssid, ssid) == 0;
		if (!drop) snap.saved[k++] = snap.saved[i];
	}
	snap.nsaved = k;
	pthread_mutex_unlock(&snap.mu);
}

static void join_end(unsigned acts);
static void update_tick(void);

/* A name server in resolv.conf (the R1's, or the test's; a test with none watches nothing). */
static bool resolv_has_ns(void) {
	const char *path = wfs_test_ctrl_dir ? wfs_test_resolv : RESOLV_CONF;
	if (!path) return true;
	FILE *f = fopen(path, "re");
	if (!f) return false;
	char line[256];
	bool found = false;
	while (!found && fgets(line, sizeof line, f)) found = strncmp(line, "nameserver", 10) == 0;
	fclose(f);
	return found;
}

/* The address is usable: udhcpc's script sets it, then the route, then writes the name server, and a
 * lookup between the two fails. So CONNECTED waits for the name server, or DNS_WAIT_MS without. */
static bool dns_ready(void) {
	if (rs.dns_ok) return true;
	int64_t ms = now_ms() - rs.addr_ms;
	if (resolv_has_ns()) {
		if (rs.dns_waited) printf("wifi: name server %lld ms after the address\n", (long long)ms);
	} else if (ms >= DNS_WAIT_MS) {
		printf("wifi: no name server %d ms after the address: connected without one\n", DNS_WAIT_MS);
	} else {
		if (!rs.dns_waited) printf("wifi: waiting for a name server\n");
		rs.dns_waited = true;
		return false;
	}
	rs.dns_ok = true;
	return true;
}

/* The state from what is known (spec 4.3); STATE when it changed. While a
 * join waits for its network that network shows, connecting. */
static void recompute(void) {
	wifi_conn_t c;
	const char *ssid;
	if (joining() && !rs.join_assoc) {
		c = WIFI_CONN_CONNECTING;
		ssid = rs.join_ssid;
	} else if (rs.assoc) {
		c = rs.have_addr && dns_ready() ? WIFI_CONN_CONNECTED : WIFI_CONN_ADDRESSING;
		ssid = rs.net_ssid;
	} else if (rs.trying) {
		c = WIFI_CONN_CONNECTING;
		ssid = rs.net_ssid;
	} else {
		c = WIFI_CONN_IDLE;
		ssid = "";
		rs.net_ssid[0] = '\0';
	}
	const char *ip = c == WIFI_CONN_CONNECTED ? rs.ip : "";
	if (c != rs.shown.conn || strcmp(ssid, rs.shown.ssid) != 0 || strcmp(ip, rs.shown.ip) != 0) {
		static const char *const names[] = {"idle", "connecting", "addressing", "connected"};
		rs.shown.conn = c;
		snprintf(rs.shown.ssid, sizeof rs.shown.ssid, "%s", ssid);
		snprintf(rs.shown.ip, sizeof rs.shown.ip, "%s", ip);
		char log[WPA_SSID_MAX + 1];
		printf("wifi: %s%s%s%s%s\n", names[c], ssid[0] ? " " : "", loggable(ssid, log), ip[0] ? " " : "", ip);
		wfs_post_simple(WIFI_EV_STATE, true, NULL);
	}
	if (rs.wj.phase == WJ_WAITING && rs.join_assoc && c == WIFI_CONN_CONNECTED) {
		join_end(wj_feed(&rs.wj, WJ_EV_ADDRESSED, -1, false, (uint64_t)now_ms()));
	}
	update_tick();
}

/* Without wlan0's netlink index the address is asked for each tick while addressing. */
static bool polling_addr(void) {
	return daemons() && rs.on && !rs.ifindex && rs.shown.conn == WIFI_CONN_ADDRESSING;
}

/* The address shows, its name server not yet. */
static bool waiting_dns(void) {
	return rs.on && rs.assoc && rs.have_addr && !rs.dns_ok;
}

/* The 1 s tick runs while a join waits or the address is polled, every DNS_POLL_MS while the name
 * server is waited for; set only when that changes (re-arming would push the next tick back). */
static void update_tick(void) {
	int ms = waiting_dns() ? DNS_POLL_MS : rs.wj.phase == WJ_WAITING || polling_addr() ? TICK_MS : 0;
	if (ms == rs.tick_ms || rs.fd_tick < 0) return;
	rs.tick_ms = ms;
	struct itimerspec its = {{0, 0}, {0, 0}};
	its.it_value.tv_sec = its.it_interval.tv_sec = ms / 1000;
	its.it_value.tv_nsec = its.it_interval.tv_nsec = (long)(ms % 1000) * 1000000;
	timerfd_settime(rs.fd_tick, 0, &its, NULL);
}

/* wpajoin's verdict: its actions to the worker, JOIN_DONE to the glue. */
static void join_end(unsigned acts) {
	if (!(acts & (WJ_DONE_OK | WJ_DONE_WRONG_KEY | WJ_DONE_TIMEOUT | WJ_DONE_CANCELLED))) return;
	wifi_join_t result = acts & WJ_DONE_OK			? WIFI_JOIN_OK
						 : acts & WJ_DONE_WRONG_KEY ? WIFI_JOIN_WRONG_KEY
						 : acts & WJ_DONE_TIMEOUT	? WIFI_JOIN_TIMEOUT
													: WIFI_JOIN_CANCELLED;
	job_t j = {.type = J_ACTS, .gen = atomic_load(&rs.gen), .seq = rs.join_seq, .id = rs.wj.id};
	j.acts = acts & (WJ_ACT_ENABLE_ALL | WJ_ACT_REMOVE | WJ_ACT_SAVE);
	atomic_store(&rs.join_live, 0);
	memcpy(j.ssid, rs.join_ssid, sizeof j.ssid);
	if (j.acts && !msgq_push(rs.jobs, &j)) fprintf(stderr, "wifi: job queue full\n");
	if (acts & WJ_ACT_REMOVE) snap_forget(rs.wj.id, NULL); /* never shown saved meanwhile */
	static const char *const names[] = {"ok", "wrong key", "timeout", "cancelled", "failed"};
	char log[WPA_SSID_MAX + 1];
	printf("wifi: join %s: %s\n", loggable(rs.join_ssid, log), names[result]);
	if (result != WIFI_JOIN_OK) {
		rs.trying = false; /* wpa_supplicant goes back to the saved ones by itself */
		rs.join_assoc = false;
		ask_status();
	}
	recompute();
	wfs_post_join(result);
}

/* A join asked for and not yet answered, or waiting: it ends CANCELLED. */
static void cancel_join(void) {
	if (rs.wj.phase == WJ_WAITING) {
		join_end(wj_feed(&rs.wj, WJ_EV_CANCEL, -1, false, (uint64_t)now_ms()));
	} else if (rs.join_asked) {
		rs.join_asked = false; /* the worker skips or undoes it */
		atomic_store(&rs.join_live, 0);
		char log[WPA_SSID_MAX + 1];
		printf("wifi: join %s: cancelled\n", loggable(rs.join_ssid, log));
		recompute();
		wfs_post_join(WIFI_JOIN_CANCELLED);
	}
}

/* wlan0's address: the device's (SIOCGIFADDR), or the test's. */
static bool iface_addr(char ip[16]) {
	ip[0] = '\0';
	if (wfs_test_ctrl_dir) {
		snprintf(ip, 16, "%s", rs.test_ip);
		return rs.test_addr;
	}
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return false;
	struct ifreq ifr;
	memset(&ifr, 0, sizeof ifr);
	snprintf(ifr.ifr_name, sizeof ifr.ifr_name, IFACE);
	ifr.ifr_addr.sa_family = AF_INET;
	bool ok = ioctl(fd, SIOCGIFADDR, &ifr) == 0;
	close(fd);
	struct sockaddr_in sin;
	memcpy(&sin, &ifr.ifr_addr, sizeof sin);
	ok = ok && sin.sin_addr.s_addr != 0 && inet_ntop(AF_INET, &sin.sin_addr, ip, 16);
	if (!ok) ip[0] = '\0';
	return ok;
}

/* Associated with network block id (-1: unknown): the address stays only if
 * it was got on that network; else udhcpc drops it and asks again. Then a
 * fresh renew either way. */
static void associated(int id) {
	if (daemons() && !rs.ifindex && (rs.ifindex = if_nametoindex(IFACE)) != 0) printf("wifi: wlan0's index found\n");
	char ip[16];
	bool addr = iface_addr(ip);
	bool same = addr && id >= 0 && id == rs.lease_id;
	rs.assoc = true;
	rs.trying = false;
	rs.have_addr = same;
	snprintf(rs.ip, sizeof rs.ip, "%s", same ? ip : "");
	if (addr && !same) push(J_RELEASE, 0);
	push(J_RENEW, 0);
	if (id >= 0 && id != rs.cur_id) { /* its SSID at once, from the saved list */
		pthread_mutex_lock(&snap.mu);
		for (size_t i = 0; i < snap.nsaved; i++)
			if (snap.saved[i].id == id) memcpy(rs.net_ssid, snap.saved[i].ssid, sizeof rs.net_ssid);
		pthread_mutex_unlock(&snap.mu);
	}
	rs.cur_id = id;
}

static void addr_changed(const char *ip) {
	bool had = rs.have_addr;
	rs.have_addr = ip && ip[0] && strcmp(ip, "0.0.0.0") != 0;
	if (rs.have_addr && (!had || strcmp(ip, rs.ip) != 0)) { /* a new address: its name server to come */
		rs.dns_ok = rs.dns_waited = false;
		rs.addr_ms = now_ms();
	}
	snprintf(rs.ip, sizeof rs.ip, "%s", rs.have_addr ? ip : "");
	rs.lease_id = rs.have_addr && rs.assoc ? rs.cur_id : -1; /* association: CONNECTED or STATUS only */
	recompute();
}

/* Closes what the app thread holds of a stack going down, and resets the
 * state: the join ends with result, the connection idles. */
static void app_down(wifi_join_t result) {
	pthread_mutex_lock(&snap.mu);
	atomic_fetch_add(&rs.gen, 1); /* what is in flight or queued gives up */
	snap.nrows = snap.nsaved = 0;
	memset(&snap.st, 0, sizeof snap.st);
	snap.rssi = 0;
	pthread_mutex_unlock(&snap.mu);
	int *fds[] = {&rs.fd_ev, &rs.fd_nl};
	for (size_t i = 0; i < 2; i++) {
		if (*fds[i] < 0) continue;
		loop_remove(rs.loop, *fds[i]);
		close(*fds[i]);
		*fds[i] = -1;
	}
	atomic_store(&rs.join_live, 0);
	if (joining()) {
		char log[WPA_SSID_MAX + 1];
		printf("wifi: join %s: %s\n", loggable(rs.join_ssid, log), result == WIFI_JOIN_CANCELLED ? "cancelled" : "failed");
		wfs_post_join(result);
	}
	wj_init(&rs.wj);
	rs.join_asked = rs.join_assoc = false;
	rs.on = rs.starting = false;
	rs.assoc = rs.trying = rs.have_addr = false;
	rs.ip[0] = '\0';
	rs.cur_id = rs.lease_id = -1;
	rs.link_seq++;
	recompute();
}

/* wpa_supplicant went while on (seen here, or by the worker: then it has
 * taken the rest down already). */
static void app_lost(bool seen_here) {
	if (!rs.on) return;
	app_down(WIFI_JOIN_FAILED);
	wfs_post_simple(WIFI_EV_POWER_FAILED, false, "wpa_supplicant stopped");
	if (!seen_here) return;
	job_t j = {.type = J_DOWN, .gen = atomic_load(&rs.gen), .quiet = true};
	if (!msgq_push(rs.jobs, &j)) fprintf(stderr, "wifi: job queue full\n");
}

static const char *const associating[] = {"AUTHENTICATING", "ASSOCIATING", "ASSOCIATED", "4WAY_HANDSHAKE",
										  "GROUP_HANDSHAKE"};

/* STATUS adds what the events have not said; it never takes back what they
 * did, and one asked before the latest link event says nothing. */
static void apply_status(unsigned seq) {
	if (seq != rs.link_seq) return;
	pthread_mutex_lock(&snap.mu);
	wpa_status_t st = snap.st;
	int rssi = snap.rssi;
	pthread_mutex_unlock(&snap.mu);
	if (rs.shown.conn != WIFI_CONN_IDLE && rssi && (!rs.shown.level || wpa_arcs(rssi) != wpa_arcs(rs.shown.level))) {
		wfs_post_simple(WIFI_EV_STATE, true, NULL); /* the arcs changed */
	}
	rs.shown.level = rssi;
	if (strcmp(st.state, "COMPLETED") == 0) {
		if (!rs.assoc) associated(st.id); /* its CONNECTED came before ATTACH, or was missed */
		if (st.ssid[0]) snprintf(rs.net_ssid, sizeof rs.net_ssid, "%s", st.ssid);
		if (rs.wj.phase == WJ_WAITING && st.id >= 0 && st.id == rs.wj.id) rs.join_assoc = true;
	} else if (!rs.assoc) {
		for (size_t i = 0; i < sizeof associating / sizeof associating[0]; i++) {
			if (strcmp(st.state, associating[i]) != 0) continue;
			rs.trying = true;
			if (st.ssid[0]) snprintf(rs.net_ssid, sizeof rs.net_ssid, "%s", st.ssid);
		}
	}
	recompute();
}

static void on_wpa_event(const char *msg) {
	const char *body = msg[0] == '<' && strchr(msg, '>') ? strchr(msg, '>') + 1 : msg;
	wpa_evt_t ev = wpa_parse_event(msg);
	uint64_t now = (uint64_t)now_ms();
	switch (ev.type) {
	case WPA_EVT_CONNECTED:
		rs.link_seq++;
		associated(ev.id);
		if (rs.wj.phase == WJ_WAITING && (ev.id < 0 || ev.id == rs.wj.id)) {
			rs.join_assoc = true;
			snprintf(rs.net_ssid, sizeof rs.net_ssid, "%s", rs.join_ssid);
			wj_feed(&rs.wj, WJ_EV_CONNECTED, ev.id, false, now);
		}
		ask_status();
		recompute();
		break;
	case WPA_EVT_DISCONNECTED:
		rs.link_seq++;
		rs.shown.level = 0;
		rs.assoc = rs.join_assoc = false; /* the address stays: the same network back keeps it */
		rs.trying = saved_count() > 0;
		recompute();
		break;
	case WPA_EVT_WRONG_KEY:
		if (rs.wj.phase == WJ_WAITING) join_end(wj_feed(&rs.wj, WJ_EV_WRONG_KEY, ev.id, false, now));
		break;
	case WPA_EVT_NOT_FOUND:
		if (!rs.assoc) {
			rs.trying = false;
			recompute();
		}
		break;
	case WPA_EVT_SCAN_RESULTS:
		push(J_RESULTS, 0);
		ask_status();
		break;
	case WPA_EVT_TERMINATING: app_lost(true); break;
	default:
		/* Connecting to a saved network: STATUS has its SSID. */
		if (!rs.assoc && (strncmp(body, "Trying to associate", 19) == 0 || strncmp(body, "SME: Trying to authenticate", 27) == 0)) {
			ask_status();
		}
		break;
	}
}

/* The attached socket. A daemon that dies without TERMINATING leaves it
 * silent: the worker's PING finds that. */
static void on_events(int fd, short revents, void *ud) {
	(void)ud;
	if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
		app_lost(true);
		return;
	}
	char buf[4096];
	for (;;) {
		ssize_t n = recv(fd, buf, sizeof buf - 1, MSG_DONTWAIT);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
		if (n < 0) {
			app_lost(true);
			return;
		}
		if (n == 0) continue;
		buf[n] = '\0';
		on_wpa_event(buf);
		if (rs.fd_ev != fd) return; /* it went down meanwhile */
	}
}

static void on_netlink(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint32_t buf[1024]; /* aligned for the headers */
	for (;;) {
		struct sockaddr_nl from;
		socklen_t flen = sizeof from;
		ssize_t n = recvfrom(fd, buf, sizeof buf, MSG_DONTWAIT, (struct sockaddr *)&from, &flen);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0 && errno == ENOBUFS) { /* missed some: ask */
			char ip[16];
			addr_changed(iface_addr(ip) ? ip : NULL);
			continue;
		}
		if (n <= 0) return;
		if (flen < sizeof from || from.nl_pid != 0) continue; /* the kernel's only */
		int len = (int)n;
		for (struct nlmsghdr *h = (struct nlmsghdr *)buf; NLMSG_OK(h, len); h = NLMSG_NEXT(h, len)) {
			if (h->nlmsg_type != RTM_NEWADDR && h->nlmsg_type != RTM_DELADDR) continue;
			if (h->nlmsg_len < NLMSG_LENGTH(sizeof(struct ifaddrmsg))) continue;
			struct ifaddrmsg *ifa = NLMSG_DATA(h);
			if (ifa->ifa_family != AF_INET || ifa->ifa_index != rs.ifindex) continue;
			char ip[16] = "";
			int alen = (int)IFA_PAYLOAD(h);
			for (struct rtattr *a = IFA_RTA(ifa); RTA_OK(a, alen); a = RTA_NEXT(a, alen)) {
				if ((a->rta_type == IFA_LOCAL || (a->rta_type == IFA_ADDRESS && !ip[0])) && RTA_PAYLOAD(a) >= 4) {
					inet_ntop(AF_INET, RTA_DATA(a), ip, sizeof ip);
				}
			}
			bool added = h->nlmsg_type == RTM_NEWADDR;
			printf("wifi: wlan0 %s %s\n", added ? "got" : "lost", ip);
			addr_changed(added ? ip : NULL);
			if (rs.fd_nl != fd) return;
		}
	}
}

static void on_tick(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) != (ssize_t)sizeof n) return;
	if (rs.wj.phase == WJ_WAITING) join_end(wj_feed(&rs.wj, WJ_EV_TICK, -1, false, (uint64_t)now_ms()));
	char ip[16];
	if (polling_addr() && iface_addr(ip)) addr_changed(ip);
	else if (waiting_dns()) recompute();
}

static void got_up(const msg_t *m) {
	rs.starting = false;
	if (!m->ok) {
		wfs_post_simple(WIFI_EV_POWER_FAILED, false, m->error);
		return;
	}
	rs.fd_ev = m->fd_ev;
	rs.fd_nl = m->fd_nl;
	rs.ifindex = daemons() ? if_nametoindex(IFACE) : 0;
	if (daemons() && !rs.ifindex) printf("wifi: no index for wlan0: its address is asked for each second instead\n");
	bool ok = loop_add(rs.loop, rs.fd_ev, POLLIN, on_events, NULL) &&
			  (rs.fd_nl < 0 || loop_add(rs.loop, rs.fd_nl, POLLIN, on_netlink, NULL));
	if (!ok) {
		rs.on = true; /* app_lost takes all of it down */
		app_lost(true);
		return;
	}
	rs.on = true;
	rs.have_addr = false; /* any address now is no lease of this run's: CONNECTED decides */
	rs.ip[0] = '\0';
	wfs_post_simple(WIFI_EV_POWERED, true, NULL);
	ask_status();
	push(J_RESULTS, 0);
}

static void got_join(const msg_t *m) {
	unsigned gen = atomic_load(&rs.gen);
	if (m->gen != gen || m->seq != rs.join_seq || !rs.join_asked) {
		/* replaced, cancelled or down meanwhile: undo what it did (down: the daemon goes) */
		if (m->ok && m->gen == gen) {
			job_t j = {.type = J_ACTS, .gen = gen, .seq = m->seq, .id = m->id,
					   .acts = WJ_ACT_ENABLE_ALL | (m->added ? WJ_ACT_REMOVE : 0)};
			if (!msgq_push(rs.jobs, &j)) fprintf(stderr, "wifi: job queue full\n");
		}
		return;
	}
	rs.join_asked = false;
	if (!m->ok) {
		atomic_store(&rs.join_live, 0);
		char log[WPA_SSID_MAX + 1];
		printf("wifi: join %s: failed\n", loggable(rs.join_ssid, log));
		recompute();
		wfs_post_join(WIFI_JOIN_FAILED);
		ask_status();
		return;
	}
	wj_feed(&rs.wj, WJ_EV_START, m->id, m->added, (uint64_t)now_ms());
	rs.join_assoc = false;
	/* Selecting the network already up gives no new CONNECTED. */
	if (!m->added && rs.assoc && strcmp(rs.net_ssid, rs.join_ssid) == 0) rs.join_assoc = true;
	recompute(); /* and the tick */
}

static void on_msgs(int fd, short revents, void *ud) {
	(void)fd;
	(void)revents;
	(void)ud;
	msg_t m;
	while (msgq_pop(rs.msgs, &m)) {
		bool current = m.gen == atomic_load(&rs.gen);
		switch (m.type) {
		case M_UP:
			if (current) {
				got_up(&m);
			} else { /* an off came after it: the worker's teardown follows */
				if (m.fd_ev >= 0) close(m.fd_ev);
				if (m.fd_nl >= 0) close(m.fd_nl);
			}
			break;
		case M_LOST:
			if (current) app_lost(false);
			break;
		case M_SCAN:
			if (current && rs.on) wfs_post_simple(WIFI_EV_SCAN, true, NULL);
			break;
		case M_STATUS:
			if (current && rs.on) apply_status(m.seq);
			break;
		case M_SAVED:
			if (!current || !rs.on) break;
			if (!rs.assoc && !joining() && rs.trying && saved_count() == 0) rs.trying = false;
			recompute();
			wfs_post_simple(WIFI_EV_SCAN, true, NULL);
			break;
		case M_JOIN: got_join(&m); break;
		}
	}
}

/* --- the real stack's calls (app thread) ------------------------------------------- */

static bool real_start(loop_t *loop) {
	if (rs.running) return true;
	rs.loop = loop;
	rs.fd_ev = rs.fd_nl = -1;
	rs.cur_id = rs.lease_id = -1;
	wj_init(&rs.wj);
	memset(&rs.shown, 0, sizeof rs.shown);
	pthread_mutex_init(&rs.mu, NULL);
	pthread_condattr_t ca;
	pthread_condattr_init(&ca);
	pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
	pthread_cond_init(&rs.cv, &ca);
	pthread_condattr_destroy(&ca);
	rs.jobs = msgq_create(sizeof(job_t), JOB_CAPACITY);
	rs.msgs = msgq_create(sizeof(msg_t), MSG_CAPACITY);
	rs.fd_tick = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (!rs.jobs || !rs.msgs || rs.fd_tick < 0) goto fail;
	if (!loop_add(loop, msgq_fd(rs.msgs), POLLIN, on_msgs, NULL)) goto fail;
	if (!loop_add(loop, rs.fd_tick, POLLIN, on_tick, NULL)) {
		loop_remove(loop, msgq_fd(rs.msgs));
		goto fail;
	}
	if (pthread_create(&rs.thread, NULL, worker, NULL) != 0) {
		loop_remove(loop, msgq_fd(rs.msgs));
		loop_remove(loop, rs.fd_tick);
		goto fail;
	}
	rs.running = true;
	push(J_LEFTOVER, 0);
	return true;
fail:
	if (rs.jobs) msgq_destroy(rs.jobs);
	if (rs.msgs) msgq_destroy(rs.msgs);
	if (rs.fd_tick >= 0) close(rs.fd_tick);
	rs.jobs = rs.msgs = NULL;
	rs.fd_tick = -1;
	pthread_cond_destroy(&rs.cv);
	pthread_mutex_destroy(&rs.mu);
	return false;
}

static void real_power(bool on) {
	if (on) {
		if (rs.on) {
			wfs_post_simple(WIFI_EV_POWERED, true, NULL);
		} else if (!rs.starting) {
			rs.starting = push(J_UP, 0);
			if (!rs.starting) wfs_post_simple(WIFI_EV_POWER_FAILED, false, "busy");
		}
		return;
	}
	app_down(WIFI_JOIN_CANCELLED);
	kill_ntpdate();
	if (!push(J_DOWN, 0)) wfs_post_simple(WIFI_EV_POWERED, false, NULL);
}

static bool real_down_now(int limit_ms) {
	bool was = rs.on || rs.starting;
	app_down(WIFI_JOIN_CANCELLED);
	kill_ntpdate(); /* a queued clock job is skipped (stale); a running one ends now */
	pthread_mutex_lock(&rs.mu);
	unsigned seq = ++rs.down_seq;
	pthread_mutex_unlock(&rs.mu);
	job_t j = {.type = J_DOWN, .gen = atomic_load(&rs.gen), .seq = seq, .quiet = !was};
	if (!msgq_push(rs.jobs, &j)) return false;
	struct timespec end;
	clock_gettime(CLOCK_MONOTONIC, &end);
	end.tv_sec += limit_ms / 1000;
	end.tv_nsec += (long)(limit_ms % 1000) * 1000000;
	if (end.tv_nsec >= 1000000000) {
		end.tv_sec++;
		end.tv_nsec -= 1000000000;
	}
	pthread_mutex_lock(&rs.mu);
	while ((int)(rs.down_done - seq) < 0) {
		if (pthread_cond_timedwait(&rs.cv, &rs.mu, &end) == ETIMEDOUT) break;
	}
	bool done = (int)(rs.down_done - seq) >= 0;
	pthread_mutex_unlock(&rs.mu);
	if (!done) printf("wifi: not down within %d ms\n", limit_ms);
	return done;
}

static void real_scan(void) {
	if (!rs.on || !push(J_SCAN, 0)) wfs_post_simple(WIFI_EV_SCAN, true, NULL);
}

static size_t real_networks(wifi_net_t *out, size_t cap) {
	if (!rs.on) return 0;
	static char saved[SAVED_MAX][WPA_SSID_MAX + 1];
	static wpa_bss_t rows[SCAN_ROWS];
	size_t ns = saved_ssids(saved, SAVED_MAX);
	pthread_mutex_lock(&snap.mu);
	size_t n = snap.nrows;
	memcpy(rows, snap.rows, n * sizeof rows[0]);
	pthread_mutex_unlock(&snap.mu);
	return wfs_list(rows, n, rs.shown.conn != WIFI_CONN_IDLE ? rs.shown.ssid : NULL, saved, ns, out, cap);
}

static void real_status(wifi_status_t *out) {
	*out = rs.shown;
	if (out->conn == WIFI_CONN_IDLE) out->level = 0;
	if (out->conn != WIFI_CONN_IDLE && !out->level) { /* not associated yet: the scan's */
		pthread_mutex_lock(&snap.mu);
		for (size_t i = 0; i < snap.nrows; i++)
			if (strcmp(snap.rows[i].ssid, out->ssid) == 0 && (!out->level || snap.rows[i].level > out->level)) {
				out->level = snap.rows[i].level;
			}
		pthread_mutex_unlock(&snap.mu);
	}
}

static void real_join(const char *ssid, const char *pass) {
	cancel_join();
	char log[WPA_SSID_MAX + 1];
	printf("wifi: join %s%s\n", loggable(ssid, log), pass ? " with a password" : "");
	if (!rs.on || (pass && !wpa_psk_valid(pass))) {
		printf("wifi: join %s: failed\n", log);
		wfs_post_join(WIFI_JOIN_FAILED);
		return;
	}
	job_t j = {.type = J_JOIN, .gen = atomic_load(&rs.gen), .seq = ++rs.join_seq, .id = -1, .has_pass = pass != NULL};
	atomic_store(&rs.join_live, j.seq);
	snprintf(j.ssid, sizeof j.ssid, "%s", ssid);
	if (pass) snprintf(j.pass, sizeof j.pass, "%s", pass);
	bool ok = msgq_push(rs.jobs, &j);
	wipe(&j, sizeof j);
	if (!ok) {
		atomic_store(&rs.join_live, 0);
		wfs_post_join(WIFI_JOIN_FAILED);
		return;
	}
	rs.join_asked = true;
	rs.join_assoc = false;
	snprintf(rs.join_ssid, sizeof rs.join_ssid, "%s", ssid);
	recompute();
}

static void real_join_cancel(void) {
	if (!joining()) return;
	cancel_join();
	ask_status();
}

static void real_forget(const char *ssid) {
	if (!rs.on) return;
	job_t j = {.type = J_FORGET, .gen = atomic_load(&rs.gen), .id = -1};
	snprintf(j.ssid, sizeof j.ssid, "%s", ssid);
	if (!msgq_push(rs.jobs, &j)) return;
	char log[WPA_SSID_MAX + 1];
	printf("wifi: forget %s\n", loggable(ssid, log));
	snap_forget(-1, ssid); /* its DISCONNECTED may come before the worker's list */
	wfs_post_simple(WIFI_EV_SCAN, true, NULL);
}

static void real_set_clock(void) {
	if (!push(J_CLOCK, 0)) wfs_post_simple(WIFI_EV_CLOCK, false, "busy");
}

static void real_stop(void) {
	if (!rs.running) return;
	app_down(WIFI_JOIN_CANCELLED);
	kill_ntpdate();
	/* What is queued gives way, but a join's save and a forget: they are the person's. */
	job_t keep[JOB_CAPACITY], j;
	size_t n = 0;
	while (msgq_pop(rs.jobs, &j)) {
		if ((j.type == J_ACTS || j.type == J_FORGET) && n < JOB_CAPACITY) keep[n++] = j;
		wipe(&j, sizeof j);
	}
	for (size_t i = 0; i < n; i++) msgq_push(rs.jobs, &keep[i]);
	wipe(keep, sizeof keep);
	job_t down = {.type = J_DOWN, .gen = atomic_load(&rs.gen), .quiet = true};
	job_t quit = {.type = J_QUIT};
	msgq_push(rs.jobs, &down);
	msgq_push(rs.jobs, &quit);
	pthread_join(rs.thread, NULL);
	on_msgs(-1, 0, NULL); /* close what a late M_UP handed over */
	loop_remove(rs.loop, msgq_fd(rs.msgs));
	loop_remove(rs.loop, rs.fd_tick);
	close(rs.fd_tick);
	msgq_destroy(rs.jobs);
	msgq_destroy(rs.msgs);
	pthread_cond_destroy(&rs.cv);
	pthread_mutex_destroy(&rs.mu);
	rs = (struct rstate){.fd_ev = -1, .fd_nl = -1, .fd_tick = -1};
	ws.sock_n = 0;
}

void wfs_test_addr(const char *ip) {
	rs.test_addr = ip != NULL;
	snprintf(rs.test_ip, sizeof rs.test_ip, "%s", ip ? ip : "");
	if (rs.on) addr_changed(ip);
}

const wfs_ops_t wfs_real = {
	.start = real_start,
	.power = real_power,
	.down_now = real_down_now,
	.scan = real_scan,
	.networks = real_networks,
	.status = real_status,
	.join = real_join,
	.join_cancel = real_join_cancel,
	.forget = real_forget,
	.set_clock = real_set_clock,
	.stop = real_stop,
	.script = NULL,
};
