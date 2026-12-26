/* The pure rules of the LocalSend glue (lsrules.h), apart from lsend.c so that the unit tests can link them. */
#include "src/app/lsrules.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "src/core/lang.h"
#include "src/core/utf8.h"

#define RESERVE (16ull * 1024 * 1024) /* kept free on the card */
#define SHOWN_NAMES 4
#define NAME_SHOWN 96 /* bytes of a name the sheet shows */
#define LABEL_SEP " \xE2\x80\xBA "  /* " › " */
#define DOT " \xC2\xB7 "            /* " · " */
#define ELLIPSIS "\xE2\x80\xA6"

/* Appends to out (len bytes used of cap); a part that does not fit is cut, and len stays below cap. */
static void add(char *out, size_t cap, size_t *len, const char *fmt, ...) {
	if (*len + 1 >= cap) return;
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(out + *len, cap - *len, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	*len += (size_t)n < cap - *len ? (size_t)n : cap - *len - 1;
}

/* Copies the normal parts of rel ('/'-separated; empty and "." parts dropped) to out, joined by '/'. False when a
 * part is "..", or out is too small. */
static bool join_parts(const char *rel, char *out, size_t cap) {
	size_t len = 0;
	if (cap == 0) return false;
	out[0] = '\0';
	for (const char *p = rel; *p;) {
		while (*p == '/') p++;
		size_t n = strcspn(p, "/");
		if (n == 0) break;
		if (n == 2 && p[0] == '.' && p[1] == '.') return false;
		if (!(n == 1 && p[0] == '.')) {
			if (len + (len > 0) + n + 1 > cap) return false;
			if (len > 0) out[len++] = '/';
			memcpy(out + len, p, n);
			len += n;
			out[len] = '\0';
		}
		p += n;
	}
	return true;
}

bool ls_folder_abs(const char *root, const char *rel, char *out, size_t cap) {
	char r[512];
	size_t rl = strlen(root);
	while (rl > 1 && root[rl - 1] == '/') rl--; /* "/c/" is "/c" */
	if (rl >= sizeof r) return false;
	memcpy(r, root, rl);
	r[rl] = '\0';
	char tail[512];
	if (!join_parts(rel, tail, sizeof tail)) return false;
	int n = !tail[0] ? snprintf(out, cap, "%s", r)
					 : snprintf(out, cap, "%s%s%s", r, strcmp(r, "/") == 0 ? "" : "/", tail);
	return n >= 0 && (size_t)n < cap;
}

bool ls_folder_rel(const char *root, const char *abs, char *out, size_t cap) {
	size_t rl = strlen(root);
	while (rl > 1 && root[rl - 1] == '/') rl--;
	if (strncmp(abs, root, rl) != 0) return false;
	const char *rest = abs + rl;
	if (*rest && *rest != '/' && !(rl == 1 && root[0] == '/')) return false; /* "/cx" is not under "/c" */
	return join_parts(rest, out, cap);
}

void ls_folder_label(const char *rel, char *out, size_t cap) {
	size_t len = 0;
	if (!cap) return;
	out[0] = '\0';
	for (const char *p = rel; *p;) {
		while (*p == '/') p++;
		size_t n = strcspn(p, "/");
		if (!n) break;
		add(out, cap, &len, "%s%.*s", len ? LABEL_SEP : "", (int)n, p);
		p += n;
	}
	if (!len) snprintf(out, cap, "%s", tr("SD card"));
	utf8_cut_end(out);
}

void ls_size_text(uint64_t bytes, char *out, size_t cap) {
	const uint64_t kb = 1024, mb = kb * 1024, gb = mb * 1024;
	if (bytes < kb) snprintf(out, cap, "%llu B", (unsigned long long)bytes);
	else if (bytes < mb && (bytes + kb / 2) / kb < 1024) snprintf(out, cap, "%llu KB", (unsigned long long)((bytes + kb / 2) / kb));
	else if (bytes < gb && (bytes + mb / 2) / mb < 1024) snprintf(out, cap, "%llu MB", (unsigned long long)((bytes + mb / 2) / mb));
	else snprintf(out, cap, "%.1f GB", (double)bytes / (double)gb);
}

bool ls_fits(uint64_t bytes, uint64_t free_bytes) {
	return free_bytes >= RESERVE && bytes <= free_bytes - RESERVE;
}

/* The length of name's first folder ("Album" of "Album/01.flac"), 0 when it is a plain name. */
static size_t top_folder(const char *name) {
	size_t n = strcspn(name, "/\\");
	return name[n] && n > 0 ? n : 0;
}

/* A name as the sheet shows it: valid UTF-8, cut to NAME_SHOWN bytes with an ellipsis. */
static void shown_name(const char *name, size_t len, char *out, size_t cap) {
	size_t cut = len < NAME_SHOWN ? len : NAME_SHOWN;
	if (len > NAME_SHOWN) /* not inside a character (at most 3 bytes back) */
		while (cut > NAME_SHOWN - 3 && ((unsigned char)name[cut] & 0xC0) == 0x80) cut--;
	size_t n = utf8_sanitize(name, cut, out, cap);
	if (len > NAME_SHOWN && n + sizeof ELLIPSIS <= cap) memcpy(out + n, ELLIPSIS, sizeof ELLIPSIS);
}

size_t ls_offer_body(const char *const *names, size_t n, int count, uint64_t bytes, uint64_t free_bytes,
	char *out, size_t cap) {
	size_t len = 0;
	if (!cap) return 0;
	out[0] = '\0';
	char size[32], free_text[32];
	ls_size_text(bytes, size, sizeof size);
	char nfiles[64];
	snprintf(nfiles, sizeof nfiles, trn("%d file", "%d files", (long)count), count);
	add(out, cap, &len, "%s" DOT "%s", nfiles, size);
	/* Each entry is a plain name, or a top folder shown once with the files under it. */
	size_t entries = 0;
	for (size_t i = 0; i < n; i++) {
		size_t top = top_folder(names[i]);
		bool seen = false;
		for (size_t j = 0; top && j < i && !seen; j++)
			seen = top_folder(names[j]) == top && strncmp(names[i], names[j], top) == 0;
		if (seen) continue;
		if (entries++ >= SHOWN_NAMES) continue;
		char shown[NAME_SHOWN + 8];
		if (!top) {
			shown_name(names[i], strlen(names[i]), shown, sizeof shown);
			add(out, cap, &len, "\n%s", shown);
			continue;
		}
		size_t under = 0;
		for (size_t j = 0; j < n; j++) under += top_folder(names[j]) == top && strncmp(names[i], names[j], top) == 0;
		shown_name(names[i], top, shown, sizeof shown);
		char nunder[64];
		snprintf(nunder, sizeof nunder, trn("%zu file", "%zu files", (long)under), under);
		add(out, cap, &len, "\n%s/ (%s)", shown, nunder);
	}
	size_t more = entries > SHOWN_NAMES ? entries - SHOWN_NAMES : 0;
	if (count > 0 && (size_t)count > n) more += (size_t)count - n; /* past the records sent */
	if (more) {
		char rest[64];
		snprintf(rest, sizeof rest, trn("and %zu more", "and %zu more", (long)more), more);
		add(out, cap, &len, "\n%s", rest);
	}
	if (!ls_fits(bytes, free_bytes)) {
		ls_size_text(free_bytes, free_text, sizeof free_text);
		char lack[160];
		/* TR: first %s is the size the files need ("1.2 GB"), second the free space on the card ("800 MB"). */
		snprintf(lack, sizeof lack, tr("Not enough space: needs %1$s, %2$s free"), size, free_text);
		add(out, cap, &len, "\n%s", lack);
	}
	return len;
}

void ls_result_text(int received, int failed, int skipped, const char *reason, const char *alias, char *out,
	size_t cap) {
	char tail[96] = "", head[160];
	/* TR: appended to a result line, "Received 3 files, 2 skipped": starts with a comma and a space. */
	if (skipped > 0) snprintf(tail, sizeof tail, trn(", %d skipped", ", %d skipped", (long)skipped), skipped);
	if (strcmp(reason, "cancelled") == 0) snprintf(out, cap, "%s", tr("Cancelled"));
	else if (strcmp(reason, "sender_cancelled") == 0) {
		/* TR: %s is the sending device's name, or "The sender" when it gave none. */
		snprintf(out, cap, tr("%s cancelled"), alias && *alias ? alias : tr("The sender"));
	} else if (strcmp(reason, "card_full") == 0) snprintf(out, cap, "%s", tr("Card full"));
	else if (failed > 0) {
		/* TR: files received out of the files sent: "8 of 10 received". */
		snprintf(head, sizeof head, tr("%1$d of %2$d received"), received, received + failed);
		snprintf(out, cap, "%s%s", head, tail);
	} else if (received == 0 && skipped > 0)
		snprintf(out, cap, trn("Skipped %d file (already there)", "Skipped %d files (already there)", (long)skipped), skipped);
	else {
		snprintf(head, sizeof head, trn("Received %d file", "Received %d files", (long)received), received);
		snprintf(out, cap, "%s%s", head, tail);
	}
}

ui_ls_existing_t ls_existing_parse(const char *value) {
	if (value && strcmp(value, "replace") == 0) return UI_LS_REPLACE;
	if (value && strcmp(value, "keep") == 0) return UI_LS_KEEP;
	return UI_LS_SKIP; /* the default, and anything unknown */
}

const char *ls_existing_name(ui_ls_existing_t e) {
	return e == UI_LS_REPLACE ? "replace" : e == UI_LS_SKIP ? "skip" : "keep";
}

bool ls_wifi_back_off(bool ours, bool wifi_on, bool left_to_wifi, bool spotify_running, bool radio) {
	return ours && wifi_on && !left_to_wifi && !spotify_running && !radio;
}

bool ls_wifi_still_ours(bool ours, bool wifi_on, bool left_to_wifi, bool spotify_running, bool radio, bool page_shown) {
	return ours && wifi_on && !left_to_wifi && (spotify_running || radio) && page_shown;
}

bool ls_helper_wanted(bool page_shown, bool screen_on, bool offer, bool receiving, bool wifi_connected, bool card) {
	return (((page_shown || offer) && screen_on) || receiving) && wifi_connected && card;
}
