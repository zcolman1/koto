/* The clock: the time zone as a fixed offset (POSIX TZ), local time to UTC,
 * and setting the system clock and the hardware RTC (the RTC holds UTC).
 * The host build has no clock to set: it keeps the set time as an offset from
 * time() in memory. */
#ifndef R1_APP_CLOCK_H
#define R1_APP_CLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* POSIX TZ for a fixed offset east of UTC: +60 -> "UTC-01:00", -330 -> "UTC+05:30", 0 -> "UTC0". */
void clock_tz_string(int offset_min, char *out, size_t cap);
/* setenv("TZ") and tzset(). */
void clock_apply_tz(int offset_min);
/* setenv TZ=":<zone>", tzset. */
void clock_apply_zone(const char *zone);
/* Applies clock.zone when zones_valid, else clock.offset_min (logs a bad zone once). */
void clock_apply_saved(void);
/* Points the localtime link ($R1_LOCALTIME, else /usr/data/localtime on the target; nothing on
 * the host without the variable) at <root>/<zone>: a new symlink renamed over it. */
bool clock_link_localtime(const char *zone);
/* "UTC+05:30", "UTC" followed by U+2212 and "08:00", "UTC". */
void clock_offset_label(int offset_min, char *out, size_t cap);
/* "14:32" (h24) or "2:32 PM". */
/* "AM" / "PM", translated: the one source for every 12-hour display. */
const char *clock_ampm(bool pm);
/* "7:05 PM" for hour 0..23 and minute: the translated 12-hour format. */
void clock_format_hm12(int hour24, int minute, char *out, size_t cap);
void clock_format_hm(const struct tm *lt, bool h24, char *out, size_t cap);
/* time(NULL); the host adds the offset clock_set_local stored. */
time_t clock_now(void);
/* Local (TZ) to UTC; sets the system clock and the RTC (host: stores the offset).
 * False for an invalid date, or when the system clock cannot be set. */
bool clock_set_local(int year, int month, int day, int hour, int minute);
/* The system clock was set from outside (ntpdate, from the network): on the R1 nothing to do; the host,
 * whose clock_set_local only stores an offset, drops it, so clock_now is the true time again. */
void clock_set_externally(void);
int clock_days_in_month(int year, int month); /* month 1-12 */

/* The offset localtime() reports now (tm_gmtoff, minutes): call once at start-up, before clock_apply_tz. */
void clock_capture_system_offset(void);
/* clock.offset_min from the prefs; when not set, the offset clock_capture_system_offset saw. */
int clock_pref_offset(void);

/* Spec 4.6: a network set is due (boot-time ms, CLOCK_BOOTTIME: suspends count): last_ms 0, none this run; else 12 h since it. */
bool clock_net_due(uint64_t last_ms, uint64_t now_ms);

#endif
