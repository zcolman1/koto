#include "src/device/btdbus.h"
#include "test.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define IFACE "org.r1player.Test"
#define PATH "/org/r1player/test"

static long long now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Runs the loop until *flag is set or ms pass. */
static void run_until(loop_t *l, const bool *flag, int ms) {
	long long end = now_ms() + ms;
	while (!*flag) {
		long long left = end - now_ms();
		if (left <= 0) break;
		loop_run_once(l, (int)left);
	}
}

/* A private session daemon; false (and nothing running) without dbus-daemon. */
static bool start_daemon(char *addr, size_t cap, pid_t *pid) {
	int p[2];
	if (pipe(p) < 0) return false;
	*pid = fork();
	if (*pid < 0) {
		close(p[0]);
		close(p[1]);
		return false;
	}
	if (*pid == 0) {
		dup2(p[1], STDOUT_FILENO);
		close(p[0]);
		close(p[1]);
		execlp("dbus-daemon", "dbus-daemon", "--session", "--print-address", "--nofork", (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	size_t n = 0;
	long long end = now_ms() + 3000;
	bool line = false;
	while (!line && n + 1 < cap) {
		struct pollfd pfd = {.fd = p[0], .events = POLLIN};
		long long left = end - now_ms();
		if (left <= 0 || poll(&pfd, 1, (int)left) <= 0) break;
		ssize_t r = read(p[0], addr + n, cap - 1 - n);
		if (r <= 0) break;
		n += (size_t)r;
		addr[n] = '\0';
		line = strchr(addr, '\n') != NULL;
	}
	close(p[0]);
	if (!line) {
		kill(*pid, SIGTERM);
		waitpid(*pid, NULL, 0);
		return false;
	}
	*strchr(addr, '\n') = '\0';
	return true;
}

static void stop_daemon(pid_t pid) {
	kill(pid, SIGTERM);
	waitpid(pid, NULL, 0);
}

typedef struct {
	bool got;
	char text[64];
} seen_t;

static DBusHandlerResult on_ping(DBusConnection *c, DBusMessage *m, void *ud) {
	(void)c;
	seen_t *s = ud;
	const char *text;
	if (!dbus_message_is_signal(m, IFACE, "Ping")) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	if (dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID)) {
		snprintf(s->text, sizeof s->text, "%s", text);
	}
	s->got = true;
	return DBUS_HANDLER_RESULT_HANDLED;
}

static void test_btdbus_roundtrip(const char *addr) {
	loop_t *l = loop_create();
	btdbus_t *a = btdbus_open_address(l, addr);
	btdbus_t *b = btdbus_open_address(l, addr);
	CHECK(a && b);
	if (!a || !b) goto out;
	int fd = -1;
	CHECK(dbus_connection_get_unix_fd(btdbus_conn(a), &fd) && (fcntl(fd, F_GETFD) & FD_CLOEXEC));
	seen_t s = {0};
	btdbus_set_filter(b, on_ping, &s);
	CHECK(btdbus_match(b, "type='signal',interface='" IFACE "'"));

	DBusMessage *m = dbus_message_new_signal(PATH, IFACE, "Ping");
	const char *text = "hello";
	dbus_message_append_args(m, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
	CHECK(dbus_connection_send(btdbus_conn(a), m, NULL));
	dbus_message_unref(m);
	run_until(l, &s.got, 1000);
	CHECK(s.got && strcmp(s.text, "hello") == 0);
out:
	btdbus_close(a);
	btdbus_close(b);
	loop_destroy(l);
}

typedef struct {
	bool done, ok;
	int calls;
	btdbus_t *close; /* closed from inside the answer */
} matched_t;

static void on_matched(bool ok, void *ud) {
	matched_t *m = ud;
	m->done = true;
	m->ok = ok;
	m->calls++;
	if (m->close) btdbus_close(m->close);
}

/* btdbus_match_async: nothing is answered inside the call, one answer comes for all the rules, and a
 * signal sent by someone who was called after it is seen, though the rules' replies had not come. */
static void test_btdbus_match_async(const char *addr) {
	static const char *const rules[] = {"type='signal',interface='org.r1player.Other'",
										"type='signal',interface='" IFACE "'"};
	static const char *const bad[] = {"type='signal',interface='" IFACE "'", "type='nonsense'",
									  "type='signal',interface='org.r1player.Other'"};
	loop_t *l = loop_create();
	btdbus_t *a = btdbus_open_address(l, addr), *b = btdbus_open_address(l, addr);
	CHECK(a && b);
	if (!a || !b) goto out;
	seen_t s = {0};
	matched_t m = {0};
	btdbus_set_filter(b, on_ping, &s);
	CHECK(btdbus_match_async(b, rules, 2, on_matched, &m) && !m.done);
	CHECK(!btdbus_match_async(b, rules, 2, on_matched, &m)); /* one at a time */
	run_until(l, &m.done, 2000);
	CHECK(m.ok && m.calls == 1);
	DBusMessage *sig = dbus_message_new_signal(PATH, IFACE, "Ping");
	const char *text = "async";
	dbus_message_append_args(sig, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
	dbus_connection_send(btdbus_conn(a), sig, NULL);
	dbus_message_unref(sig);
	run_until(l, &s.got, 1000);
	CHECK(s.got && strcmp(s.text, "async") == 0);

	/* One refused: one answer, false, which may close the connection. */
	m = (matched_t){.close = b};
	CHECK(btdbus_match_async(b, bad, 3, on_matched, &m));
	run_until(l, &m.done, 2000);
	CHECK(m.done && !m.ok);
	for (int i = 0; i < 3; i++) loop_run_once(l, 20);
	CHECK(m.calls == 1);

	/* Closed while it waits: no answer at all. */
	b = btdbus_open_address(l, addr);
	CHECK(b != NULL);
	m = (matched_t){0};
	if (b) CHECK(btdbus_match_async(b, rules, 2, on_matched, &m));
	btdbus_close(b);
	b = NULL;
	for (int i = 0; i < 3; i++) loop_run_once(l, 20);
	CHECK(m.calls == 0);
out:
	btdbus_close(a);
	btdbus_close(b);
	loop_destroy(l);
}

/* The callee: replies to Echo with its argument, never answers Silent. */
static DBusHandlerResult on_call(DBusConnection *c, DBusMessage *m, void *ud) {
	(void)ud;
	if (dbus_message_is_method_call(m, IFACE, "Silent")) return DBUS_HANDLER_RESULT_HANDLED;
	if (!dbus_message_is_method_call(m, IFACE, "Echo")) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	const char *text;
	if (!dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID)) {
		return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	}
	DBusMessage *r = dbus_message_new_method_return(m);
	dbus_message_append_args(r, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
	dbus_connection_send(c, r, NULL);
	dbus_message_unref(r);
	return DBUS_HANDLER_RESULT_HANDLED;
}

typedef struct {
	bool done;
	bool error;
	char text[64];
	long long at;
} reply_t;

static void on_reply(DBusPendingCall *p, void *ud) {
	reply_t *r = ud;
	DBusMessage *m = dbus_pending_call_steal_reply(p);
	const char *text;
	r->error = dbus_message_get_type(m) == DBUS_MESSAGE_TYPE_ERROR;
	if (r->error) {
		snprintf(r->text, sizeof r->text, "%s", dbus_message_get_error_name(m));
	} else if (dbus_message_get_args(m, NULL, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID)) {
		snprintf(r->text, sizeof r->text, "%s", text);
	}
	dbus_message_unref(m);
	r->at = now_ms();
	r->done = true;
}

/* Sends method to a's unique name from b, with a reply timeout of ms. */
static bool call_async(btdbus_t *b, btdbus_t *a, const char *method, int ms, reply_t *r) {
	DBusMessage *m = dbus_message_new_method_call(dbus_bus_get_unique_name(btdbus_conn(a)), PATH, IFACE, method);
	const char *text = "echo me";
	dbus_message_append_args(m, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
	DBusPendingCall *p = NULL;
	bool ok = dbus_connection_send_with_reply(btdbus_conn(b), m, &p, ms) && p;
	dbus_message_unref(m);
	if (!ok) return false;
	dbus_pending_call_set_notify(p, on_reply, r, NULL);
	dbus_pending_call_unref(p);
	return true;
}

static void test_btdbus_method_call(const char *addr) {
	loop_t *l = loop_create();
	btdbus_t *a = btdbus_open_address(l, addr);
	btdbus_t *b = btdbus_open_address(l, addr);
	CHECK(a && b);
	if (!a || !b) goto out;
	btdbus_set_filter(a, on_call, NULL);
	reply_t r = {0};
	CHECK(call_async(b, a, "Echo", 1000, &r));
	run_until(l, &r.done, 1000);
	CHECK(r.done && !r.error && strcmp(r.text, "echo me") == 0);
out:
	btdbus_close(a);
	btdbus_close(b);
	loop_destroy(l);
}

/* libdbus's reply timeout runs on the loop: an unanswered call ends in NoReply. */
static void test_btdbus_timeout(const char *addr) {
	loop_t *l = loop_create();
	btdbus_t *a = btdbus_open_address(l, addr);
	btdbus_t *b = btdbus_open_address(l, addr);
	CHECK(a && b);
	if (!a || !b) goto out;
	btdbus_set_filter(a, on_call, NULL);
	reply_t r = {0};
	long long start = now_ms();
	CHECK(call_async(b, a, "Silent", 200, &r));
	run_until(l, &r.done, 1000);
	CHECK(r.done && r.error && strcmp(r.text, DBUS_ERROR_NO_REPLY) == 0);
	CHECK(r.at - start >= 150 && r.at - start < 1000);
out:
	btdbus_close(a);
	btdbus_close(b);
	loop_destroy(l);
}

/* The worker's kind: no loop, blocking calls only. */
static void test_btdbus_call_blocking(const char *addr) {
	btdbus_t *w = btdbus_open_address(NULL, addr);
	CHECK(w != NULL);
	if (!w) return;
	char err[128] = "";
	DBusMessage *m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetId");
	DBusMessage *r = btdbus_call_blocking(btdbus_conn(w), m, 1000, err, sizeof err);
	dbus_message_unref(m);
	const char *id = NULL;
	CHECK(r && dbus_message_get_args(r, NULL, DBUS_TYPE_STRING, &id, DBUS_TYPE_INVALID) && id && strlen(id) == 32);
	if (r) dbus_message_unref(r);

	m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "NoSuchMethod");
	r = btdbus_call_blocking(btdbus_conn(w), m, 1000, err, sizeof err);
	dbus_message_unref(m);
	CHECK(r == NULL && strstr(err, DBUS_ERROR_UNKNOWN_METHOD) != NULL);
	if (r) dbus_message_unref(r);
	btdbus_close(w);
}

/* A signal read off the socket during a blocking call is queued inside
 * libdbus: only the wake eventfd gets it dispatched, the socket being empty. */
static void test_btdbus_eventfd_path(const char *addr) {
	loop_t *l = loop_create();
	btdbus_t *a = btdbus_open_address(l, addr);
	btdbus_t *b = btdbus_open_address(l, addr);
	CHECK(a && b);
	if (!a || !b) goto out;
	seen_t s = {0};
	btdbus_set_filter(b, on_ping, &s);
	CHECK(btdbus_match(b, "type='signal',interface='" IFACE "'"));
	bool none = false;
	run_until(l, &none, 50); /* NameAcquired and the like, out of the way */
	s.got = false;

	DBusMessage *m = dbus_message_new_signal(PATH, IFACE, "Ping");
	const char *text = "queued";
	dbus_message_append_args(m, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
	dbus_connection_send(btdbus_conn(a), m, NULL);
	dbus_message_unref(m);
	dbus_connection_flush(btdbus_conn(a));
	int fd = -1;
	dbus_connection_get_unix_fd(btdbus_conn(b), &fd);
	struct pollfd pfd = {.fd = fd, .events = POLLIN};
	CHECK(poll(&pfd, 1, 1000) == 1); /* the signal waits in b's socket */

	char err[128];
	m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "GetId");
	DBusMessage *r = btdbus_call_blocking(btdbus_conn(b), m, 1000, err, sizeof err);
	dbus_message_unref(m);
	CHECK(r != NULL);
	if (r) dbus_message_unref(r);
	CHECK(!s.got);
	pfd.revents = 0;
	CHECK(poll(&pfd, 1, 0) == 0); /* read by the call */
	run_until(l, &s.got, 1000);
	CHECK(s.got && strcmp(s.text, "queued") == 0);
out:
	btdbus_close(a);
	btdbus_close(b);
	loop_destroy(l);
}

typedef struct {
	btdbus_t *b;
	bool gone;
} lost_t;

/* Closes its own connection from inside the filter, as btstack does. */
static DBusHandlerResult on_lost(DBusConnection *c, DBusMessage *m, void *ud) {
	(void)c;
	lost_t *lo = ud;
	if (!dbus_message_is_signal(m, DBUS_INTERFACE_LOCAL, "Disconnected")) return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
	lo->gone = true;
	btdbus_close(lo->b);
	return DBUS_HANDLER_RESULT_HANDLED;
}

/* The bus daemon dies: the filter hears Disconnected, may close the
 * connection there, and the loop is left with nothing ready. */
static void test_btdbus_disconnect(void) {
	char addr[256];
	pid_t pid;
	if (!start_daemon(addr, sizeof addr, &pid)) return;
	loop_t *l = loop_create();
	lost_t lo = {0};
	lo.b = btdbus_open_address(l, addr);
	CHECK(lo.b != NULL);
	if (!lo.b) {
		stop_daemon(pid);
		loop_destroy(l);
		return;
	}
	btdbus_set_filter(lo.b, on_lost, &lo);
	stop_daemon(pid);
	run_until(l, &lo.gone, 1000);
	CHECK(lo.gone);
	CHECK(loop_run_once(l, 50) == 0); /* no fd of the connection is left */
	if (!lo.gone) btdbus_close(lo.b);
	loop_destroy(l);
}

static void test_btdbus_open_fails(void) {
	loop_t *l = loop_create();
	CHECK(btdbus_open_address(l, "unix:path=/nonexistent/r1player-bus") == NULL);
	loop_destroy(l);
}

void run_btdbus_tests(void) {
	RUN(test_btdbus_open_fails);
	char addr[256];
	pid_t pid;
	if (!start_daemon(addr, sizeof addr, &pid)) {
		printf("test_btdbus: skipped (no dbus-daemon)\n");
		return;
	}
	test_count += 6;
	test_btdbus_roundtrip(addr);
	test_btdbus_match_async(addr);
	test_btdbus_method_call(addr);
	test_btdbus_timeout(addr);
	test_btdbus_call_blocking(addr);
	test_btdbus_eventfd_path(addr);
	stop_daemon(pid);
	test_btdbus_disconnect();
}
