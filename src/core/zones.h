/* The zone database: the regions, the zones under a region, their names as shown, and a zone's
 * offset at a time. root is the zoneinfo directory ($R1_ZONEINFO, else /usr/share/zoneinfo). */
#ifndef R1_CORE_ZONES_H
#define R1_CORE_ZONES_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

/* The zone database under root ($R1_ZONEINFO, else /usr/share/zoneinfo). */
const char *zones_root(void);
/* The regions present, in this order: Africa, America, Antarctica, Arctic, Asia, Atlantic,
 * Australia, Europe, Indian, Pacific; then "UTC" when that file is a zone. Others (US/, posix/,
 * right/, Etc/, legacy names) are not listed (ruling R4), nor is a region with no zones in zones_list. Returns the count, at most cap. */
size_t zones_regions(const char *root, char (*out)[16], size_t cap);
/* The zones under region, every depth, as "Region/Sub/City" names (malloc'd array of malloc'd
 * strings, sorted by zones_shown), TZif files named in the root's zone.tab or zone1970.tab (every
 * TZif file when neither exists); directories followed only when
 * real. NULL with *n 0 on failure. */
char **zones_list(const char *root, const char *region, size_t *n);
void zones_free(char **v, size_t n);
/* "Australia/Lord_Howe" -> "Lord Howe"; "America/Argentina/Buenos_Aires" -> "Argentina / Buenos Aires". */
void zones_shown(const char *zone, char *out, size_t cap);
/* A name with no "..", no leading '/', under 64 bytes, naming a TZif file under root (listed or not). */
bool zones_valid(const char *root, const char *zone);
/* The zone's offset east of UTC at t, in minutes (TZ set and restored around localtime_r; the UI
 * thread only). */
bool zones_offset(const char *zone, time_t t, int *offset_min);

#endif
