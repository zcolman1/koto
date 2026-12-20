/* wifistack's fake (R1_WIFI_FAKE=1, host builds): no radio, no daemons. A
 * scripted world of networks; power-on succeeds after 100 ms unless told to
 * fail, and the connection moves through the real stack's states on timers. */
#include "src/device/wifistack_impl.h"

#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define FAKE_NETS 16
#define POWER_MS 100
#define AUTOJOIN_MS 200 /* after power-on, or after a join that failed */
#define STEP_MS 50		/* connecting -> addressing -> connected */
#define REJOIN_MS 300	/* after a drop */
#define FAKE_IP "192.168.0.5"

typedef struct {
	char ssid[WPA_SSID_MAX + 1];
	int level;
	wpa_security_t sec;
	bool saved;
	char pass[64]; /* the right password; "" any */
	bool stale;	   /* saved, but with a password that is no longer the right one ("password" after "saved") */
} fake_net_t;

/* Where the connection is going: waiting to autojoin, then each step. */
typedef enum { PH_NONE, PH_AUTOJOIN, PH_CONNECTING, PH_ADDRESSING } phase_t;

typedef struct {
	loop_t *loop;
	int power_timer, step_timer, clock_timer;
	bool powering, powered, fail_power, fail_clock, clock_ok;
	int slow_ms, clock_ms;
	fake_net_t nets[FAKE_NETS];
	size_t n;
	wifi_conn_t conn;
	char ssid[WPA_SSID_MAX + 1];
	phase_t phase;
	bool user; /* the steps are a wifistack_join's: JOIN_DONE at their end */
	bool has_pass;
	char pass[64];
} fake_t;

static fake_t f = {.power_timer = -1, .step_timer = -1, .clock_timer = -1};

static fake_net_t *find(const char *ssid) {
	for (size_t i = 0; i < f.n; i++)
		if (strcmp(f.nets[i].ssid, ssid) == 0) return &f.nets[i];
	return NULL;
}

static fake_net_t *strongest_saved(void) {
	fake_net_t *best = NULL;
	for (size_t i = 0; i < f.n; i++) /* a stale one fails: wpa_supplicant disables it for a while */
		if (f.nets[i].saved && !f.nets[i].stale && (!best || f.nets[i].level > best->level)) best = &f.nets[i];
	return best;
}

static void arm(int fd, int ms) { /* 0: disarm */
	struct itimerspec its = {.it_value = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000}};
	timerfd_settime(fd, 0, &its, NULL);
}

static void set_conn(wifi_conn_t conn, const char *name) {
	char ssid[WPA_SSID_MAX + 1];
	snprintf(ssid, sizeof ssid, "%s", name); /* name may be f.ssid */
	if (conn == f.conn && strcmp(ssid, f.ssid) == 0) return;
	f.conn = conn;
	memcpy(f.ssid, ssid, sizeof f.ssid);
	static const char *const names[] = {"idle", "connecting", "addressing", "connected"};
	printf("wifi: fake: %s%s%s\n", names[conn], ssid[0] ? " " : "", ssid);
	wfs_post_simple(WIFI_EV_STATE, true, NULL);
}

static void go(phase_t phase, int ms) {
	f.phase = phase;
	arm(f.step_timer, phase == PH_NONE ? 0 : ms);
}

/* The join's end, if one is waiting. */
static void end_join(wifi_join_t result) {
	if (!f.user) return;
	f.user = false;
	memset(f.pass, 0, sizeof f.pass);
	static const char *const names[] = {"ok", "wrong key", "timeout", "cancelled", "failed"};
	printf("wifi: fake: join %s\n", names[result]);
	wfs_post_join(result);
}

/* As wpa_supplicant does by itself: the strongest saved network in range, after ms. */
static void autojoin(int ms) {
	if (f.powered && f.phase == PH_NONE && f.conn == WIFI_CONN_IDLE && strongest_saved()) go(PH_AUTOJOIN, ms);
}

/* A join that did not end connected: idle, then the saved ones again. */
static void join_failed(wifi_join_t result) {
	go(PH_NONE, 0);
	set_conn(WIFI_CONN_IDLE, "");
	end_join(result);
	autojoin(AUTOJOIN_MS);
}

static void on_step(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) != (ssize_t)sizeof n || !f.powered) return;
	fake_net_t *net;
	switch (f.phase) {
	case PH_AUTOJOIN:
		go(PH_NONE, 0);
		if (!(net = strongest_saved())) return;
		set_conn(WIFI_CONN_CONNECTING, net->ssid);
		go(PH_CONNECTING, STEP_MS);
		break;
	case PH_CONNECTING:
		if (!(net = find(f.ssid))) {
			if (f.user) join_failed(WIFI_JOIN_TIMEOUT);
			else join_failed(WIFI_JOIN_FAILED); /* no join: nothing posted */
			return;
		}
		if (f.user && net->sec == WPA_SEC_PSK &&
			(f.has_pass ? net->pass[0] && strcmp(f.pass, net->pass) != 0 : net->stale)) {
			join_failed(WIFI_JOIN_WRONG_KEY);
			return;
		}
		set_conn(WIFI_CONN_ADDRESSING, net->ssid);
		go(PH_ADDRESSING, STEP_MS);
		break;
	case PH_ADDRESSING:
		go(PH_NONE, 0);
		set_conn(WIFI_CONN_CONNECTED, f.ssid);
		if (f.user && (net = find(f.ssid)) && f.has_pass) net->stale = false; /* the new password replaces the old */
		if (f.user && (net = find(f.ssid)) && !net->saved) {
			net->saved = true; /* kept only once it connected */
			wfs_post_simple(WIFI_EV_SCAN, true, NULL);
		}
		end_join(WIFI_JOIN_OK);
		break;
	case PH_NONE: break;
	}
}

/* Everything goes: the join ends with result, the connection idles. */
static void go_down(wifi_join_t result) {
	go(PH_NONE, 0);
	end_join(result);
	set_conn(WIFI_CONN_IDLE, "");
	f.powered = false;
}

static void on_power(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) != (ssize_t)sizeof n || !f.powering) return;
	f.powering = false;
	if (f.fail_power) {
		f.fail_power = false;
		printf("wifi: fake: power-on fails\n");
		wfs_post_simple(WIFI_EV_POWER_FAILED, false, "wpa_supplicant didn't start (fake)");
		return;
	}
	f.powered = true;
	printf("wifi: fake: on\n");
	wfs_post_simple(WIFI_EV_POWERED, true, NULL);
	wfs_post_simple(WIFI_EV_SCAN, true, NULL);
	autojoin(AUTOJOIN_MS);
}

static bool add_timer(int *fd, loop_cb cb) {
	*fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (*fd < 0) return false;
	if (loop_add(f.loop, *fd, POLLIN, cb, NULL)) return true;
	close(*fd);
	*fd = -1;
	return false;
}

static void on_clock(int fd, short revents, void *ud);

static void fake_stop(void) {
	int *timers[] = {&f.power_timer, &f.step_timer, &f.clock_timer};
	for (size_t i = 0; i < 3; i++) {
		if (*timers[i] < 0) continue;
		loop_remove(f.loop, *timers[i]);
		close(*timers[i]);
	}
	memset(f.pass, 0, sizeof f.pass);
	f = (fake_t){.power_timer = -1, .step_timer = -1, .clock_timer = -1};
}

static bool fake_start(loop_t *loop) {
	f = (fake_t){.loop = loop, .power_timer = -1, .step_timer = -1, .clock_timer = -1};
	if (!add_timer(&f.power_timer, on_power) || !add_timer(&f.step_timer, on_step) ||
		!add_timer(&f.clock_timer, on_clock)) {
		fake_stop();
		return false;
	}
	printf("wifi: fake: started\n");
	return true;
}

static void fake_power(bool on) {
	if (on) {
		if (f.powered) wfs_post_simple(WIFI_EV_POWERED, true, NULL);
		else if (!f.powering) {
			f.powering = true;
			arm(f.power_timer, POWER_MS);
		}
		return;
	}
	f.powering = false;
	arm(f.power_timer, 0);
	go_down(WIFI_JOIN_CANCELLED);
	printf("wifi: fake: off\n");
	wfs_post_simple(WIFI_EV_POWERED, false, NULL);
}

static bool fake_down_now(int limit_ms) {
	(void)limit_ms;
	if (f.powered || f.powering) fake_power(false);
	return true;
}

static void fake_scan(void) {
	wfs_post_simple(WIFI_EV_SCAN, true, NULL);
}

static size_t fake_networks(wifi_net_t *out, size_t cap) {
	if (!f.powered) return 0;
	wpa_bss_t rows[FAKE_NETS];
	char saved[FAKE_NETS][WPA_SSID_MAX + 1];
	size_t ns = 0;
	for (size_t i = 0; i < f.n; i++) {
		rows[i] = (wpa_bss_t){.freq = 2412, .level = f.nets[i].level, .sec = f.nets[i].sec};
		memcpy(rows[i].ssid, f.nets[i].ssid, sizeof rows[i].ssid);
		if (f.nets[i].saved) memcpy(saved[ns++], f.nets[i].ssid, sizeof saved[0]);
	}
	return wfs_list(rows, f.n, f.conn != WIFI_CONN_IDLE ? f.ssid : NULL, saved, ns, out, cap);
}

static void fake_status(wifi_status_t *out) {
	out->conn = f.conn;
	snprintf(out->ssid, sizeof out->ssid, "%s", f.ssid);
	if (f.conn == WIFI_CONN_CONNECTED) snprintf(out->ip, sizeof out->ip, "%s", FAKE_IP);
	const fake_net_t *net = f.conn != WIFI_CONN_IDLE ? find(f.ssid) : NULL;
	out->level = net ? net->level : 0;
}

static void fake_join(const char *ssid, const char *pass) {
	if (f.user) { /* the first one ends */
		go(PH_NONE, 0);
		end_join(WIFI_JOIN_CANCELLED);
	}
	const fake_net_t *net = find(ssid);
	bool bad = !f.powered || (pass && !wpa_psk_valid(pass)) || (net && net->sec == WPA_SEC_UNSUPPORTED) ||
			   (net && net->sec == WPA_SEC_PSK && !pass && !net->saved);
	printf("wifi: fake: join %s%s\n", ssid, bad ? ": can't" : "");
	if (bad) {
		wfs_post_join(WIFI_JOIN_FAILED);
		return;
	}
	f.user = true;
	f.has_pass = pass != NULL;
	snprintf(f.pass, sizeof f.pass, "%s", pass ? pass : "");
	set_conn(WIFI_CONN_CONNECTING, ssid);
	go(PH_CONNECTING, f.slow_ms > 0 ? f.slow_ms : STEP_MS);
}

static void fake_join_cancel(void) {
	if (f.user) join_failed(WIFI_JOIN_CANCELLED);
}

static void fake_forget(const char *ssid) {
	fake_net_t *net = find(ssid);
	if (!net || !net->saved) return;
	net->saved = false;
	printf("wifi: fake: forgot %s\n", ssid);
	if (!f.powered) return;
	wfs_post_simple(WIFI_EV_SCAN, true, NULL);
	if (!f.user && f.conn != WIFI_CONN_IDLE && strcmp(f.ssid, ssid) == 0) {
		go(PH_NONE, 0);
		set_conn(WIFI_CONN_IDLE, "");
		autojoin(AUTOJOIN_MS); /* another saved one in range */
	}
}

static void clock_end(bool ok) {
	printf("wifi: fake: clock %s\n", ok ? "set" : "not set");
	wfs_post_simple(WIFI_EV_CLOCK, ok, ok ? NULL : "ntpdate failed (fake)");
}

static void on_clock(int fd, short revents, void *ud) {
	(void)revents;
	(void)ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) == (ssize_t)sizeof n) clock_end(f.clock_ok);
}

static void fake_set_clock(void) {
	bool ok = !f.fail_clock;
	f.fail_clock = false;
	if (f.clock_ms <= 0) {
		clock_end(ok);
		return;
	}
	printf("wifi: fake: clock in %d ms\n", f.clock_ms);
	f.clock_ok = ok;
	arm(f.clock_timer, f.clock_ms);
}

/* --- the script ---------------------------------------------------------------- */

static bool to_int(const char *s, long lo, long hi, long *out) {
	char *end;
	long v = s ? strtol(s, &end, 10) : 0;
	if (!s || end == s || *end || v < lo || v > hi) return false;
	*out = v;
	return true;
}

/* "net <ssid> <dBm> <open|psk|eap> [saved]" */
static bool script_net(char *rest) {
	char *ssid = strtok_r(rest, " ", &rest);
	char *dbm = strtok_r(NULL, " ", &rest);
	char *sec = strtok_r(NULL, " ", &rest);
	char *flag = strtok_r(NULL, " ", &rest);
	long level;
	if (!ssid || strlen(ssid) > WPA_SSID_MAX || !to_int(dbm, -120, 0, &level) || !sec) return false;
	if (flag && strcmp(flag, "saved") != 0) return false;
	wpa_security_t s;
	if (strcmp(sec, "open") == 0) s = WPA_SEC_OPEN;
	else if (strcmp(sec, "psk") == 0) s = WPA_SEC_PSK;
	else if (strcmp(sec, "eap") == 0) s = WPA_SEC_UNSUPPORTED;
	else return false;
	fake_net_t *net = find(ssid);
	if (!net) {
		if (f.n == FAKE_NETS) return false;
		net = &f.nets[f.n++];
		*net = (fake_net_t){0};
		snprintf(net->ssid, sizeof net->ssid, "%s", ssid);
	}
	net->level = (int)level;
	net->sec = s;
	net->saved = net->saved || flag;
	if (f.powered) {
		wfs_post_simple(WIFI_EV_SCAN, true, NULL);
		autojoin(AUTOJOIN_MS);
	}
	return true;
}

/* "drop [<ms>]": the connection goes; a saved network comes back after ms. */
static void script_drop(int ms) {
	if (!f.powered || f.user || (f.conn != WIFI_CONN_ADDRESSING && f.conn != WIFI_CONN_CONNECTED)) return;
	const fake_net_t *net = find(f.ssid);
	printf("wifi: fake: dropped\n");
	if (net && net->saved) {
		set_conn(WIFI_CONN_CONNECTING, f.ssid);
		go(PH_CONNECTING, ms);
	} else {
		go(PH_NONE, 0);
		set_conn(WIFI_CONN_IDLE, "");
		autojoin(AUTOJOIN_MS);
	}
}

static bool fake_script(const char *line) {
	char buf[192];
	snprintf(buf, sizeof buf, "%s", line);
	char *rest = buf;
	char *word = strtok_r(rest, " ", &rest);
	if (!word) return false;
	while (*rest == ' ') rest++;
	if (strcmp(word, "net") == 0) return script_net(rest);
	if (strcmp(word, "password") == 0) {
		char *ssid = strtok_r(rest, " ", &rest);
		while (*rest == ' ') rest++;
		fake_net_t *net = ssid ? find(ssid) : NULL;
		if (!net || !wpa_psk_valid(rest)) return false;
		snprintf(net->pass, sizeof net->pass, "%s", rest);
		net->stale = net->saved; /* a saved one's password changed: what wpa_supplicant has is wrong */
		return true;
	}
	if (strcmp(word, "slow-join") == 0) {
		long ms;
		if (!to_int(rest, 0, 600000, &ms)) return false;
		f.slow_ms = (int)ms;
		return true;
	}
	if (strcmp(word, "slow-clock") == 0) {
		long ms;
		if (!to_int(rest, 0, 600000, &ms)) return false;
		f.clock_ms = (int)ms;
		return true;
	}
	if (strcmp(word, "drop") == 0) {
		script_drop(atoi(rest) > 0 ? atoi(rest) : REJOIN_MS);
		return true;
	}
	if (rest[0]) return false; /* the rest take no argument */
	if (strcmp(word, "fail-power") == 0) {
		f.fail_power = true;
		return true;
	}
	if (strcmp(word, "clock-fail") == 0) {
		f.fail_clock = true;
		return true;
	}
	if (strcmp(word, "daemon-lost") == 0) {
		if (!f.powered) return true;
		/* As the real stack: the join ends, the connection idles, then one POWER_FAILED. */
		go_down(WIFI_JOIN_FAILED);
		printf("wifi: fake: wpa_supplicant stopped\n");
		wfs_post_simple(WIFI_EV_POWER_FAILED, false, "wpa_supplicant stopped");
		return true;
	}
	return false;
}

const wfs_ops_t wfs_fake = {
	.start = fake_start,
	.power = fake_power,
	.down_now = fake_down_now,
	.scan = fake_scan,
	.networks = fake_networks,
	.status = fake_status,
	.join = fake_join,
	.join_cancel = fake_join_cancel,
	.forget = fake_forget,
	.set_clock = fake_set_clock,
	.stop = fake_stop,
	.script = fake_script,
};
