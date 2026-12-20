/* The string table (lang.h): a binary search over the chosen language's sorted
 * entries (lang_table.h), the plural rules, the month and day names, and the
 * pseudo language, made on first use and cached. */
#include "src/core/lang.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "src/core/lang_table.h"

static const lang_table_t *cur; /* NULL: English, or pseudo */
static bool pseudo;

static const char *pseudo_get(const char *s);

static const lang_entry_t *lookup(const char *key) {
	if (!cur || cur->n == 0) return NULL;
	size_t lo = 0, hi = cur->n;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		int c = strcmp(key, cur->entries[mid].key);
		if (c == 0) return &cur->entries[mid];
		if (c < 0)
			hi = mid;
		else
			lo = mid + 1;
	}
	return NULL;
}

/* The form index n takes under rule (gettext's formulas). Negative counts
 * are taken by their size. */
static int plural_index(lang_plural_t rule, long n) {
	unsigned long m = n < 0 ? 0UL - (unsigned long)n : (unsigned long)n;
	bool few = m % 10 >= 2 && m % 10 <= 4 && (m % 100 < 10 || m % 100 >= 20);
	switch (rule) {
	case LANG_PLURAL_ONE: return 0;
	case LANG_PLURAL_NOT_ONE: return m != 1;
	case LANG_PLURAL_GT_ONE: return m > 1;
	case LANG_PLURAL_SLAVIC: return m % 10 == 1 && m % 100 != 11 ? 0 : few ? 1 : 2;
	case LANG_PLURAL_POLISH: return m == 1 ? 0 : few ? 1 : 2;
	}
	return 0;
}

const char *tr(const char *msgid) {
	if (pseudo) return pseudo_get(msgid);
	const lang_entry_t *e = lookup(msgid);
	return e && e->forms[0] ? e->forms[0] : msgid;
}

const char *trc(const char *ctx, const char *msgid) {
	if (!ctx || !ctx[0]) return tr(msgid);
	if (pseudo) return pseudo_get(msgid);
	if (!cur) return msgid;
	char key[256];
	size_t cl = strlen(ctx), ml = strlen(msgid);
	if (cl + 1 + ml + 1 > sizeof key) return msgid;
	memcpy(key, ctx, cl);
	key[cl] = '\x04';
	memcpy(key + cl + 1, msgid, ml + 1);
	const lang_entry_t *e = lookup(key);
	return e && e->forms[0] ? e->forms[0] : msgid;
}

const char *trn(const char *one, const char *many, long n) {
	const char *english = n == 1 ? one : many;
	if (pseudo) return pseudo_get(english);
	const lang_entry_t *e = lookup(one);
	if (!e) return english;
	const char *form = e->forms[plural_index(cur->plural, n)];
	return form ? form : english;
}

bool lang_set(const char *code) {
	if (!code) return false;
	if (strcmp(code, "en") == 0) {
		cur = NULL;
		pseudo = false;
		return true;
	}
	if (strcmp(code, "pseudo") == 0) {
		cur = NULL;
		pseudo = true;
		return true;
	}
	for (const lang_table_t *const *t = lang_tables; *t; t++) {
		if (strcmp((*t)->code, code) == 0) {
			cur = *t;
			pseudo = false;
			return true;
		}
	}
	return false;
}

const char *lang_code(void) {
	return pseudo ? "pseudo" : cur ? cur->code : "en";
}

/* Each name is its own trc call with literals, so xgettext sees the contexts. */
const char *lang_month(int month0, bool short_form) {
	switch (month0) {
	case 0: return short_form ? trc("month short", "Jan") : trc("month", "January");
	case 1: return short_form ? trc("month short", "Feb") : trc("month", "February");
	case 2: return short_form ? trc("month short", "Mar") : trc("month", "March");
	case 3: return short_form ? trc("month short", "Apr") : trc("month", "April");
	case 4: return short_form ? trc("month short", "May") : trc("month", "May");
	case 5: return short_form ? trc("month short", "Jun") : trc("month", "June");
	case 6: return short_form ? trc("month short", "Jul") : trc("month", "July");
	case 7: return short_form ? trc("month short", "Aug") : trc("month", "August");
	case 8: return short_form ? trc("month short", "Sep") : trc("month", "September");
	case 9: return short_form ? trc("month short", "Oct") : trc("month", "October");
	case 10: return short_form ? trc("month short", "Nov") : trc("month", "November");
	case 11: return short_form ? trc("month short", "Dec") : trc("month", "December");
	}
	return "";
}

/* The month after or before a day number in one phrase ("23 October"): a separate form for languages whose month
 * changes there (genitive in ru/uk/pl). Standalone months use lang_month. */
const char *lang_month_in_date(int month0, bool short_form) {
	switch (month0) {
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 January". */
	case 0:
		if (short_form) return trc("month in date short", "Jan");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 January". */
		return trc("month in date", "January");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 February". */
	case 1:
		if (short_form) return trc("month in date short", "Feb");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 February". */
		return trc("month in date", "February");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 March". */
	case 2:
		if (short_form) return trc("month in date short", "Mar");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 March". */
		return trc("month in date", "March");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 April". */
	case 3:
		if (short_form) return trc("month in date short", "Apr");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 April". */
		return trc("month in date", "April");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 May". */
	case 4:
		if (short_form) return trc("month in date short", "May");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 May". */
		return trc("month in date", "May");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 June". */
	case 5:
		if (short_form) return trc("month in date short", "Jun");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 June". */
		return trc("month in date", "June");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 July". */
	case 6:
		if (short_form) return trc("month in date short", "Jul");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 July". */
		return trc("month in date", "July");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 August". */
	case 7:
		if (short_form) return trc("month in date short", "Aug");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 August". */
		return trc("month in date", "August");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 September". */
	case 8:
		if (short_form) return trc("month in date short", "Sep");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 September". */
		return trc("month in date", "September");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 October". */
	case 9:
		if (short_form) return trc("month in date short", "Oct");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 October". */
		return trc("month in date", "October");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 November". */
	case 10:
		if (short_form) return trc("month in date short", "Nov");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 November". */
		return trc("month in date", "November");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 December". */
	case 11:
		if (short_form) return trc("month in date short", "Dec");
	/* TR: month name after a day number, e.g. genitive in ru/uk/pl: "23 December". */
		return trc("month in date", "December");
	}
	return "";
}

const char *tr_item(const char *name) {
	/* TR: a switch state: the feature is turned off. */
	return strcmp(name, "Off") == 0 ? trc("switch", "Off") : tr(name);
}

const char *tr_item_level(const char *name) {
	/* TR: a level: none, the lowest setting of a choice ("Off / Dim / Normal"). */
	return strcmp(name, "Off") == 0 ? trc("level", "Off") : tr(name);
}

const char *lang_weekday(int wday, bool short_form) {
	switch (wday) {
	case 0: return short_form ? trc("weekday short", "Sun") : trc("weekday", "Sunday");
	case 1: return short_form ? trc("weekday short", "Mon") : trc("weekday", "Monday");
	case 2: return short_form ? trc("weekday short", "Tue") : trc("weekday", "Tuesday");
	case 3: return short_form ? trc("weekday short", "Wed") : trc("weekday", "Wednesday");
	case 4: return short_form ? trc("weekday short", "Thu") : trc("weekday", "Thursday");
	case 5: return short_form ? trc("weekday short", "Fri") : trc("weekday", "Friday");
	case 6: return short_form ? trc("weekday short", "Sat") : trc("weekday", "Saturday");
	}
	return "";
}

/* --- pseudo ----------------------------------------------------------------
 * Letters become accented look-alikes (Latin-1 and Latin Extended-A, two bytes
 * each in UTF-8), the text gets a space and ceil(35 % of its letters) '~', and
 * it is wrapped in « ». Copied as they are: printf conversions (% through the
 * conversion letter, %n$ and %% too), text between { and }, control bytes and
 * every byte >= 0x80 (whole UTF-8 sequences). A string with no letters outside
 * those is returned as it is. */

static const char *const pseudo_map[128] = {
	['a'] = "á", ['e'] = "é", ['i'] = "í", ['o'] = "ó", ['u'] = "ú", ['c'] = "ç", ['n'] = "ñ", ['y'] = "ý",
	['s'] = "š", ['z'] = "ž", ['g'] = "ğ", ['l'] = "ľ", ['r'] = "ř", ['t'] = "ţ", ['d'] = "ď", ['k'] = "ķ",
	['A'] = "Á", ['E'] = "É", ['I'] = "Í", ['O'] = "Ó", ['U'] = "Ú", ['C'] = "Ç", ['N'] = "Ñ", ['Y'] = "Ý",
	['S'] = "Š", ['Z'] = "Ž", ['G'] = "Ğ", ['L'] = "Ľ", ['R'] = "Ř", ['T'] = "Ţ", ['D'] = "Ď", ['K'] = "Ķ",
};

static bool is_letter(unsigned char c) {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* The length of the conversion at p (p[0] == '%'): flags, width, precision,
 * argument number and length modifiers, then the conversion letter. */
static size_t conv_len(const char *p) {
	if (p[1] == '%') return 2;
	size_t i = 1;
	for (; p[i]; i++) {
		unsigned char c = (unsigned char)p[i];
		if ((c >= '0' && c <= '9') || strchr("-+ #'$.*hlLqjzt", c)) continue;
		if (is_letter(c)) return i + 1;
		break;
	}
	return i;
}

/* Walks s, writing the transformed body into out when out is non-NULL.
 * Returns the body's length in bytes; *letters gets the letters it mapped or
 * kept (the ones outside conversions and braces). */
static size_t pseudo_walk(const char *s, char *out, size_t *letters) {
	size_t len = 0, nl = 0;
	for (const char *p = s; *p;) {
		unsigned char c = (unsigned char)*p;
		size_t skip = 0;
		if (c == '%')
			skip = conv_len(p);
		else if (c == '{') {
			const char *close = strchr(p, '}');
			if (close) skip = (size_t)(close - p) + 1;
		}
		if (skip) {
			if (out) memcpy(out + len, p, skip);
			len += skip;
			p += skip;
			continue;
		}
		const char *rep = c < 128 ? pseudo_map[c] : NULL;
		if (is_letter(c)) nl++;
		if (rep) {
			if (out) memcpy(out + len, rep, 2);
			len += 2;
		} else {
			if (out) out[len] = (char)c;
			len++;
		}
		p++;
	}
	*letters = nl;
	return len;
}

/* The cache: open addressing on the English text's content, behind a mutex;
 * entries are never freed (the pointers live as long as the process). */
typedef struct {
	uint32_t hash;
	const char *key; /* a copy of the English */
	const char *val;
} pseudo_slot_t;

static pthread_mutex_t pseudo_lock = PTHREAD_MUTEX_INITIALIZER;
static pseudo_slot_t *pseudo_slots;
static size_t pseudo_cap, pseudo_count; /* cap: a power of two */

static uint32_t fnv1a(const char *s) {
	uint32_t h = 2166136261u;
	for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
	return h;
}

static bool pseudo_grow(void) {
	size_t cap = pseudo_cap ? pseudo_cap * 2 : 1024;
	pseudo_slot_t *slots = calloc(cap, sizeof *slots);
	if (!slots) return false;
	for (size_t i = 0; i < pseudo_cap; i++) {
		if (!pseudo_slots[i].key) continue;
		size_t j = pseudo_slots[i].hash & (cap - 1);
		while (slots[j].key) j = (j + 1) & (cap - 1);
		slots[j] = pseudo_slots[i];
	}
	free(pseudo_slots);
	pseudo_slots = slots;
	pseudo_cap = cap;
	return true;
}

static const char *pseudo_get(const char *s) {
	size_t letters;
	size_t body = pseudo_walk(s, NULL, &letters);
	if (letters == 0) return s;
	uint32_t h = fnv1a(s);
	const char *result = s; /* out of memory: English */
	pthread_mutex_lock(&pseudo_lock);
	if ((pseudo_count + 1) * 2 > pseudo_cap && !pseudo_grow()) goto out;
	size_t j = h & (pseudo_cap - 1);
	for (; pseudo_slots[j].key; j = (j + 1) & (pseudo_cap - 1)) {
		if (pseudo_slots[j].hash == h && strcmp(pseudo_slots[j].key, s) == 0) {
			result = pseudo_slots[j].val;
			goto out;
		}
	}
	size_t klen = strlen(s), pad = (letters * 35 + 99) / 100;
	char *mem = malloc(klen + 1 + 2 + body + 1 + pad + 2 + 1);
	if (!mem) goto out;
	memcpy(mem, s, klen + 1);
	char *v = mem + klen + 1, *w = v;
	memcpy(w, "«", 2);
	w += 2;
	w += pseudo_walk(s, w, &letters);
	*w++ = ' ';
	memset(w, '~', pad);
	w += pad;
	memcpy(w, "»", 3);
	pseudo_slots[j] = (pseudo_slot_t){h, mem, v};
	pseudo_count++;
	result = v;
out:
	pthread_mutex_unlock(&pseudo_lock);
	return result;
}
