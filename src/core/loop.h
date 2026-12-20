#ifndef R1_CORE_LOOP_H
#define R1_CORE_LOOP_H

#include <stdbool.h>

/* A single-threaded poll(2) dispatcher: fds with callbacks. */
typedef struct loop loop_t;

typedef void (*loop_cb)(int fd, short revents, void *ud);

/* NULL on allocation failure. */
loop_t *loop_create(void);
void loop_destroy(loop_t *l);

/* Watches fd for events (POLLIN etc.). Returns false on allocation failure or
 * if fd is already registered. */
bool loop_add(loop_t *l, int fd, short events, loop_cb cb, void *ud);

/* Stops watching fd. Safe from inside a callback, for any fd; a removed fd is
 * not dispatched later in the same pass. Unknown fds are ignored. */
void loop_remove(loop_t *l, int fd);

/* One poll() of at most timeout_ms (-1 = forever), then calls the callback of
 * every ready fd. Returns the number dispatched: 0 on timeout, -1 on error
 * (including EINTR). */
int loop_run_once(loop_t *l, int timeout_ms);

#endif
