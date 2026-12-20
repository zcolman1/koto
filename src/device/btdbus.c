#include "src/device/btdbus.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define MATCH_TIMEOUT_MS 1000
#define MATCHES 8 /* the most rules one btdbus_match_async takes */

/* A libdbus timeout and the timerfd that runs it on the loop. */
typedef struct {
	DBusTimeout *t;
	int fd;
} btimer_t;

struct btdbus {
	loop_t *loop; /* NULL: blocking calls only */
	DBusConnection *conn;
	int wake; /* eventfd, kicked when messages wait to be dispatched; -1 without a loop */
	/* libdbus may give one fd two watches (read and write): the loop watches
	 * each fd once, for the union of its enabled watches. */
	DBusWatch **watches;
	int nwatches, capwatches;
	btimer_t *timers;
	int ntimers, captimers;
	DBusHandlerResult (*filter)(DBusConnection *, DBusMessage *, void *);
	void *filter_ud;
	bool filter_added;
	int dispatching;	/* depth of dispatch() */
	bool close_pending; /* btdbus_close from inside the filter: done when dispatch() ends */
	/* btdbus_match_async's calls still to be answered. */
	DBusPendingCall *matches[MATCHES];
	int nmatches, matches_left;
	void (*matched)(bool ok, void *ud);
	void *matched_ud;
};

/* The DBusConnection's btdbus_t, for btdbus_call_blocking. Allocated once and
 * kept, so the worker reads it without a lock. */
static dbus_int32_t slot = -1;
static pthread_once_t slot_once = PTHREAD_ONCE_INIT;

static void alloc_slot(void) {
	if (!dbus_connection_allocate_data_slot(&slot)) slot = -1;
}

static void kick(int fd) {
	uint64_t one = 1;
	if (write(fd, &one, sizeof one) < 0) {} /* already readable when it fails */
}

static void destroy(btdbus_t *b);

/* Runs the filter on what is queued. b may be gone afterwards (closed from
 * inside the filter): callers return straight after. */
static void dispatch(btdbus_t *b) {
	b->dispatching++;
	while (!b->close_pending && dbus_connection_dispatch(b->conn) == DBUS_DISPATCH_DATA_REMAINS) {}
	if (--b->dispatching == 0 && b->close_pending) destroy(b);
}

/* --- watches ---------------------------------------------------------------- */

static int find_watch(const btdbus_t *b, const DBusWatch *w) {
	for (int i = 0; i < b->nwatches; i++) {
		if (b->watches[i] == w) return i;
	}
	return -1;
}

static void on_watch_fd(int fd, short revents, void *ud);

static void refresh_fd(btdbus_t *b, int fd) {
	short events = 0;
	for (int i = 0; i < b->nwatches; i++) {
		DBusWatch *w = b->watches[i];
		if (dbus_watch_get_unix_fd(w) != fd || !dbus_watch_get_enabled(w)) continue;
		unsigned f = dbus_watch_get_flags(w);
		if (f & DBUS_WATCH_READABLE) events |= POLLIN;
		if (f & DBUS_WATCH_WRITABLE) events |= POLLOUT;
	}
	loop_remove(b->loop, fd);
	if (events && !loop_add(b->loop, fd, events, on_watch_fd, b)) {
		fprintf(stderr, "btdbus: cannot watch fd %d\n", fd);
	}
}

static dbus_bool_t add_watch(DBusWatch *w, void *data) {
	btdbus_t *b = data;
	if (b->nwatches == b->capwatches) {
		int cap = b->capwatches ? b->capwatches * 2 : 4;
		DBusWatch **ws = realloc(b->watches, (size_t)cap * sizeof *ws);
		if (!ws) return FALSE;
		b->watches = ws;
		b->capwatches = cap;
	}
	b->watches[b->nwatches++] = w;
	refresh_fd(b, dbus_watch_get_unix_fd(w));
	return TRUE;
}

static void remove_watch(DBusWatch *w, void *data) {
	btdbus_t *b = data;
	int i = find_watch(b, w);
	if (i < 0) return;
	b->watches[i] = b->watches[--b->nwatches];
	refresh_fd(b, dbus_watch_get_unix_fd(w));
}

static void toggle_watch(DBusWatch *w, void *data) {
	refresh_fd(data, dbus_watch_get_unix_fd(w));
}

static void on_watch_fd(int fd, short revents, void *ud) {
	btdbus_t *b = ud;
	unsigned got = 0;
	if (revents & POLLIN) got |= DBUS_WATCH_READABLE;
	if (revents & POLLOUT) got |= DBUS_WATCH_WRITABLE;
	if (revents & (POLLERR | POLLNVAL)) got |= DBUS_WATCH_ERROR;
	if (revents & POLLHUP) got |= DBUS_WATCH_HANGUP;
	/* Handling one watch may remove the others: take them first, and check
	 * each is still there before handling it. */
	DBusWatch *ready[4];
	int n = 0;
	for (int i = 0; i < b->nwatches && n < 4; i++) {
		DBusWatch *w = b->watches[i];
		if (dbus_watch_get_unix_fd(w) == fd && dbus_watch_get_enabled(w)) ready[n++] = w;
	}
	for (int i = 0; i < n; i++) {
		if (find_watch(b, ready[i]) < 0) continue;
		/* Errors and hang-ups go to every watch, asked for or not. */
		unsigned want = dbus_watch_get_flags(ready[i]) | DBUS_WATCH_ERROR | DBUS_WATCH_HANGUP;
		if (got & want) dbus_watch_handle(ready[i], got & want);
	}
	dispatch(b);
}

/* --- timeouts --------------------------------------------------------------- */

static int find_timer(const btdbus_t *b, const DBusTimeout *t) {
	for (int i = 0; i < b->ntimers; i++) {
		if (b->timers[i].t == t) return i;
	}
	return -1;
}

/* libdbus timeouts repeat at their interval while enabled. */
static bool arm(int fd, DBusTimeout *t) {
	struct itimerspec its = {0};
	if (dbus_timeout_get_enabled(t)) {
		int ms = dbus_timeout_get_interval(t);
		if (ms < 1) ms = 1;
		its.it_value = (struct timespec){.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000};
		its.it_interval = its.it_value;
	}
	return timerfd_settime(fd, 0, &its, NULL) == 0;
}

static void on_timer_fd(int fd, short revents, void *ud) {
	(void)revents;
	btdbus_t *b = ud;
	uint64_t n;
	if (read(fd, &n, sizeof n) != (ssize_t)sizeof n) return;
	for (int i = 0; i < b->ntimers; i++) {
		if (b->timers[i].fd != fd) continue;
		dbus_timeout_handle(b->timers[i].t); /* may remove it */
		dispatch(b);
		return;
	}
}

static dbus_bool_t add_timeout(DBusTimeout *t, void *data) {
	btdbus_t *b = data;
	if (b->ntimers == b->captimers) {
		int cap = b->captimers ? b->captimers * 2 : 4;
		btimer_t *ts = realloc(b->timers, (size_t)cap * sizeof *ts);
		if (!ts) return FALSE;
		b->timers = ts;
		b->captimers = cap;
	}
	int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
	if (fd < 0) return FALSE;
	if (!arm(fd, t) || !loop_add(b->loop, fd, POLLIN, on_timer_fd, b)) {
		close(fd);
		return FALSE;
	}
	b->timers[b->ntimers++] = (btimer_t){.t = t, .fd = fd};
	return TRUE;
}

static void remove_timeout(DBusTimeout *t, void *data) {
	btdbus_t *b = data;
	int i = find_timer(b, t);
	if (i < 0) return;
	loop_remove(b->loop, b->timers[i].fd);
	close(b->timers[i].fd);
	b->timers[i] = b->timers[--b->ntimers];
}

/* Enabling restarts the interval from now. */
static void toggle_timeout(DBusTimeout *t, void *data) {
	btdbus_t *b = data;
	int i = find_timer(b, t);
	if (i >= 0) arm(b->timers[i].fd, t);
}

/* --- the connection --------------------------------------------------------- */

/* libdbus must not dispatch from here: the loop does, through the eventfd. */
static void on_status(DBusConnection *c, DBusDispatchStatus s, void *data) {
	(void)c;
	btdbus_t *b = data;
	if (s == DBUS_DISPATCH_DATA_REMAINS) kick(b->wake);
}

static void on_wake(int fd, short revents, void *ud) {
	(void)revents;
	uint64_t n;
	if (read(fd, &n, sizeof n) < 0) {} /* drain so it is no longer ready */
	dispatch(ud);
}

static DBusHandlerResult on_filter(DBusConnection *c, DBusMessage *m, void *data) {
	btdbus_t *b = data;
	return b->filter ? b->filter(c, m, b->filter_ud) : DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

/* Takes conn (private, registered on its bus); closes it on failure. */
static btdbus_t *attach(loop_t *loop, DBusConnection *conn) {
	btdbus_t *b = calloc(1, sizeof *b);
	if (!b) {
		dbus_connection_close(conn);
		dbus_connection_unref(conn);
		return NULL;
	}
	b->loop = loop;
	b->conn = conn;
	b->wake = -1;
	dbus_connection_set_exit_on_disconnect(conn, FALSE);
	/* Children (the daemons we start) must not inherit the bus socket. */
	int fd;
	if (dbus_connection_get_unix_fd(conn, &fd)) fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
	pthread_once(&slot_once, alloc_slot);
	if (slot < 0 || !dbus_connection_set_data(conn, slot, b, NULL)) goto fail;
	if (!dbus_connection_add_filter(conn, on_filter, b, NULL)) goto fail;
	b->filter_added = true;
	if (!loop) return b;
	b->wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
	if (b->wake < 0 || !loop_add(loop, b->wake, POLLIN, on_wake, b)) goto fail;
	if (!dbus_connection_set_watch_functions(conn, add_watch, remove_watch, toggle_watch, b, NULL)) goto fail;
	if (!dbus_connection_set_timeout_functions(conn, add_timeout, remove_timeout, toggle_timeout, b, NULL)) goto fail;
	dbus_connection_set_dispatch_status_function(conn, on_status, b, NULL);
	/* Hello's reply may have brought NameAcquired with it. */
	if (dbus_connection_get_dispatch_status(conn) == DBUS_DISPATCH_DATA_REMAINS) kick(b->wake);
	return b;
fail:
	fprintf(stderr, "btdbus: cannot attach the connection\n");
	btdbus_close(b);
	return NULL;
}

static void report(const char *what, DBusError *e) {
	fprintf(stderr, "btdbus: %s: %s\n", what, dbus_error_is_set(e) ? e->message : "failed");
	dbus_error_free(e);
}

btdbus_t *btdbus_open_system(loop_t *loop) {
	dbus_threads_init_default(); /* the worker has a connection too */
	DBusError e;
	dbus_error_init(&e);
	DBusConnection *c = dbus_bus_get_private(DBUS_BUS_SYSTEM, &e);
	if (!c) {
		report("system bus", &e);
		return NULL;
	}
	return attach(loop, c);
}

btdbus_t *btdbus_open_address(loop_t *loop, const char *address) {
	dbus_threads_init_default();
	DBusError e;
	dbus_error_init(&e);
	DBusConnection *c = dbus_connection_open_private(address, &e);
	if (!c) {
		report(address, &e);
		return NULL;
	}
	if (!dbus_bus_register(c, &e)) {
		report(address, &e);
		dbus_connection_close(c);
		dbus_connection_unref(c);
		return NULL;
	}
	return attach(loop, c);
}

void btdbus_close(btdbus_t *b) {
	if (!b) return;
	if (b->dispatching) {
		b->close_pending = true; /* from inside the filter: dispatch() finishes it */
		return;
	}
	destroy(b);
}

static void drop_matches(btdbus_t *b);

static void destroy(btdbus_t *b) {
	DBusConnection *c = b->conn;
	drop_matches(b);
	dbus_connection_set_dispatch_status_function(c, NULL, NULL, NULL);
	dbus_connection_close(c);
	if (b->loop) {
		/* Removes what is left through remove_watch and remove_timeout. */
		dbus_connection_set_watch_functions(c, NULL, NULL, NULL, NULL, NULL);
		dbus_connection_set_timeout_functions(c, NULL, NULL, NULL, NULL, NULL);
	}
	if (b->filter_added) dbus_connection_remove_filter(c, on_filter, b);
	if (slot >= 0) dbus_connection_set_data(c, slot, NULL, NULL);
	dbus_connection_unref(c);
	for (int i = 0; i < b->ntimers; i++) {
		loop_remove(b->loop, b->timers[i].fd);
		close(b->timers[i].fd);
	}
	if (b->wake >= 0) {
		loop_remove(b->loop, b->wake);
		close(b->wake);
	}
	free(b->watches);
	free(b->timers);
	free(b);
}

DBusConnection *btdbus_conn(btdbus_t *b) {
	return b->conn;
}

DBusMessage *btdbus_call_blocking(DBusConnection *c, DBusMessage *m, int timeout_ms, char *err, size_t errcap) {
	DBusError e;
	dbus_error_init(&e);
	DBusMessage *r = dbus_connection_send_with_reply_and_block(c, m, timeout_ms, &e);
	/* A loopless connection is dispatched only here: what came in meanwhile
	 * (stray calls, late replies, signals) goes now, so nothing piles up. */
	btdbus_t *b = slot >= 0 ? dbus_connection_get_data(c, slot) : NULL;
	if (b && !b->loop) dispatch(b);
	if (!r) {
		if (err && errcap) {
			snprintf(err, errcap, "%s: %s", dbus_error_is_set(&e) ? e.name : DBUS_ERROR_FAILED,
					 dbus_error_is_set(&e) ? e.message : "no reply");
		}
		dbus_error_free(&e);
	}
	return r;
}

bool btdbus_match(btdbus_t *b, const char *rule) {
	DBusMessage *m = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "AddMatch");
	if (!m) return false;
	DBusMessage *r = NULL;
	char err[256];
	if (dbus_message_append_args(m, DBUS_TYPE_STRING, &rule, DBUS_TYPE_INVALID)) {
		r = btdbus_call_blocking(b->conn, m, MATCH_TIMEOUT_MS, err, sizeof err);
		if (!r) fprintf(stderr, "btdbus: AddMatch %s: %s\n", rule, err);
	}
	dbus_message_unref(m);
	if (!r) return false;
	dbus_message_unref(r);
	return true;
}

/* Forgets what btdbus_match_async waits for: a cancelled call is never notified. */
static void drop_matches(btdbus_t *b) {
	for (int i = 0; i < b->nmatches; i++) {
		if (!dbus_pending_call_get_completed(b->matches[i])) dbus_pending_call_cancel(b->matches[i]);
		dbus_pending_call_unref(b->matches[i]);
	}
	b->nmatches = b->matches_left = 0;
}

static void on_match_reply(DBusPendingCall *p, void *ud) {
	btdbus_t *b = ud;
	DBusMessage *r = dbus_pending_call_steal_reply(p);
	bool ok = r && dbus_message_get_type(r) == DBUS_MESSAGE_TYPE_METHOD_RETURN;
	if (!ok) fprintf(stderr, "btdbus: AddMatch: %s\n", r ? dbus_message_get_error_name(r) : "no reply");
	if (r) dbus_message_unref(r);
	if (ok && --b->matches_left > 0) return;
	drop_matches(b); /* p too: libdbus holds it until this returns */
	b->matched(ok, b->matched_ud); /* may close b: finished once the dispatch is over */
}

bool btdbus_match_async(btdbus_t *b, const char *const *rules, int n, void (*done)(bool ok, void *ud), void *ud) {
	if (n < 1 || n > MATCHES || b->nmatches) return false;
	b->matched = done;
	b->matched_ud = ud;
	for (int i = 0; i < n; i++) {
		DBusMessage *m =
			dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS, DBUS_INTERFACE_DBUS, "AddMatch");
		DBusPendingCall *p = NULL;
		bool sent = m && dbus_message_append_args(m, DBUS_TYPE_STRING, &rules[i], DBUS_TYPE_INVALID) &&
					dbus_connection_send_with_reply(b->conn, m, &p, MATCH_TIMEOUT_MS) && p;
		if (m) dbus_message_unref(m);
		if (sent) b->matches[b->nmatches++] = p;
		if (!sent || !dbus_pending_call_set_notify(p, on_match_reply, b, NULL)) {
			drop_matches(b);
			return false;
		}
	}
	b->matches_left = n;
	return true;
}

void btdbus_set_filter(btdbus_t *b, DBusHandlerResult (*fn)(DBusConnection *, DBusMessage *, void *), void *ud) {
	b->filter = fn;
	b->filter_ud = ud;
}
