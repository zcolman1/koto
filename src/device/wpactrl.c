#include "src/device/wpactrl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hexval(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

/* Unescapes the first len bytes of in. */
static bool unescape_n(const char *in, size_t len, char *out, size_t cap) {
	size_t o = 0;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char)in[i];
		if (c == '\\') {
			if (++i >= len) return false;
			switch (in[i]) {
			case '\\': c = '\\'; break;
			case '"': c = '"'; break;
			case 'e': c = 0x1b; break;
			case 'n': c = '\n'; break;
			case 'r': c = '\r'; break;
			case 't': c = '\t'; break;
			case 'x': {
				if (i + 2 >= len) return false;
				int h = hexval(in[i + 1]), l = hexval(in[i + 2]);
				if (h < 0 || l < 0) return false;
				c = (unsigned char)(h << 4 | l);
				i += 2;
				break;
			}
			default: return false;
			}
		}
		if (c == 0) return false;
		if (o + 1 >= cap) return false;
		out[o++] = (char)c;
	}
	if (o >= cap) return false;
	out[o] = 0;
	return true;
}

bool wpa_unescape_ssid(const char *in, char *out, size_t cap) {
	if (cap == 0) return false;
	return unescape_n(in, strlen(in), out, cap);
}

void wpa_hex(const char *bytes, char *out, size_t cap) {
	static const char d[] = "0123456789abcdef";
	size_t o = 0;
	if (cap == 0) return;
	for (; *bytes && o + 3 <= cap; bytes++) {
		out[o++] = d[(unsigned char)*bytes >> 4];
		out[o++] = d[(unsigned char)*bytes & 15];
	}
	out[o] = 0;
}

wpa_security_t wpa_security(const char *flags) {
	if (strstr(flags, "EAP")) return WPA_SEC_UNSUPPORTED;
	if (strstr(flags, "PSK")) return WPA_SEC_PSK;
	/* OWE ("[WPA2-OWE-CCMP]"): encrypted without a password, which the join does not set up. The open
	 * half of an OWE transition pair ("[OWE-TRANS]" alone) is an open network to a client without OWE. */
	if (strstr(flags, "SAE") || strstr(flags, "WEP") || strstr(flags, "-OWE")) return WPA_SEC_UNSUPPORTED;
	return WPA_SEC_OPEN;
}

int wpa_arcs(int level_dbm) {
	return level_dbm >= -60 ? 3 : level_dbm >= -72 ? 2 : 1;
}

bool wpa_psk_valid(const char *pass) {
	if (!pass) return false;
	size_t n = strlen(pass);
	if (n < 8 || n > 63) return false;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)pass[i] < 0x20 || (unsigned char)pass[i] > 0x7e) return false;
	return true;
}

int wpa_req_set_ssid(char *out, size_t cap, int id, const char *ssid) {
	if (strlen(ssid) > WPA_SSID_MAX) return -1;
	char hex[WPA_SSID_MAX * 2 + 1];
	wpa_hex(ssid, hex, sizeof hex);
	int n = snprintf(out, cap, "SET_NETWORK %d ssid %s", id, hex);
	return n < 0 || (size_t)n >= cap ? -1 : n;
}

int wpa_req_set_psk(char *out, size_t cap, int id, const char *pass) {
	if (!wpa_psk_valid(pass)) return -1;
	int n = snprintf(out, cap, "SET_NETWORK %d psk \"%s\"", id, pass);
	return n < 0 || (size_t)n >= cap ? -1 : n;
}

/* Next line of s: sets *end to its terminator and returns the following start (NULL at the end). */
static const char *next_line(const char *s, const char **end) {
	const char *nl = strchr(s, '\n');
	if (!nl) {
		*end = s + strlen(s);
		return NULL;
	}
	*end = nl;
	return nl + 1;
}

/* Splits [s,e) on tabs into at most max fields; returns the count. */
static int split_tabs(const char *s, const char *e, const char **f, size_t *len, int max) {
	int n = 0;
	while (n < max) {
		const char *t = memchr(s, '\t', (size_t)(e - s));
		f[n] = s;
		len[n++] = (size_t)((t ? t : e) - s);
		if (!t) break;
		s = t + 1;
	}
	return n;
}

static int num_n(const char *s, size_t len, int *out) {
	char b[16];
	if (len == 0 || len >= sizeof b) return 0;
	memcpy(b, s, len);
	b[len] = 0;
	char *end;
	long v = strtol(b, &end, 10);
	if (*end) return 0;
	*out = (int)v;
	return 1;
}

size_t wpa_parse_scan_results(const char *reply, wpa_bss_t *out, size_t cap) {
	size_t n = 0;
	const char *e;
	const char *p = next_line(reply, &e); /* header */
	while (p && n < cap) {
		const char *s = p;
		p = next_line(s, &e);
		const char *f[5];
		size_t l[5];
		int k = split_tabs(s, e, f, l, 5);
		if (k < 5 || l[0] != 17) continue;
		wpa_bss_t b;
		memset(&b, 0, sizeof b);
		memcpy(b.bssid, f[0], 17);
		char flags[128];
		if (!num_n(f[1], l[1], &b.freq) || !num_n(f[2], l[2], &b.level)) continue;
		if (l[3] >= sizeof flags) continue;
		memcpy(flags, f[3], l[3]);
		flags[l[3]] = 0;
		b.sec = wpa_security(flags);
		if (!unescape_n(f[4], l[4], b.ssid, sizeof b.ssid)) continue;
		out[n++] = b;
	}
	return n;
}

size_t wpa_scan_list(const wpa_bss_t *in, size_t n, const char *exclude, wpa_bss_t *out, size_t cap) {
	size_t m = 0;
	/* The strongest row per SSID, collected in scan order. */
	for (size_t i = 0; i < n; i++) {
		if (in[i].ssid[0] == 0 || (exclude && strcmp(in[i].ssid, exclude) == 0)) continue;
		size_t j = 0;
		while (j < m && strcmp(out[j].ssid, in[i].ssid) != 0) j++;
		if (j < m) {
			if (in[i].level > out[j].level) out[j] = in[i];
		} else if (m < cap) {
			out[m++] = in[i];
		} else if (cap > 0) { /* full: the weakest kept gives way to a stronger one */
			size_t w = 0;
			for (size_t k = 1; k < m; k++)
				if (out[k].level < out[w].level) w = k;
			if (in[i].level > out[w].level) out[w] = in[i];
		}
	}
	/* Strongest first: a stable insertion sort. */
	for (size_t i = 1; i < m; i++) {
		wpa_bss_t t = out[i];
		size_t j = i;
		while (j > 0 && out[j - 1].level < t.level) {
			out[j] = out[j - 1];
			j--;
		}
		out[j] = t;
	}
	return m;
}

static void copy_n(char *dst, size_t cap, const char *s, size_t len) {
	if (len >= cap) len = cap - 1;
	memcpy(dst, s, len);
	dst[len] = 0;
}

bool wpa_parse_status(const char *reply, wpa_status_t *out) {
	bool have = false;
	memset(out, 0, sizeof *out);
	out->id = -1;
	const char *e, *p = reply;
	while (p && *p) {
		const char *s = p;
		p = next_line(s, &e);
		const char *eq = memchr(s, '=', (size_t)(e - s));
		if (!eq) continue;
		size_t kl = (size_t)(eq - s), vl = (size_t)(e - eq - 1);
		const char *v = eq + 1;
		if (kl == 9 && memcmp(s, "wpa_state", 9) == 0) {
			copy_n(out->state, sizeof out->state, v, vl);
			have = true;
		} else if (kl == 4 && memcmp(s, "ssid", 4) == 0) {
			if (!unescape_n(v, vl, out->ssid, sizeof out->ssid)) out->ssid[0] = 0;
		} else if (kl == 2 && memcmp(s, "id", 2) == 0) {
			int id;
			if (num_n(v, vl, &id)) out->id = id;
		} else if (kl == 10 && memcmp(s, "ip_address", 10) == 0) {
			copy_n(out->ip, sizeof out->ip, v, vl);
		}
	}
	return have;
}

size_t wpa_parse_list_networks(const char *reply, wpa_network_t *out, size_t cap) {
	size_t n = 0;
	const char *e;
	const char *p = next_line(reply, &e); /* header */
	while (p && n < cap) {
		const char *s = p;
		p = next_line(s, &e);
		const char *f[4];
		size_t l[4];
		int k = split_tabs(s, e, f, l, 4);
		wpa_network_t w;
		memset(&w, 0, sizeof w);
		if (k < 2 || !num_n(f[0], l[0], &w.id)) continue;
		if (!unescape_n(f[1], l[1], w.ssid, sizeof w.ssid)) w.ssid[0] = 0;
		if (k >= 4) {
			char fl[64];
			copy_n(fl, sizeof fl, f[3], l[3]);
			w.current = strstr(fl, "[CURRENT]") != NULL;
			w.disabled = strstr(fl, "[DISABLED]") != NULL;
		}
		out[n++] = w;
	}
	return n;
}

/* The value of " key=" in msg (after a space or '['), or NULL. */
static const char *field(const char *msg, const char *key) {
	size_t kl = strlen(key);
	for (const char *p = msg; (p = strstr(p, key)); p += kl)
		if (p > msg && (p[-1] == ' ' || p[-1] == '[')) return p + kl;
	return NULL;
}

/* The value of the last " key=" in msg, or NULL: wpa_supplicant writes the SSID before the fields
 * that follow it, so an SSID holding " key=..." cannot stand for the real last field. */
static const char *last_field(const char *msg, const char *key) {
	const char *v = NULL;
	size_t kl = strlen(key);
	for (const char *p = msg; (p = strstr(p, key)); p += kl)
		if (p > msg && p[-1] == ' ') v = p + kl;
	return v;
}

/* SSID-TEMP-DISABLED's reason (its last field) is WRONG_KEY. */
static bool wrong_key(const char *msg) {
	const char *v = last_field(msg, "reason=");
	return v && strncmp(v, "WRONG_KEY", 9) == 0 && (v[9] == '\0' || v[9] == ' ' || v[9] == '\n');
}

wpa_evt_t wpa_parse_event(const char *msg) {
	wpa_evt_t ev;
	memset(&ev, 0, sizeof ev);
	ev.id = -1;
	if (msg[0] == '<') {
		const char *g = strchr(msg, '>');
		if (g) msg = g + 1;
	}
	if (strncmp(msg, "CTRL-EVENT-", 11) != 0) return ev;
	const char *name = msg + 11;
	const char *v;
	if ((v = field(msg, "id=")) != NULL) ev.id = atoi(v);
	if (strncmp(name, "CONNECTED", 9) == 0) {
		ev.type = WPA_EVT_CONNECTED;
	} else if (strncmp(name, "DISCONNECTED", 12) == 0) {
		ev.type = WPA_EVT_DISCONNECTED;
		if ((v = field(msg, "reason=")) != NULL) ev.reason = atoi(v);
	} else if (strncmp(name, "SCAN-RESULTS", 12) == 0) {
		ev.type = WPA_EVT_SCAN_RESULTS;
	} else if (strncmp(name, "SSID-TEMP-DISABLED", 18) == 0) {
		ev.type = wrong_key(msg) ? WPA_EVT_WRONG_KEY : WPA_EVT_TEMP_DISABLED;
		if ((v = field(msg, "ssid=\"")) != NULL) {
			const char *q = v; /* to the closing quote; \" inside is escaped */
			while (*q && *q != '"') q += (*q == '\\' && q[1]) ? 2 : 1;
			if (!unescape_n(v, (size_t)(q - v), ev.ssid, sizeof ev.ssid)) ev.ssid[0] = 0;
		}
	} else if (strncmp(name, "NETWORK-NOT-FOUND", 17) == 0) {
		ev.type = WPA_EVT_NOT_FOUND;
	} else if (strncmp(name, "TERMINATING", 11) == 0) {
		ev.type = WPA_EVT_TERMINATING;
	}
	return ev;
}
