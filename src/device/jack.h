#ifndef R1_JACK_H
#define R1_JACK_H
#include "src/device/uevent.h"
#include <stdbool.h>

/* Read under $R1_SWITCH, else /sys/class/switch. 1 when headset/state or
 * balance/state reads 1, 0 when one exists and none does, -1 when neither exists. */
int jack_state(void);
/* True when m is a switch uevent for headset or balance. */
bool jack_uevent(const uevent_msg_t *m);

#endif
