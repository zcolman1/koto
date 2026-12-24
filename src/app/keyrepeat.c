#include "src/app/keyrepeat.h"

void keyrepeat_press(keyrepeat_t *r, key_action_t key, key_action_t a, uint64_t now) {
	if (a == KEY_ACT_VOL_UP || a == KEY_ACT_VOL_DOWN) {
		r->key = key;
		r->action = a;
		r->next_at = now + KEYREPEAT_DELAY_MS;
	} else {
		keyrepeat_stop(r);
	}
}

void keyrepeat_release(keyrepeat_t *r, key_action_t key) {
	if (r->key == key) keyrepeat_stop(r);
}

void keyrepeat_stop(keyrepeat_t *r) {
	r->key = r->action = KEY_ACT_NONE;
	r->next_at = 0;
}

uint64_t keyrepeat_deadline(const keyrepeat_t *r) {
	return r->action == KEY_ACT_NONE ? UINT64_MAX : r->next_at;
}

key_action_t keyrepeat_take(keyrepeat_t *r, uint64_t now) {
	if (r->action == KEY_ACT_NONE || now < r->next_at) return KEY_ACT_NONE;
	r->next_at += KEYREPEAT_EVERY_MS;
	if (r->next_at <= now) r->next_at = now + KEYREPEAT_EVERY_MS;
	return r->action;
}
