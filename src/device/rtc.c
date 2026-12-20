#include "src/device/rtc.h"
#include <string.h>
#if defined(R1_TARGET)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

void rtc_from_utc(time_t t, struct rtc_time *out) {
	struct tm tm;
	memset(out, 0, sizeof(*out));
	if (!gmtime_r(&t, &tm)) return;
	out->tm_sec = tm.tm_sec;
	out->tm_min = tm.tm_min;
	out->tm_hour = tm.tm_hour;
	out->tm_mday = tm.tm_mday;
	out->tm_mon = tm.tm_mon;
	out->tm_year = tm.tm_year;
	out->tm_wday = tm.tm_wday;
	out->tm_yday = tm.tm_yday;
}

time_t rtc_to_utc(const struct rtc_time *r) {
	if (r->tm_mon < 0 || r->tm_mon > 11 || r->tm_mday < 1 || r->tm_mday > 31 ||
	    r->tm_hour < 0 || r->tm_hour > 23 || r->tm_min < 0 || r->tm_min > 59 ||
	    r->tm_sec < 0 || r->tm_sec > 60)
		return (time_t)-1;
	struct tm tm;
	memset(&tm, 0, sizeof(tm));
	tm.tm_sec = r->tm_sec;
	tm.tm_min = r->tm_min;
	tm.tm_hour = r->tm_hour;
	tm.tm_mday = r->tm_mday;
	tm.tm_mon = r->tm_mon;
	tm.tm_year = r->tm_year;
	return timegm(&tm);
}

#if defined(R1_TARGET)
static int rtc_open(int flags) {
	static const char *const paths[] = {"/dev/rtc0", "/dev/rtc", "/dev/misc/rtc"};
	for (int i = 0; i < 3; i++) {
		int fd = open(paths[i], flags | O_CLOEXEC);
		if (fd >= 0) return fd;
	}
	return -1;
}

bool rtc_read(time_t *utc) {
	int fd = rtc_open(O_RDONLY);
	if (fd < 0) return false;
	struct rtc_time r;
	bool ok = ioctl(fd, RTC_RD_TIME, &r) == 0;
	close(fd);
	if (!ok) return false;
	time_t t = rtc_to_utc(&r);
	if (t == (time_t)-1) return false;
	*utc = t;
	return true;
}

bool rtc_write(time_t utc) {
	int fd = rtc_open(O_RDWR);
	if (fd < 0) return false;
	struct rtc_time r;
	rtc_from_utc(utc, &r);
	bool ok = ioctl(fd, RTC_SET_TIME, &r) == 0;
	close(fd);
	return ok;
}
#else
bool rtc_read(time_t *utc) {
	(void)utc;
	return false;
}
bool rtc_write(time_t utc) {
	(void)utc;
	return false;
}
#endif
