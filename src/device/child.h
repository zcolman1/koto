#ifndef R1_CHILD_H
#define R1_CHILD_H
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* Runs argv[0] (a path) as a child, its stdout and stderr to a pipe, and waits with
 * waitpid(WNOHANG) and 20 ms sleeps against CLOCK_MONOTONIC. At limit_ms the child's
 * process group gets SIGKILL. Start-up or a user action only; never on a timer.
 * Returns the exit status, or -1 with errno when it could not be started, was killed (ECHILD) or timed out (ETIMEDOUT).
 * line (may be NULL): the first line of the output, cut to cap. */
int child_run(const char *const argv[], int limit_ms, char *line, size_t cap);

/* The same, for a child that starts a daemon: stdout and stderr go to /dev/null, so the
 * daemon never holds the pipe. Either way stdin is /dev/null and fds 3 and up are closed. */
int child_run_quiet(const char *const argv[], int limit_ms);

/* Starts bin with argv as a child, which the caller reaps: its pid, or -1 with errno. setup (may be NULL) runs in the
 * child before the exec, with arg: its fds, its session, its priority.
 * Not fork: the kernel refuses that (ENOMEM) when our heap is larger than the RAM it could free, which happens on the
 * R1. Until the exec the child runs in our memory while the calling thread waits, so setup only makes system calls and
 * changes nothing of ours. Signals are blocked meanwhile; the program gets the caller's mask and none of our handlers. */
pid_t child_start(const char *bin, const char *const argv[], void (*setup)(void *arg), void *arg);

/* Starts argv[0] (a path) as a daemon: in a session of its own (which it does not lead), adopted by init, stdin, stdout
 * and stderr /dev/null, fds 3 and up closed, SIGINT and SIGQUIT ignored (the shell that starts it does that). false with
 * errno when it cannot be started: no such program, no memory for it, or more than 24 arguments. */
bool child_detach(const char *const argv[]);

/* For a child before its exec: every fd from low up closed, whatever opened it. Only system calls, as the app has
 * other threads; it reads the list from /proc, so it costs the fds open and not the thousands possible. */
void child_close_from(int low);

/* The limit for mount, umount and the ADB script: $R1_MOUNT_LIMIT_MS, else 10000. */
int child_limit_ms(void);

/* Small helpers the device wrappers share. */
const char *dev_env(const char *name, const char *def); /* $name if set and non-empty, else def */
bool dev_mkdir_p(const char *path);                     /* mkdir -p; true if it exists afterwards */

#endif
