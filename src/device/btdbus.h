#ifndef R1_DEVICE_BTDBUS_H
#define R1_DEVICE_BTDBUS_H

#include "src/core/loop.h"

#include <dbus/dbus.h>
#include <stdbool.h>
#include <stddef.h>

/* libdbus in the app loop: a private bus connection whose watches are loop
 * fds and whose timeouts are timerfds on the loop, so nothing polls. Calls are
 * on the app thread except where noted. */
typedef struct btdbus btdbus_t;

/* The system bus; watches and timeouts on the loop. NULL on failure. With a
 * NULL loop the connection is for btdbus_call_blocking only (the worker's):
 * then it may be opened, used and closed on the worker thread, and what else
 * arrives on it is dispatched (and dropped) after each call. Objects (an
 * agent, a player) are served on a loop connection only. */
btdbus_t *btdbus_open_system(loop_t *loop);
/* Tests: a private bus at address. */
btdbus_t *btdbus_open_address(loop_t *loop, const char *address);
/* From inside the filter the close is finished once the dispatch is over.
 * NULL is ignored. */
void btdbus_close(btdbus_t *b);
DBusConnection *btdbus_conn(btdbus_t *b);

/* AddMatch. Waits for the bus daemon's reply (1 s at most), so a signal sent
 * after it returns true is delivered. */
bool btdbus_match(btdbus_t *b, const char *rule);

/* The same for n rules without waiting (the app's thread): done is called once from the loop, with
 * true when every rule is in, or false at the first one refused or unanswered for 1 s; never from
 * inside this call, and not at all after btdbus_close. The bus takes a connection's messages in
 * order, so what is called after this returns is already covered by the rules. One at a time.
 * False, with no done to come, when they cannot be sent. */
bool btdbus_match_async(btdbus_t *b, const char *const *rules, int n, void (*done)(bool ok, void *ud), void *ud);

/* Signals and incoming method calls are dispatched to the filter during the
 * loop's dispatch. fn NULL: none (method calls get UnknownMethod). */
void btdbus_set_filter(btdbus_t *b, DBusHandlerResult (*fn)(DBusConnection *, DBusMessage *, void *), void *ud);

/* A blocking call with a timeout, for the worker thread only (a second
 * connection the worker owns). The reply (unref it), or NULL with the error's
 * name and message in err. */
DBusMessage *btdbus_call_blocking(DBusConnection *c, DBusMessage *m, int timeout_ms, char *err, size_t errcap);

#endif
