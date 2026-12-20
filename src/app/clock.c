#include "src/app/clock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/zones.h"
#include "src/device/rtc.h"

/* The target's time_t is 32 bits: no later year can be set. */
#define CLOCK_YEAR_MAX 2037
static int system_offset_min;
#if defined(R1_HOST) || !defined(R1_TARGET)
static time_t host_skew; /* seconds added to time() */
#endif

void clock_tz_string(int offset_min, char *out, size_t cap) {
	if (offset_min == 0) {
		snprintf(out, cap, "UTC0");
		return;
	}
	int m = offset_min < 0 ? -offset_min : offset_min;
	/* POSIX counts the offset west of UTC: east is a minus. */
	snprintf(out, cap, "UTC%c%02d:%02d", offset_min > 0 ? '-' : '+', m / 60, m % 60);
}

void clock_apply_tz(int offset_min) {
	char tz[32];
	clock_tz_string(offset_min, tz, sizeof tz);
	setenv("TZ", tz, 1);
	tzset();
}

void clock_apply_zone(const char *zone) {
	char tz[80];
	snprintf(tz, sizeof tz, ":%s", zone);
	setenv("TZ", tz, 1);
	tzset();
}

void clock_apply_saved(void) {
	static bool logged;
	const char *z = prefs_get("clock.zone", "");
	if (*z && zones_valid(zones_root(), z)) {
		clock_apply_zone(z);
		return;
	}
	if (*z && !logged) {
		logged = true;
		fprintf(stderr, "clock: zone \"%s\" is not a zone here, using the saved offset\n", z);
	}
	clock_apply_tz(clock_pref_offset());
}

bool clock_link_localtime(const char *zone) {
	const char *link = getenv("R1_LOCALTIME");
#if defined(R1_TARGET)
	if (!link || !*link) link = "/usr/data/localtime";
#else
	if (!link || !*link) return true; /* the host has no link to keep */
#endif
	if (!zones_valid(zones_root(), zone)) return false;
	char target[512], tmp[512];
	if (snprintf(target, sizeof target, "%s/%s", zones_root(), zone) >= (int)sizeof target ||
	    snprintf(tmp, sizeof tmp, "%s.new", link) >= (int)sizeof tmp)
		return false;
	unlink(tmp);
	if (symlink(target, tmp) != 0) return false;
	if (rename(tmp, link) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

void clock_offset_label(int offset_min, char *out, size_t cap) {
	if (offset_min == 0) {
		snprintf(out, cap, "UTC");
		return;
	}
	int m = offset_min < 0 ? -offset_min : offset_min;
	snprintf(out, cap, "UTC%s%02d:%02d", offset_min > 0 ? "+" : "\xe2\x88\x92", m / 60, m % 60);
}

const char *clock_ampm(bool pm) { return pm ? tr("PM") : tr("AM"); }

void clock_format_hm12(int hour24, int minute, char *out, size_t cap) {
	int h = hour24 % 12;
	/* TR: 12-hour time: hour, minutes, AM/PM: "7:05 PM" - reorder for languages that put AM/PM first. */
	snprintf(out, cap, tr("%1$d:%2$02d %3$s"), h ? h : 12, minute, clock_ampm(hour24 >= 12));
}

void clock_format_hm(const struct tm *lt, bool h24, char *out, size_t cap) {
	if (h24) {
		snprintf(out, cap, "%02d:%02d", lt->tm_hour, lt->tm_min);
		return;
	}
	clock_format_hm12(lt->tm_hour, lt->tm_min, out, cap);
}

int clock_days_in_month(int year, int month) {
	static const int days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	if (month < 1 || month > 12) return 0;
	bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
	return days[month - 1] + (month == 2 && leap);
}

time_t clock_now(void) {
	time_t t = time(NULL);
#if !defined(R1_TARGET)
	t += host_skew;
#endif
	return t;
}

bool clock_set_local(int year, int month, int day, int hour, int minute) {
	if (year < 1970 || year > CLOCK_YEAR_MAX || month < 1 || month > 12 || day < 1 || day > clock_days_in_month(year, month) ||
	    hour < 0 || hour > 23 || minute < 0 || minute > 59)
		return false;
	struct tm tm;
	memset(&tm, 0, sizeof tm);
	tm.tm_year = year - 1900;
	tm.tm_mon = month - 1;
	tm.tm_mday = day;
	tm.tm_hour = hour;
	tm.tm_min = minute;
	tm.tm_isdst = -1;
	time_t utc = mktime(&tm);
	if (utc == (time_t)-1) return false;
#if defined(R1_TARGET)
	struct timeval tv = {.tv_sec = utc};
	if (settimeofday(&tv, NULL) != 0) return false;
	if (!rtc_write(utc)) fprintf(stderr, "clock: cannot write the RTC\n");
	return true;
#else
	host_skew = utc - time(NULL); /* the unit tests build without R1_HOST */
	return true;
#endif
}

void clock_set_externally(void) {
#if !defined(R1_TARGET)
	host_skew = 0;
#endif
}

void clock_capture_system_offset(void) {
	time_t t = time(NULL);
	struct tm lt;
	system_offset_min = localtime_r(&t, &lt) ? (int)(lt.tm_gmtoff / 60) : 0;
}

int clock_pref_offset(void) {
	const char *v = prefs_get("clock.offset_min", NULL);
	if (!v || !*v) return system_offset_min;
	char *end;
	long n = strtol(v, &end, 10);
	if (*end || n < -12 * 60 || n > 14 * 60) return system_offset_min;
	return (int)n;
}

#define CLOCK_NET_EVERY_MS (12ull * 60 * 60 * 1000)

bool clock_net_due(uint64_t last_ms, uint64_t now_ms) {
	return last_ms == 0 || (now_ms >= last_ms && now_ms - last_ms >= CLOCK_NET_EVERY_MS);
}
