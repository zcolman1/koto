/* The typing rule of a name field (the playlist namer's, Files' Rename): which characters may be typed, how many bytes
 * the field holds, and the name with its surrounding white space trimmed. */
#ifndef R1_UI_NAMEFIELD_H
#define R1_UI_NAMEFIELD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

typedef struct {
	bool (*char_ok)(uint32_t cp); /* a character (a code point) that may be typed */
	size_t max_bytes;             /* the most the field holds (an lv_textarea's max_length counts characters) */
} namefield_rule_t;

/* ta refuses an insert holding a character rule->char_ok refuses, or one that would take it past rule->max_bytes.
 * rule is kept, not copied. */
void namefield_filter(lv_obj_t *ta, const namefield_rule_t *rule);
/* ta's text without its leading and trailing ASCII white space, into out. */
void namefield_trimmed(lv_obj_t *ta, char *out, size_t cap);

#endif
