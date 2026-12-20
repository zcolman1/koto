#include "src/app/btdacvol.h"

#define RAW_MAX 127
#define RAW_STEPS 16

void btdacvol_connected(btdacvol_t *v, int raw) {
	v->raw = raw < 0 ? 64 : raw > RAW_MAX ? RAW_MAX : raw;
}

void btdacvol_sender(btdacvol_t *v, int raw) {
	v->raw = raw < 0 ? 0 : raw > RAW_MAX ? RAW_MAX : raw;
}

int btdacvol_step(btdacvol_t *v, int dir) {
	int step = (v->raw * RAW_STEPS + 63) / RAW_MAX + (dir < 0 ? -1 : 1);
	if (step < 0)
		step = 0;
	if (step > RAW_STEPS)
		step = RAW_STEPS;
	v->raw = (step * RAW_MAX + RAW_STEPS / 2) / RAW_STEPS;
	return v->raw;
}
