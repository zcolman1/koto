#include "src/app/clicks.h"

void clicks_press(clicks_t *c, uint64_t now) {
	c->clicks++;
	c->due = now + CLICKS_WINDOW_MS;
}

uint64_t clicks_deadline(const clicks_t *c) {
	return c->clicks > 0 ? c->due : UINT64_MAX;
}

key_action_t clicks_take(clicks_t *c, uint64_t now) {
	if (c->clicks == 0 || now < c->due)
		return KEY_ACT_NONE;
	int n = c->clicks;
	clicks_cancel(c);
	if (n == 1)
		return KEY_ACT_PLAYPAUSE;
	return n == 2 ? KEY_ACT_NEXT : KEY_ACT_PREV;
}

void clicks_cancel(clicks_t *c) {
	c->clicks = 0;
	c->due = 0;
}
