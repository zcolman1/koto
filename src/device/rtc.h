#ifndef R1_RTC_H
#define R1_RTC_H
#include <linux/rtc.h>
#include <stdbool.h>
#include <time.h>

void rtc_from_utc(time_t t, struct rtc_time *out);
time_t rtc_to_utc(const struct rtc_time *r); /* -1 when out of range */
/* /dev/rtc0, /dev/rtc, /dev/misc/rtc; the host build returns false. */
bool rtc_read(time_t *utc);
bool rtc_write(time_t utc);

#endif
