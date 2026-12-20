/* The log's size cap within a run (koto.sh rotates it only at a start, and a boot can last weeks). */
#ifndef R1_CORE_LOGCAP_H
#define R1_CORE_LOGCAP_H

#include <stdbool.h>

/* When stdout is a regular file over cap bytes: it is renamed to <its name>.1 (replacing that) and
 * stdout, and stderr if it is the same file, are reopened on a fresh file of the old name with
 * O_APPEND (koto.sh's >> and deploy.sh's > both keep working). A file that cannot be renamed or
 * reopened (deleted, a read-only or full /data) is emptied in place instead. A terminal, a pipe
 * or /dev/null is left alone. True when it rotated or emptied the log. */
bool log_cap(long cap);

#endif
