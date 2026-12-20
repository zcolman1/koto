#include "src/ui/cptiles.h"

#include <stdio.h>
#include <string.h>

const char *const cpt_names[CPT_COUNT] = {"dark", "bt", "wifi", "sleep", "eq", "night", "shuffle", "repeat",
	"locknow", "lockon", "keys", "timeout", "standby", "rg", "highgain", "usbdac", "btdac", "localsend", "rescan",
	"ambient", "chargelimit"};

static bool has(const cpt_order_t *o, cpt_id_t id) {
	for (int i = 0; i < o->n; i++)
		if (o->ids[i] == id) return true;
	return false;
}

void cpt_parse(const char *pref, int cap, cpt_order_t *out) {
	out->n = 0;
	if (cap > CPT_COUNT) cap = CPT_COUNT;
	for (const char *p = pref ? pref : ""; *p && out->n < cap;) {
		size_t len = strcspn(p, ",");
		for (int i = 0; i < CPT_COUNT; i++)
			if (strlen(cpt_names[i]) == len && strncmp(p, cpt_names[i], len) == 0 && !has(out, (cpt_id_t)i)) {
				out->ids[out->n++] = (cpt_id_t)i;
				break;
			}
		p += len + (p[len] == ',');
	}
	if (out->n == 0) /* nothing usable: the six of 6c */
		for (cpt_id_t i = CPT_DARK; i <= CPT_NIGHT && out->n < cap; i++) out->ids[out->n++] = i;
}

void cpt_format(const cpt_order_t *o, char *buf, size_t n) {
	if (!n) return;
	size_t at = 0;
	buf[0] = 0;
	for (int i = 0; i < o->n && at < n; i++) {
		int w = snprintf(buf + at, n - at, "%s%s", i ? "," : "", cpt_names[o->ids[i]]);
		if (w < 0) break;
		at += (size_t)w;
	}
}

bool cpt_enable(cpt_order_t *o, cpt_id_t id, int cap) {
	if (id < 0 || id >= CPT_COUNT || o->n >= cap || o->n >= CPT_COUNT || has(o, id)) return false;
	o->ids[o->n++] = id;
	return true;
}

void cpt_disable(cpt_order_t *o, cpt_id_t id) {
	for (int i = 0; i < o->n; i++)
		if (o->ids[i] == id) {
			memmove(&o->ids[i], &o->ids[i + 1], (size_t)(o->n - i - 1) * sizeof o->ids[0]);
			o->n--;
			return;
		}
}

void cpt_move(cpt_order_t *o, int from, int to) {
	if (from < 0 || from >= o->n || to < 0 || to >= o->n || from == to) return;
	cpt_id_t id = o->ids[from];
	if (from < to) memmove(&o->ids[from], &o->ids[from + 1], (size_t)(to - from) * sizeof o->ids[0]);
	else memmove(&o->ids[to + 1], &o->ids[to], (size_t)(from - to) * sizeof o->ids[0]);
	o->ids[to] = id;
}

void cpt_clamp(cpt_order_t *o, int cap) {
	if (cap < 0) cap = 0;
	if (o->n > cap) o->n = cap;
}

int cpt_rows_parse(const char *rows_pref, const char *tiles_pref) {
	if (rows_pref && rows_pref[0] >= '1' && rows_pref[0] <= '3' && rows_pref[1] == '\0') return rows_pref[0] - '0';
	return tiles_pref && strcmp(tiles_pref, "small") == 0 ? 3 : 2;
}

int cpt_cap_rows(int rows) {
	return 4 * (rows < 1 ? 1 : rows > 3 ? 3 : rows);
}

const char *const cpw_names[CPW_COUNT] = {"upnext", "battery", "listening", "recent", "added", "most", "book",
	"sleep", "output", "favourites", "episodes", "storage"}; /* "nowplaying", once a widget, is skipped */

static bool w_has(const cpw_order_t *o, cpw_id_t id) {
	for (int i = 0; i < o->n; i++)
		if (o->ids[i] == id) return true;
	return false;
}

void cpw_parse(const char *pref, cpw_order_t *out) {
	out->n = 0;
	if (!pref || !*pref) {
		for (int i = 0; i < CPW_DEFAULT_N; i++) out->ids[out->n++] = (cpw_id_t)i;
		return;
	}
	for (const char *p = pref; *p && out->n < CPW_COUNT;) {
		size_t len = strcspn(p, ",");
		for (int i = 0; i < CPW_COUNT; i++)
			if (strlen(cpw_names[i]) == len && strncmp(p, cpw_names[i], len) == 0 && !w_has(out, (cpw_id_t)i)) {
				out->ids[out->n++] = (cpw_id_t)i;
				break;
			}
		p += len + (p[len] == ',');
	}
}

void cpw_format(const cpw_order_t *o, char *buf, size_t n) {
	if (!n) return;
	if (o->n == 0) {
		snprintf(buf, n, "none");
		return;
	}
	size_t at = 0;
	buf[0] = 0;
	for (int i = 0; i < o->n && at < n; i++) {
		int w = snprintf(buf + at, n - at, "%s%s", i ? "," : "", cpw_names[o->ids[i]]);
		if (w < 0) break;
		at += (size_t)w;
	}
}

bool cpw_enable(cpw_order_t *o, cpw_id_t id) {
	if (id < 0 || id >= CPW_COUNT || o->n >= CPW_COUNT || w_has(o, id)) return false;
	o->ids[o->n++] = id;
	return true;
}

void cpw_disable(cpw_order_t *o, cpw_id_t id) {
	for (int i = 0; i < o->n; i++)
		if (o->ids[i] == id) {
			memmove(&o->ids[i], &o->ids[i + 1], (size_t)(o->n - i - 1) * sizeof o->ids[0]);
			o->n--;
			return;
		}
}

void cpw_move(cpw_order_t *o, int from, int to) {
	if (from < 0 || from >= o->n || to < 0 || to >= o->n || from == to) return;
	cpw_id_t id = o->ids[from];
	if (from < to) memmove(&o->ids[from], &o->ids[from + 1], (size_t)(to - from) * sizeof o->ids[0]);
	else memmove(&o->ids[to + 1], &o->ids[to], (size_t)(from - to) * sizeof o->ids[0]);
	o->ids[to] = id;
}
