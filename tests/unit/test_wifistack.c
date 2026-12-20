#include "src/device/wifistack_impl.h"
#include "test.h"

#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_EVENTS 64

static wifi_event_t evs[MAX_EVENTS];
static int nev;

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Runs the loop for ms, collecting the events as the event fd shows them
 * (into evs, nev of them). */
static int drain(loop_t *l, int ms) {
	nev = 0;
	long long end = now_ms() + ms;
	for (;;) {
		struct pollfd p = {.fd = wifistack_event_fd(), .events = POLLIN};
		while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
			wifi_event_t ev;
			if (!wifistack_poll_event(&ev)) break;
			if (nev < MAX_EVENTS) evs[nev++] = ev;
		}
		long long left = end - now_ms();
		if (left <= 0) return nev;
		loop_run_once(l, left < 10 ? (int)left : 10);
	}
}

/* Runs the loop until an event of `type` arrives (plus 15 ms for any companion
 * event), or up to max_ms. */
static int drain_until(loop_t *l, wifi_event_type_t type, int max_ms) {
	nev = 0;
	long long end = now_ms() + max_ms;
	bool seen = false;
	for (;;) {
		struct pollfd p = {.fd = wifistack_event_fd(), .events = POLLIN};
		while (poll(&p, 1, 0) > 0 && (p.revents & POLLIN)) {
			wifi_event_t ev;
			if (!wifistack_poll_event(&ev)) break;
			if (nev < MAX_EVENTS) evs[nev++] = ev;
			if (ev.type == type && !seen) {
				seen = true;
				long long soon = now_ms() + 15;
				if (soon < end) end = soon;
			}
		}
		long long left = end - now_ms();
		if (left <= 0) return nev;
		loop_run_once(l, left < 10 ? (int)left : 10);
	}
}

/* The index of the first collected event of type, or -1. */
static int find(wifi_event_type_t type) {
	for (int i = 0; i < nev; i++)
		if (evs[i].type == type) return i;
	return -1;
}

static int count(wifi_event_type_t type) {
	int n = 0;
	for (int i = 0; i < nev; i++) n += evs[i].type == type;
	return n;
}

static void test_wfs_list(void) {
	wpa_bss_t rows[5] = {
		{.level = -70, .sec = WPA_SEC_PSK, .ssid = "Cafe"},
		{.level = -50, .sec = WPA_SEC_PSK, .ssid = "Home"},
		{.level = -40, .sec = WPA_SEC_OPEN, .ssid = ""},
		{.level = -60, .sec = WPA_SEC_PSK, .ssid = "Cafe"},
		{.level = -65, .sec = WPA_SEC_UNSUPPORTED, .ssid = "Lab"},
	};
	const char saved_ssids[2][WPA_SSID_MAX + 1] = {"Lab", "Home"};
	wifi_net_t out[20];
	size_t n = wfs_list(rows, 5, "Home", saved_ssids, 2, out, 20);
	CHECK(n == 2 && strcmp(out[0].ssid, "Cafe") == 0 && out[0].level == -60 && !out[0].saved);
	CHECK(n == 2 && strcmp(out[1].ssid, "Lab") == 0 && out[1].sec == WPA_SEC_UNSUPPORTED && out[1].saved);
	n = wfs_list(rows, 5, NULL, NULL, 0, out, 1);
	CHECK(n == 1 && strcmp(out[0].ssid, "Home") == 0 && !out[0].saved);
}

static void test_wfs_cmdline_wlan0(void) {
	static const char a[] = "wpa_supplicant\0-Dnl80211\0-i\0wlan0\0-c\0/data/koto/wpa_supplicant.conf\0-B\0";
	static const char b[] = "/sbin/udhcpc\0-b\0-iwlan0\0";
	static const char c[] = "wpa_supplicant\0-i\0wlan1\0";
	static const char d[] = "udhcpc\0-i\0wlan0"; /* no NUL after the last argument */
	static const char e[] = "x\0/tmp/wlan0.conf\0";
	CHECK(wfs_cmdline_wlan0(a, sizeof a - 1));
	CHECK(wfs_cmdline_wlan0(b, sizeof b - 1));
	CHECK(!wfs_cmdline_wlan0(c, sizeof c - 1));
	CHECK(wfs_cmdline_wlan0(d, sizeof d - 1));
	CHECK(!wfs_cmdline_wlan0(e, sizeof e - 1));
	CHECK(!wfs_cmdline_wlan0(a, 20)); /* cut before it */
	CHECK(!wfs_cmdline_wlan0(NULL, 0));
}


/* --- the real stack against a scripted wpa_supplicant ------------------------------ */

#define DAEMON_LOG 256

/* A control socket that answers as wpa_supplicant 2.9 does, from a table of
 * networks, and logs every request. Events go out when the test says. */
static struct {
	int fd;
	char dir[64];
	pthread_t thread;
	pthread_mutex_t mu;
	bool quit;
	struct sockaddr_un attached;
	socklen_t attached_len;
	char log[DAEMON_LOG][256];
	int nlog;
	struct {
		int id;
		char ssid[33];
		int priority;
		bool disabled;
	} nets[8];
	int nnets, next_id;
	char state[24];
	int cur_id;
	int saves;
	char config[256]; /* what the last SAVE_CONFIG wrote: "<ssid>:<disabled>;" each */
	char slow[32];	  /* requests starting so are answered slow_ms late */
	int slow_ms;
} wd;

static void hex_to_text(const char *hex, char *out, size_t cap) {
	size_t n = 0;
	for (; hex[0] && hex[1] && n + 1 < cap; hex += 2) {
		unsigned v;
		sscanf(hex, "%2x", &v);
		out[n++] = (char)v;
	}
	out[n] = '\0';
}

static int net_index(int id) {
	for (int i = 0; i < wd.nnets; i++)
		if (wd.nets[i].id == id) return i;
	return -1;
}

static void answer(const char *req, char *out, size_t cap) {
	int id, v;
	char word[96];
	snprintf(out, cap, "OK\n");
	if (strcmp(req, "PING") == 0) snprintf(out, cap, "PONG\n");
	else if (strcmp(req, "STATUS") == 0) {
		int i = net_index(wd.cur_id);
		if (i >= 0 && strcmp(wd.state, "COMPLETED") == 0) {
			snprintf(out, cap, "bssid=00:11:22:33:44:55\nfreq=2412\nssid=%s\nid=%d\nmode=station\nwpa_state=%s\n", wd.nets[i].ssid,
					 wd.cur_id, wd.state);
		} else {
			snprintf(out, cap, "wpa_state=%s\naddress=aa:bb:cc:dd:ee:ff\n", wd.state);
		}
	} else if (strcmp(req, "SIGNAL_POLL") == 0) snprintf(out, cap, "RSSI=-55\nLINKSPEED=65\nNOISE=9999\nFREQUENCY=2412\n");
	else if (strcmp(req, "LIST_NETWORKS") == 0) {
		size_t n = (size_t)snprintf(out, cap, "network id / ssid / bssid / flags\n");
		for (int i = 0; i < wd.nnets && n < cap; i++)
			n += (size_t)snprintf(out + n, cap - n, "%d\t%s\tany\t%s%s\n", wd.nets[i].id, wd.nets[i].ssid,
								  wd.nets[i].id == wd.cur_id ? "[CURRENT]" : "", wd.nets[i].disabled ? "[DISABLED]" : "");
	} else if (strcmp(req, "SCAN_RESULTS") == 0) {
		snprintf(out, cap,
				 "bssid / frequency / signal level / flags / ssid\n"
				 "00:11:22:33:44:55\t2412\t-50\t[WPA2-PSK-CCMP][ESS]\tHome\n"
				 "00:11:22:33:44:66\t2437\t-62\t[WPA2-PSK-CCMP][ESS]\tCafe\n"
				 "00:11:22:33:44:77\t2462\t-75\t[ESS]\tFree Wi\\xc2\\xb7Fi\n");
	} else if (strcmp(req, "ADD_NETWORK") == 0) {
		wd.nets[wd.nnets].id = wd.next_id++;
		wd.nets[wd.nnets].ssid[0] = '\0';
		wd.nets[wd.nnets].priority = 0;
		wd.nets[wd.nnets].disabled = true; /* as wpa_supplicant adds them */
		snprintf(out, cap, "%d\n", wd.nets[wd.nnets++].id);
	} else if (sscanf(req, "SET_NETWORK %d ssid %95s", &id, word) == 2 && net_index(id) >= 0) {
		hex_to_text(word, wd.nets[net_index(id)].ssid, sizeof wd.nets[0].ssid);
	} else if (sscanf(req, "SET_NETWORK %d priority %d", &id, &v) == 2 && net_index(id) >= 0) {
		wd.nets[net_index(id)].priority = v;
	} else if (sscanf(req, "GET_NETWORK %d priority", &id) == 1 && net_index(id) >= 0) {
		snprintf(out, cap, "%d", wd.nets[net_index(id)].priority);
	} else if (sscanf(req, "REMOVE_NETWORK %d", &id) == 1) {
		int i = net_index(id);
		if (i < 0) snprintf(out, cap, "FAIL\n");
		else wd.nets[i] = wd.nets[--wd.nnets];
	} else if (sscanf(req, "SELECT_NETWORK %d", &id) == 1 && net_index(id) >= 0) {
		for (int i = 0; i < wd.nnets; i++) wd.nets[i].disabled = wd.nets[i].id != id;
	} else if (strcmp(req, "ENABLE_NETWORK all") == 0) {
		for (int i = 0; i < wd.nnets; i++) wd.nets[i].disabled = false;
	} else if (strcmp(req, "SAVE_CONFIG") == 0) {
		wd.saves++;
		size_t n = 0;
		wd.config[0] = '\0';
		for (int i = 0; i < wd.nnets && n < sizeof wd.config; i++)
			n += (size_t)snprintf(wd.config + n, sizeof wd.config - n, "%s:%d;", wd.nets[i].ssid, wd.nets[i].disabled);
	}
}

static void *daemon_main(void *ud) {
	(void)ud;
	for (;;) {
		struct pollfd p = {.fd = wd.fd, .events = POLLIN};
		poll(&p, 1, 20);
		pthread_mutex_lock(&wd.mu);
		if (wd.quit) {
			pthread_mutex_unlock(&wd.mu);
			return NULL;
		}
		char req[256], out[2048];
		struct sockaddr_un from;
		socklen_t flen = sizeof from;
		ssize_t n = recvfrom(wd.fd, req, sizeof req - 1, MSG_DONTWAIT, (struct sockaddr *)&from, &flen);
		if (n > 0) {
			req[n] = '\0';
			if (wd.nlog < DAEMON_LOG) snprintf(wd.log[wd.nlog++], sizeof wd.log[0], "%s", req);
			if (wd.slow[0] && strncmp(req, wd.slow, strlen(wd.slow)) == 0) {
				int ms = wd.slow_ms;
				pthread_mutex_unlock(&wd.mu);
				struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000};
				nanosleep(&ts, NULL);
				pthread_mutex_lock(&wd.mu);
			}
			if (strcmp(req, "ATTACH") == 0) {
				wd.attached = from;
				wd.attached_len = flen;
			}
			answer(req, out, sizeof out);
			sendto(wd.fd, out, strlen(out), 0, (struct sockaddr *)&from, flen);
		}
		pthread_mutex_unlock(&wd.mu);
	}
}

static void daemon_start(void) {
	memset(&wd, 0, sizeof wd);
	pthread_mutex_init(&wd.mu, NULL);
	snprintf(wd.dir, sizeof wd.dir, "/tmp/r1wfs-XXXXXX");
	CHECK(mkdtemp(wd.dir) != NULL);
	wd.fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	struct sockaddr_un a = {.sun_family = AF_UNIX};
	snprintf(a.sun_path, sizeof a.sun_path, "%s/wlan0", wd.dir);
	CHECK(bind(wd.fd, (struct sockaddr *)&a, sizeof a) == 0);
	snprintf(wd.state, sizeof wd.state, "SCANNING");
	wd.cur_id = -1;
	wd.next_id = 1;
	wd.nets[0].id = 0; /* one saved network */
	snprintf(wd.nets[0].ssid, sizeof wd.nets[0].ssid, "Home");
	wd.nets[0].priority = 4;
	wd.nnets = 1;
	pthread_create(&wd.thread, NULL, daemon_main, NULL);
	wfs_test_ctrl_dir = wd.dir;
}

static void daemon_stop(void) {
	pthread_mutex_lock(&wd.mu);
	wd.quit = true;
	pthread_mutex_unlock(&wd.mu);
	pthread_join(wd.thread, NULL);
	close(wd.fd);
	char path[96];
	snprintf(path, sizeof path, "%s/wlan0", wd.dir);
	unlink(path);
	CHECK(rmdir(wd.dir) == 0); /* our client sockets were unlinked */
	pthread_mutex_destroy(&wd.mu);
	wfs_test_ctrl_dir = NULL;
}

static void daemon_event(const char *text) {
	pthread_mutex_lock(&wd.mu);
	if (wd.attached_len) sendto(wd.fd, text, strlen(text), 0, (struct sockaddr *)&wd.attached, wd.attached_len);
	pthread_mutex_unlock(&wd.mu);
}

/* The index of the first logged request from `from` on that starts with prefix, or -1. */
static int logged(int from, const char *prefix) {
	pthread_mutex_lock(&wd.mu);
	int at = -1;
	for (int i = from; i < wd.nlog && at < 0; i++)
		if (strncmp(wd.log[i], prefix, strlen(prefix)) == 0) at = i;
	pthread_mutex_unlock(&wd.mu);
	return at;
}

static int log_end(void) {
	pthread_mutex_lock(&wd.mu);
	int n = wd.nlog;
	pthread_mutex_unlock(&wd.mu);
	return n;
}

/* Waits (the loop not run: the app hears nothing meanwhile) for a request. */
static int wait_logged(int from, const char *prefix, int ms) {
	long long end = now_ms() + ms;
	int at;
	while ((at = logged(from, prefix)) < 0 && now_ms() < end) {
		struct timespec ts = {0, 5 * 1000000};
		nanosleep(&ts, NULL);
	}
	return at;
}

static void daemon_slow(const char *prefix, int ms) {
	pthread_mutex_lock(&wd.mu);
	snprintf(wd.slow, sizeof wd.slow, "%s", prefix);
	wd.slow_ms = ms;
	pthread_mutex_unlock(&wd.mu);
}

static void daemon_saved(int id, const char *ssid) {
	pthread_mutex_lock(&wd.mu);
	wd.nets[wd.nnets].id = id;
	snprintf(wd.nets[wd.nnets].ssid, sizeof wd.nets[0].ssid, "%s", ssid);
	wd.nets[wd.nnets].priority = 1;
	wd.nets[wd.nnets++].disabled = false;
	pthread_mutex_unlock(&wd.mu);
}

/* The config the last SAVE_CONFIG wrote, and how many there were. */
static int daemon_config(char *out, size_t cap) {
	pthread_mutex_lock(&wd.mu);
	snprintf(out, cap, "%s", wd.config);
	int n = wd.saves;
	pthread_mutex_unlock(&wd.mu);
	return n;
}

static void daemon_set(const char *state, int cur_id) {
	pthread_mutex_lock(&wd.mu);
	snprintf(wd.state, sizeof wd.state, "%s", state);
	wd.cur_id = cur_id;
	pthread_mutex_unlock(&wd.mu);
}

/* Bring-up on the scripted socket, the scan list, a wrong password then the
 * right one (saved above Home), the connection's states, and the daemon going. */
static void test_wifistack_real_join(void) {
	daemon_start();
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	CHECK(!wifistack_fake_script("fail-power"));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	int i = find(WIFI_EV_POWERED);
	CHECK(i >= 0 && evs[i].ok);
	CHECK(logged(0, "PING") >= 0 && logged(0, "ATTACH") >= 0 && logged(0, "STATUS") >= 0);

	daemon_event("<3>CTRL-EVENT-SCAN-RESULTS ");
	drain_until(l, WIFI_EV_SCAN, 300);
	CHECK(find(WIFI_EV_SCAN) >= 0);
	wifi_net_t nets[20];
	size_t n = wifistack_networks(nets, 20);
	CHECK(n == 3 && strcmp(nets[0].ssid, "Home") == 0 && nets[0].saved && nets[0].sec == WPA_SEC_PSK);
	CHECK(n == 3 && strcmp(nets[1].ssid, "Cafe") == 0 && !nets[1].saved);
	CHECK(n == 3 && strcmp(nets[2].ssid, "Free Wi\xc2\xb7" "Fi") == 0 && nets[2].sec == WPA_SEC_OPEN);

	/* Wrong password: added, refused, removed, the others enabled again. */
	int mark = log_end();
	wifistack_join("Cafe", "nope1234");
	CHECK(wait_logged(mark, "SELECT_NETWORK 1", 500) >= mark);
	drain(l, 25);
	wifi_status_t st;
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTING && strcmp(st.ssid, "Cafe") == 0 && st.level == -62);
	int add = logged(mark, "ADD_NETWORK");
	CHECK(add >= 0 && logged(add, "SET_NETWORK 1 ssid 43616665") > add);
	CHECK(logged(add, "SET_NETWORK 1 psk \"nope1234\"") > add && logged(add, "SELECT_NETWORK 1") > add);
	daemon_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=1 ssid=\"Cafe\" auth_failures=1 duration=10 reason=WRONG_KEY");
	drain_until(l, WIFI_EV_JOIN_DONE, 300);
	i = find(WIFI_EV_JOIN_DONE);
	CHECK(i >= 0 && evs[i].join == WIFI_JOIN_WRONG_KEY);
	CHECK(logged(add, "REMOVE_NETWORK 1") > add && logged(add, "ENABLE_NETWORK all") > add);
	n = wifistack_networks(nets, 20);
	CHECK(n == 3 && !nets[1].saved);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_IDLE);

	/* The right one: connected, addressed, saved above Home. */
	mark = log_end();
	wifistack_join("Cafe", "hunter22");
	CHECK(wait_logged(mark, "SELECT_NETWORK 2", 500) >= mark);
	drain(l, 20);
	daemon_set("COMPLETED", 2);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:66 completed [id=2 id_str=]");
	drain(l, 30);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_ADDRESSING && strcmp(st.ssid, "Cafe") == 0);
	CHECK(find(WIFI_EV_JOIN_DONE) < 0); /* the address completes it */
	wfs_test_addr("192.168.1.20");
	drain_until(l, WIFI_EV_JOIN_DONE, 300);
	i = find(WIFI_EV_JOIN_DONE);
	CHECK(i >= 0 && evs[i].join == WIFI_JOIN_OK);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTED && strcmp(st.ssid, "Cafe") == 0 && strcmp(st.ip, "192.168.1.20") == 0 &&
		  st.level == -55);
	CHECK(logged(mark, "GET_NETWORK 0 priority") > mark && logged(mark, "SET_NETWORK 2 priority 5") > mark);
	CHECK(logged(mark, "SAVE_CONFIG") > mark);
	n = wifistack_networks(nets, 20);
	CHECK(n == 2 && strcmp(nets[0].ssid, "Home") == 0); /* Cafe is the connected one */

	/* A drop and back to the same network: its address still holds. */
	daemon_event("<3>CTRL-EVENT-DISCONNECTED bssid=00:11:22:33:44:66 reason=4 locally_generated=0");
	drain(l, 50);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTING && strcmp(st.ssid, "Cafe") == 0 && !st.ip[0]);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:66 completed [id=2 id_str=]");
	drain(l, 50);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTED && strcmp(st.ip, "192.168.1.20") == 0);
	/* Then another network: the old address is not its; its name at once. */
	daemon_event("<3>CTRL-EVENT-DISCONNECTED bssid=00:11:22:33:44:66 reason=4 locally_generated=0");
	daemon_set("COMPLETED", 0);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:55 completed [id=0 id_str=]");
	drain(l, 30);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_ADDRESSING && strcmp(st.ssid, "Home") == 0);
	wfs_test_addr(NULL); /* udhcpc's release */
	wfs_test_addr("10.0.0.7");
	drain(l, 100);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTED && strcmp(st.ssid, "Home") == 0 && strcmp(st.ip, "10.0.0.7") == 0);

	/* The address goes, then the link; Home is saved: connecting. */
	wfs_test_addr(NULL);
	drain(l, 50);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_ADDRESSING && !st.ip[0]);
	daemon_set("SCANNING", -1);
	daemon_event("<3>CTRL-EVENT-DISCONNECTED bssid=00:11:22:33:44:66 reason=3 locally_generated=1");
	drain(l, 50);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTING);
	daemon_event("<3>CTRL-EVENT-NETWORK-NOT-FOUND ");
	drain(l, 50);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_IDLE);

	/* Forget Home: removed and saved. */
	mark = log_end();
	wifistack_forget("Home");
	CHECK(wait_logged(mark, "SAVE_CONFIG", 500) >= mark);
	drain(l, 25);
	CHECK(logged(mark, "REMOVE_NETWORK 0") > mark && logged(mark, "SAVE_CONFIG") > mark);
	n = wifistack_networks(nets, 20);
	CHECK(n == 3 && strcmp(nets[0].ssid, "Home") == 0 && !nets[0].saved);

	/* wpa_supplicant goes: POWER_FAILED, then a power-on works again. */
	daemon_event("<3>CTRL-EVENT-TERMINATING ");
	drain_until(l, WIFI_EV_POWER_FAILED, 300);
	i = find(WIFI_EV_POWER_FAILED);
	CHECK(i >= 0 && strcmp(evs[i].error, "wpa_supplicant stopped") == 0);
	CHECK(wifistack_networks(nets, 20) == 0);
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(find(WIFI_EV_POWERED) >= 0 && evs[find(WIFI_EV_POWERED)].ok);

	/* A join cut short by the switch: CANCELLED, then down, TERMINATE sent. */
	wifistack_join("Cafe", NULL);
	drain(l, 30);
	mark = log_end();
	wifistack_power(false);
	drain_until(l, WIFI_EV_POWERED, 500);
	i = find(WIFI_EV_JOIN_DONE);
	CHECK(i >= 0 && evs[i].join == WIFI_JOIN_CANCELLED);
	CHECK(find(WIFI_EV_POWERED) > i && !evs[find(WIFI_EV_POWERED)].ok);
	CHECK(logged(mark, "TERMINATE") >= mark);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
}

/* Down before a suspend while up; and the daemon dying unseen (no
 * TERMINATING): the worker's PING finds it gone only once WATCH passes, so
 * here a request does. */
static void test_wifistack_real_down_now(void) {
	daemon_start();
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(find(WIFI_EV_POWERED) >= 0);
	long long t0 = now_ms();
	CHECK(wifistack_down_now(3000));
	CHECK(now_ms() - t0 < 2500);
	drain_until(l, WIFI_EV_POWERED, 100);
	int i = find(WIFI_EV_POWERED);
	CHECK(i >= 0 && !evs[i].ok);
	CHECK(logged(0, "TERMINATE") >= 0);
	CHECK(wifistack_down_now(1000)); /* down already: quiet */
	drain(l, 25);
	CHECK(nev == 0);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
}

/* The real stack on a host: no radio, and nothing touched. */
static void test_wifistack_real_no_radio(void) {
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWER_FAILED, 300);
	int i = find(WIFI_EV_POWER_FAILED);
	CHECK(i >= 0 && strstr(evs[i].error, "no Wi-Fi radio"));
	wifistack_join("Home", NULL);
	wifistack_scan();
	wifistack_set_clock();
	drain_until(l, WIFI_EV_CLOCK, 300);
	i = find(WIFI_EV_JOIN_DONE);
	CHECK(i >= 0 && evs[i].join == WIFI_JOIN_FAILED);
	CHECK(find(WIFI_EV_SCAN) >= 0);
	i = find(WIFI_EV_CLOCK);
	CHECK(i >= 0 && !evs[i].ok);
	wifistack_power(false);
	drain_until(l, WIFI_EV_POWERED, 300);
	i = find(WIFI_EV_POWERED);
	CHECK(i >= 0 && !evs[i].ok);
	CHECK(wifistack_down_now(1000));
	wifistack_stop();
	loop_destroy(l);
}

/* A forget while a join waits: removed at once, but saved only once the join
 * has ended, so the config never keeps the join's block or the others
 * disabled. Also when the switch ends the join. */
static void test_wifistack_real_forget_during_join(void) {
	daemon_start();
	daemon_saved(5, "Office");
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(find(WIFI_EV_POWERED) >= 0);
	int mark = log_end();
	wifistack_join("Cafe", "nope1234");
	CHECK(wait_logged(mark, "SELECT_NETWORK 1", 500) >= mark);
	drain(l, 20);
	wifistack_forget("Office");
	CHECK(wait_logged(mark, "REMOVE_NETWORK 5", 500) >= mark);
	drain(l, 20);
	char config[256];
	CHECK(logged(mark, "REMOVE_NETWORK 5") >= mark);
	CHECK(daemon_config(config, sizeof config) == 0); /* held */
	daemon_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=1 ssid=\"Cafe\" auth_failures=1 duration=10 reason=WRONG_KEY");
	drain_until(l, WIFI_EV_JOIN_DONE, 300);
	int i = find(WIFI_EV_JOIN_DONE);
	CHECK(i >= 0 && evs[i].join == WIFI_JOIN_WRONG_KEY);
	CHECK(daemon_config(config, sizeof config) == 1 && strcmp(config, "Home:0;") == 0);

	/* The switch ends the next join: the held forget is saved before TERMINATE. */
	mark = log_end();
	wifistack_join("Cafe", "nope5678");
	CHECK(wait_logged(mark, "SELECT_NETWORK 2", 500) >= mark);
	drain(l, 20);
	wifistack_forget("Home");
	CHECK(wait_logged(mark, "REMOVE_NETWORK 0", 500) >= mark);
	drain(l, 20);
	CHECK(daemon_config(config, sizeof config) == 1);
	wifistack_power(false);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(daemon_config(config, sizeof config) == 2 && strcmp(config, "") == 0);
	int save = logged(mark, "SAVE_CONFIG");
	CHECK(save >= mark && logged(save, "TERMINATE") > save);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
}

/* No ENABLE_NETWORK all between a replacing join's SELECT_NETWORK and its
 * end. (a) Replaced while the worker starts the first; (b) replaced after the
 * worker started it, before the app heard. */
static void test_wifistack_real_join_replaced(void) {
	daemon_start();
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(find(WIFI_EV_POWERED) >= 0);
	wfs_test_addr("10.1.1.1"); /* an address is no association */
	drain(l, 30);
	wifi_status_t st;
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_IDLE);
	wfs_test_addr(NULL);

	/* (a) */
	daemon_slow("ADD_NETWORK", 80);
	int mark = log_end();
	wifistack_join("Cafe", "first111");
	CHECK(wait_logged(mark, "ADD_NETWORK", 1000) >= mark);
	wifistack_join("Cafe", "second22");
	CHECK(wait_logged(mark, "SELECT_NETWORK 2", 1000) >= mark);
	drain_until(l, WIFI_EV_JOIN_DONE, 500);
	CHECK(count(WIFI_EV_JOIN_DONE) == 1 && evs[find(WIFI_EV_JOIN_DONE)].join == WIFI_JOIN_CANCELLED);
	int sel = logged(mark, "SELECT_NETWORK 2");
	CHECK(sel > mark && logged(sel, "ENABLE_NETWORK all") < 0);
	CHECK(logged(mark, "REMOVE_NETWORK 1") >= mark);
	daemon_event("<3>CTRL-EVENT-SSID-TEMP-DISABLED id=2 ssid=\"Cafe\" auth_failures=1 duration=10 reason=WRONG_KEY");
	drain_until(l, WIFI_EV_JOIN_DONE, 300);
	CHECK(find(WIFI_EV_JOIN_DONE) >= 0 && evs[find(WIFI_EV_JOIN_DONE)].join == WIFI_JOIN_WRONG_KEY);
	CHECK(logged(sel, "ENABLE_NETWORK all") > sel);

	/* (b) */
	daemon_slow("", 0);
	mark = log_end();
	wifistack_join("Cafe", "third333");
	CHECK(wait_logged(mark, "SELECT_NETWORK 3", 1000) >= mark);
	struct timespec ts = {0, 30 * 1000000}; /* its answer queued, unheard */
	nanosleep(&ts, NULL);
	wifistack_join("Cafe", "fourth44");
	CHECK(wait_logged(mark, "SELECT_NETWORK 4", 1000) >= mark);
	drain_until(l, WIFI_EV_JOIN_DONE, 500);
	CHECK(count(WIFI_EV_JOIN_DONE) == 1 && evs[find(WIFI_EV_JOIN_DONE)].join == WIFI_JOIN_CANCELLED);
	sel = logged(mark, "SELECT_NETWORK 4");
	CHECK(sel > mark && logged(sel, "ENABLE_NETWORK all") < 0);
	CHECK(logged(mark, "REMOVE_NETWORK 3") >= mark);
	daemon_set("COMPLETED", 4);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:66 completed [id=4 id_str=]");
	drain(l, 30);
	wfs_test_addr("192.168.1.30");
	drain_until(l, WIFI_EV_JOIN_DONE, 300);
	CHECK(find(WIFI_EV_JOIN_DONE) >= 0 && evs[find(WIFI_EV_JOIN_DONE)].join == WIFI_JOIN_OK);
	char config[256];
	CHECK(daemon_config(config, sizeof config) == 1 && strcmp(config, "Home:0;Cafe:0;") == 0);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
}

/* The address alone is not connected: udhcpc's script writes the name server after it, and a lookup
 * in between fails (the R1: a Last.fm send as Wi-Fi connected). Connected once resolv.conf has one,
 * or 3 s after the address on a network that gives none. */
static void test_wifistack_real_name_server(void) {
	char resolv[] = "/tmp/r1wfs-resolv-XXXXXX";
	int fd = mkstemp(resolv);
	CHECK(fd >= 0);
	close(fd);
	wfs_test_resolv = resolv;
	daemon_start();
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 500);
	CHECK(find(WIFI_EV_POWERED) >= 0);
	daemon_set("COMPLETED", 0);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:55 completed [id=0 id_str=]");
	drain(l, 30);
	wfs_test_addr("192.168.0.5");
	drain(l, 100);
	wifi_status_t st;
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_ADDRESSING);
	FILE *f = fopen(resolv, "w");
	CHECK(f != NULL);
	fputs("nameserver 192.168.0.1 # wlan0\n", f);
	fclose(f);
	drain_until(l, WIFI_EV_STATE, 300);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTED && strcmp(st.ip, "192.168.0.5") == 0);

	/* Another network, no name server: addressing until 3 s after its address. */
	daemon_event("<3>CTRL-EVENT-DISCONNECTED bssid=00:11:22:33:44:55 reason=4 locally_generated=0");
	wfs_test_addr(NULL);
	drain(l, 30);
	CHECK(truncate(resolv, 0) == 0);
	daemon_saved(3, "Cafe");
	daemon_set("COMPLETED", 3);
	daemon_event("<3>CTRL-EVENT-CONNECTED - Connection to 00:11:22:33:44:66 completed [id=3 id_str=]");
	drain(l, 30);
	wfs_test_addr("10.0.0.7");
	drain(l, 2500);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_ADDRESSING);
	drain_until(l, WIFI_EV_STATE, 800);
	wifistack_status(&st);
	CHECK(st.conn == WIFI_CONN_CONNECTED && strcmp(st.ip, "10.0.0.7") == 0);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
	wfs_test_resolv = NULL;
	unlink(resolv);
}

/* A down during the bring-up stops it at the next step; a clock job queued
 * behind other work is skipped once Wi-Fi goes off, so it never holds up the
 * down. */
static void test_wifistack_real_down_during_work(void) {
	daemon_start();
	loop_t *l = loop_create();
	CHECK(wifistack_start(l));
	daemon_slow("PING", 100);
	wifistack_power(true);
	CHECK(wait_logged(0, "PING", 1000) >= 0);
	long long t0 = now_ms();
	CHECK(wifistack_down_now(3000));
	CHECK(now_ms() - t0 < 1500);
	drain_until(l, WIFI_EV_POWERED, 100);
	CHECK(find(WIFI_EV_POWER_FAILED) < 0);
	int i = find(WIFI_EV_POWERED);
	CHECK(i >= 0 && !evs[i].ok && count(WIFI_EV_POWERED) == 1);
	CHECK(logged(0, "ATTACH") < 0); /* stopped after the PING step */

	daemon_slow("SCAN", 150);
	wifistack_power(true);
	drain_until(l, WIFI_EV_POWERED, 1000);
	CHECK(find(WIFI_EV_POWERED) >= 0 && evs[find(WIFI_EV_POWERED)].ok);
	int mark = log_end();
	wifistack_scan(); /* the worker held in SCAN */
	CHECK(wait_logged(mark, "SCAN", 1000) >= mark);
	wifistack_set_clock();
	t0 = now_ms();
	CHECK(wifistack_down_now(3000));
	CHECK(now_ms() - t0 < 1500);
	drain_until(l, WIFI_EV_CLOCK, 100);
	i = find(WIFI_EV_CLOCK);
	CHECK(i >= 0 && !evs[i].ok && strcmp(evs[i].error, "Wi-Fi went off") == 0);
	wifistack_stop();
	loop_destroy(l);
	daemon_stop();
}

void run_wifistack_tests(void) {
	RUN(test_wfs_list);
	RUN(test_wfs_cmdline_wlan0);
	RUN(test_wifistack_real_no_radio);
	RUN(test_wifistack_real_join);
	RUN(test_wifistack_real_down_now);
	RUN(test_wifistack_real_forget_during_join);
	RUN(test_wifistack_real_join_replaced);
	RUN(test_wifistack_real_name_server);
	RUN(test_wifistack_real_down_during_work);
}
