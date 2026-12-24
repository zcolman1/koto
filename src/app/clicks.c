#include "src/app/clicks.h"

void clicks_press(clicks_t *c, uint64_t now) {
	c->clicks++;
	c->due = now + CLICKS_WINDOW_MS;
}

uint64_t clicks_deadline(const clicks_t *c) {
	return c->clicks > 0 ? c->due : UINT64_MAX;
}

int clicks_take(clicks_t *c, uint64_t now) {
	if (c->clicks == 0 || now < c->due)
		return 0;
	int n = c->clicks;
	clicks_cancel(c);
	return n < 3 ? n : 3;
}

void clicks_cancel(clicks_t *c) {
	c->clicks = 0;
	c->due = 0;
}
