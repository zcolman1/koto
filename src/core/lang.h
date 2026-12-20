/* The string table: every piece of text koto shows goes through tr(), so a
 * language is a file of translations (lang/<code>.po, compiled in by
 * tools/lang/po2c.py) and nothing else. English is the key (gettext style).
 *
 * lang_set runs once, in main.c after prefs_load, before the UI starts; it is
 * not safe to switch while other threads look strings up. Lookups are safe
 * from any thread. Every pointer returned lives as long as the process. */
#ifndef R1_CORE_LANG_H
#define R1_CORE_LANG_H

#include <stdbool.h>

/* The translation of msgid, or msgid itself when the language has none. */
const char *tr(const char *msgid) __attribute__((format_arg(1)));
/* tr with a context, for an English word that needs two translations ("May"
 * the month vs. the short month). A NULL or empty ctx is tr. */
const char *trc(const char *ctx, const char *msgid) __attribute__((format_arg(2)));
/* The plural form for n by the language's rule; English is n == 1 ? one : many. */
const char *trn(const char *one, const char *many, long n) __attribute__((format_arg(1), format_arg(2)));
/* A string in a static table, translated where it is shown (tr(table[i])). */
#define TR_MARK(s) (s)

/* "en", "pseudo", or a compiled language's code; false (unknown code): the
 * language stays as it was. */
bool lang_set(const char *code);
/* "en", "pseudo" or the compiled language's code. */
const char *lang_code(void);
/* 0..11: "January" / "Jan"; "" out of range. */
const char *lang_month(int month0, bool short_form);
/* The same names for a month beside a day number ("23 October"): context "month in date" (genitive in ru/uk/pl);
 * English is identical to lang_month. */
const char *lang_month_in_date(int month0, bool short_form);
/* A choice-table entry shown: tr(name), except "Off" (the switch state, one translation wherever it is shown). */
const char *tr_item(const char *name);
/* The same for a table whose "Off" is a level (none): context "level". */
const char *tr_item_level(const char *name);
/* 0 = Sunday: "Sunday" / "Sun"; "" out of range. */
const char *lang_weekday(int wday, bool short_form);

#endif
