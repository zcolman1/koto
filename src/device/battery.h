#ifndef R1_BATTERY_H
#define R1_BATTERY_H
#include <stdbool.h>

/* Read under $R1_POWER_SUPPLY, else /sys/class/power_supply. */
typedef struct {
	int capacity;  /* 0-100, -1 unknown */
	bool charging; /* the battery's status is "Charging" */
	bool external; /* a supply of type USB or Mains reads online 1 */
	int voltage_mv; /* the battery's voltage_now (CW2015, in uV), in mV; -1 unknown */
} battery_t;

/* False when nothing could be read (capacity -1). */
bool battery_read(battery_t *out);

#endif
