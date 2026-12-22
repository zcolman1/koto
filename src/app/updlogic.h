/* The updates' rules that need no I/O: versions, the update kept in the prefs, when to look. Pure; unit-tested. */
#ifndef R1_APP_UPDLOGIC_H
#define R1_APP_UPDLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UPD_VERSION_MAX 24 /* "x.y.z", each at most five digits, and room */

/* A release, as its signed update.txt gives it. */
typedef struct {
	char version[UPD_VERSION_MAX]; /* "" none */
	uint64_t size;
	char sha256[65];
} upd_release_t;

/* Whether release (x.y.z) is newer than running, About's version: "0.9.0", or "0.9.0-34-gabc1234" for a build 34
 * commits past it, which is newer than 0.9.0 and older than any later release. A running version that says no x.y.z
 * (a build without tags) is older than any. False when release is not an x.y.z. */
bool upd_newer(const char *release, const char *running);
/* The pref a release is kept in: "<version> <size> <sha256>". False (r cleared) for anything else. */
bool upd_parse(const char *text, upd_release_t *r);
void upd_text(const upd_release_t *r, char *out, size_t cap);
/* Whether to look by itself now: a day after the last look (last, seconds; 0 never), or the clock went back. */
bool upd_check_due(int64_t last, int64_t now);

#endif
