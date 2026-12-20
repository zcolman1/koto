/* A compiled language: what tools/lang/po2c.py writes from lang/<code>.po
 * (build/gen/lang/<code>.c), and the list of them (build/gen/lang/lang_all.c).
 * Only lang.c reads these. */
#ifndef R1_CORE_LANG_TABLE_H
#define R1_CORE_LANG_TABLE_H

#include <stddef.h>

/* The plural rules po2c knows, from the PO's Plural-Forms header:
 * ONE       1 form            (ja, ko, zh, th)
 * NOT_ONE   n != 1            (en, es, de, it, pt-PT)
 * GT_ONE    n > 1             (fr, pt-BR)
 * SLAVIC    1 / 2-4 / many    (ru, uk)
 * POLISH    1 / 2-4 / many    (pl; 21, 31... are "many") */
typedef enum { LANG_PLURAL_ONE, LANG_PLURAL_NOT_ONE, LANG_PLURAL_GT_ONE, LANG_PLURAL_SLAVIC, LANG_PLURAL_POLISH } lang_plural_t;

/* key = msgid, or ctx "\x04" msgid (gettext's); forms[0] is the translation (the
 * first plural form), unused forms NULL. */
typedef struct {
	const char *key;
	const char *forms[3];
} lang_entry_t;

/* entries are sorted by key in strcmp order (n of them; entries NULL when n is 0). */
typedef struct {
	const char *code, *name;
	lang_plural_t plural;
	size_t n;
	const lang_entry_t *entries;
} lang_table_t;

/* NULL-terminated; defined in the generated lang_all.c. */
extern const lang_table_t *const lang_tables[];

#endif
