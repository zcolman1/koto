#include "src/ui/namefield.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* One code point of valid UTF-8 at p (the keyboard inserts one character at a time). */
static uint32_t first_cp(const unsigned char *p) {
	uint32_t cp = p[0];
	int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : 0;
	if (extra) cp &= 0x3Fu >> extra;
	for (int i = 1; i <= extra && p[i]; i++)
		cp = cp << 6 | (p[i] & 0x3Fu);
	return cp;
}

static void on_insert(lv_event_t *e) {
	const namefield_rule_t *rule = lv_event_get_user_data(e);
	lv_obj_t *ta = lv_event_get_current_target_obj(e);
	const char *add = lv_event_get_param(e);
	if (!add || !add[0]) return;
	if ((add[0] == LV_KEY_DEL || add[0] == LV_KEY_BACKSPACE) && !add[1]) return; /* a delete comes through here too */
	for (const unsigned char *p = (const unsigned char *)add; *p;) {
		if (!rule->char_ok(first_cp(p))) {
			lv_textarea_set_insert_replace(ta, "");
			return;
		}
		do p++;
		while ((*p & 0xC0) == 0x80);
	}
	if (strlen(lv_textarea_get_text(ta)) + strlen(add) > rule->max_bytes) lv_textarea_set_insert_replace(ta, "");
}

void namefield_filter(lv_obj_t *ta, const namefield_rule_t *rule) {
	lv_obj_add_event_cb(ta, on_insert, LV_EVENT_INSERT, (void *)rule);
}

void namefield_trimmed(lv_obj_t *ta, char *out, size_t cap) {
	const char *t = lv_textarea_get_text(ta);
	while (*t && isspace((unsigned char)*t))
		t++;
	size_t len = strlen(t);
	while (len && isspace((unsigned char)t[len - 1]))
		len--;
	snprintf(out, cap, "%.*s", (int)len, t);
}
