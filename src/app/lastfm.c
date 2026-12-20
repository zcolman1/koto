/* Last.fm (lastfm.h): saving a play, a send's batches and what each answer does to them, signing in and out. The
 * decisions are lastfmlogic's. A job's generation is lf.gen as it was added: signing in or out moves it on, and the end
 * of an older job then touches nothing but its own memory. */
#include "src/app/lastfm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "src/app/lastfmlogic.h"
#include "src/app/podnet.h"
#include "src/app/wifi.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/utf8.h"

#define MIN_DURATION_MS 30000 /* a track of this or less does not count for Last.fm */

_Static_assert(LF_STDIN_MAX < PODNET_STDIN_MAX, "a send's stdin must fit the pipe");

/* A lastfm-send job's, until its end. */
typedef struct {
	unsigned gen;
	bool automatic;
	size_t n;              /* the plays sent */
	int64_t ids[LF_BATCH], started[LF_BATCH];
	int ignored[LF_BATCH]; /* each play's answer, in order */
	size_t answers;
} send_t;

/* A lastfm-signin job's, until its end. */
typedef struct {
	unsigned gen;
	char name[64], key[128];
} signin_t;

static struct {
	userdata_t *ud; /* NULL: not started */
	library_t *lib;
	unsigned gen;
	podnet_job_t *send, *signin; /* this generation's jobs podnet holds */
	bool connected;
	size_t sent;       /* plays the send has got accepted, over its batches */
	size_t refused;    /* plays the send has got rejected, over its batches */
	int64_t singly_to; /* error 6: plays go one at a time up to this id (0: batches) */
	char problem[128], signin_msg[128];
} lf;

static const char *session(void) {
	return prefs_get("lastfm.session", "");
}

static bool stale(void) {
	return strcmp(prefs_get("lastfm.stale", "0"), "1") == 0;
}

/* The person's choice: plays go by themselves on Wi-Fi. */
static bool auto_send(void) {
	return strcmp(prefs_get("lastfm.auto", "1"), "0") != 0;
}

static bool wifi_connected(void) {
	ui_wifi_state_t w;
	wifi_state(&w);
	return w.on && w.conn == UI_WIFI_CONN_CONNECTED;
}

static void set_text(char *to, size_t cap, const char *text) {
	snprintf(to, cap, "%s", text);
}
#define SET_TEXT(field, text) set_text(field, sizeof field, text)

/* english goes to the log, shown (its translation) to the screen. */
static void toast(const char *english, const char *shown) {
	printf("lastfm: toast: %s\n", english);
	ui_toast("%s", shown);
}

static void add_count(const char *key, int n) {
	if (n <= 0) return;
	char v[16];
	snprintf(v, sizeof v, "%d", atoi(prefs_get(key, "0")) + n);
	prefs_set(key, v);
}

/* ---- a send ---------------------------------------------------------------------------------------------------- */

static void send_line(podnet_job_t *j, const pod_line_t *l) {
	send_t *s = j->ud;
	if (l->kind == POD_LINE_LF_SCROBBLE && s->answers < s->n && l->lf_id == s->ids[s->answers])
		s->ignored[s->answers++] = l->lf_ignored;
}

/* The done line came: the plays its lines settled go, in one transaction, then the counts. Whether the send goes on. */
static bool apply_answers(const send_t *s) {
	if (s->answers != s->n) { /* r1net answers a line a play: this is no answer to act on */
		printf("lastfm: %zu answers for %zu plays: all kept\n", s->answers, s->n);
		SET_TEXT(lf.problem, lf_problem_text(LF_NEXT_UNREACHABLE));
		return false;
	}
	int64_t gone[LF_BATCH];
	size_t ngone = 0, sent = 0;
	int rejected = 0, old = 0, future = 0, metadata = 0;
	int64_t now = time(NULL);
	bool limit = false;
	for (size_t i = 0; i < s->n; i++) {
		lf_play_t what = lf_play(s->ignored[i]);
		if (what == LF_PLAY_DAILY_LIMIT) {
			limit = true;
			continue;
		}
		gone[ngone++] = s->ids[i];
		if (what == LF_PLAY_SENT) {
			sent++;
		} else {
			rejected++;
			int code = s->ignored[i];
			/* Last.fm also returns 1 (artist ignored) for expired plays. Check age only after rejection. */
			if (code == 3 || (s->started[i] > 0 && s->started[i] < now - 14 * 86400)) old++;
			else if (code == 4) future++;
			else if (code == 1 || code == 2) metadata++;
			printf("lastfm: a play was not accepted: code %d\n", s->ignored[i]);
		}
	}
	if (ngone && !userdata_scrobbles_remove(lf.ud, gone, ngone)) {
		SET_TEXT(lf.problem, TR_MARK("Couldn't update the scrobbles")); /* they would only go again, and again */
		return false;
	}
	add_count("lastfm.rejected", rejected);
	add_count("lastfm.too_old", old);
	add_count("lastfm.future", future);
	add_count("lastfm.metadata", metadata);
	if (sent) {
		char v[32];
		snprintf(v, sizeof v, "%lld", (long long)time(NULL));
		prefs_set("lastfm.last_sent", v);
		lf.sent += sent;
	}
	lf.refused += (size_t)rejected;
	if (limit) {
		SET_TEXT(lf.problem, TR_MARK("Last.fm's daily limit reached"));
		return false;
	}
	lf.problem[0] = '\0';
	if (lf.singly_to && s->ids[s->n - 1] >= lf.singly_to) lf.singly_to = 0;
	return true;
}

/* r1net's error line. Every play stays, but for a single one error 6 settles. Whether the send goes on. */
static bool apply_error(const send_t *s, const pod_line_t *last) {
	lf_next_t next = lf_after_error(last ? last->error : NULL, last ? last->detail : NULL, s->n);
	switch (next) {
	case LF_NEXT_SINGLY:
		lf.singly_to = s->ids[s->n - 1];
		return true;
	case LF_NEXT_DROP_ONE:
		if (!userdata_scrobbles_remove(lf.ud, s->ids, 1)) {
			SET_TEXT(lf.problem, TR_MARK("Couldn't update the scrobbles"));
			return false;
		}
		printf("lastfm: a play was not accepted: error 6\n");
		add_count("lastfm.rejected", 1);
		add_count("lastfm.metadata", 1);
		lf.refused++;
		lf.singly_to = 0;
		lf.problem[0] = '\0';
		return true;
	case LF_NEXT_STALE:
		printf("lastfm: the sign-in is stale\n");
		prefs_set("lastfm.stale", "1");
		lf.problem[0] = '\0';
		return false;
	default:
		SET_TEXT(lf.problem, lf_problem_text(next));
		return false;
	}
}

static bool may_start(bool automatic) {
	const podnet_job_t *run = podnet_running();
	return lf_may_start(automatic, userdata_scrobbles_count(lf.ud) > 0, session()[0] != '\0', stale(),
		lf.send || lf.signin, wifi_connected(), run && run->kind == PODNET_GET && run->order == PODNET_LAST);
}

static void send_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last);

/* The next batch's job, oldest plays first; false when there are no plays, or no memory for it. */
static bool send_batch(bool automatic) {
	static ud_scrobble_t rows[LF_BATCH]; /* 20 KB: off the stack */
	size_t n = userdata_scrobbles_oldest(lf.ud, rows, lf.singly_to ? 1 : LF_BATCH);
	send_t *s = calloc(1, sizeof *s);
	char *text = malloc(LF_STDIN_MAX);
	podnet_job_t *j = podnet_job(PODNET_LF_SEND, PODNET_FIRST, NULL, NULL);
	size_t fit = n && s && text && j ? lf_batch_json(session(), rows, n, text, LF_STDIN_MAX) : 0;
	if (!fit) {
		if (text) podnet_wipe(text, LF_STDIN_MAX);
		free(text);
		free(s);
		free(j);
		return false;
	}
	s->gen = lf.gen;
	s->automatic = automatic;
	s->n = fit;
	for (size_t i = 0; i < fit; i++) {
		s->ids[i] = rows[i].id;
		s->started[i] = rows[i].started;
	}
	j->ud = s;
	j->on_line = send_line;
	j->on_end = send_end;
	j->stdin_text = text;
	j->no_wifi_up = automatic;
	lf.send = j;
	printf("lastfm: sending %zu plays\n", fit);
	podnet_add(j);
	return true;
}

static void send_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	send_t *s = j->ud;
	if (s->gen != lf.gen) {
		free(s);
		return;
	}
	lf.send = NULL;
	bool automatic = s->automatic, go_on = false;
	if (end == PODNET_DONE) go_on = apply_answers(s);
	else if (end == PODNET_FAILED) go_on = apply_error(s, last);
	free(s);
	if (go_on && may_start(automatic) && send_batch(automatic)) {
		ui_lastfm_changed();
		return;
	}
	if (!automatic && (end == PODNET_DONE || end == PODNET_FAILED)) {
		char text[128], shown[128];
		/* lf.problem holds English: it is translated where it is shown */
		if (lf.problem[0]) {
			SET_TEXT(text, lf.problem);
			SET_TEXT(shown, tr(lf.problem));
		} else if (stale()) {
			SET_TEXT(text, "Sign in again");
			SET_TEXT(shown, tr("Sign in again"));
		} else if (lf.sent && lf.refused) {
			snprintf(text, sizeof text, "Sent %zu, %zu not accepted", lf.sent, lf.refused);
			snprintf(shown, sizeof shown, tr("Sent %1$zu, %2$zu not accepted"), lf.sent, lf.refused);
		} else if (lf.refused) {
			snprintf(text, sizeof text, "Last.fm didn't accept %zu %s", lf.refused, lf.refused == 1 ? "scrobble" : "scrobbles");
			snprintf(shown, sizeof shown, trn("Last.fm didn't accept %zu scrobble", "Last.fm didn't accept %zu scrobbles", (long)lf.refused), lf.refused);
		} else {
			snprintf(text, sizeof text, "Sent %zu %s", lf.sent, lf.sent == 1 ? "scrobble" : "scrobbles");
			snprintf(shown, sizeof shown, trn("Sent %zu scrobble", "Sent %zu scrobbles", (long)lf.sent), lf.sent);
		}
		toast(text, shown);
	}
	ui_lastfm_changed();
}

/* One of the moments: a send starts if the rules, and for an automatic one the person, let it. */
static void maybe_send(bool automatic) {
	if (!lf.ud || (automatic && !auto_send()) || !may_start(automatic)) return;
	lf.sent = 0;
	lf.refused = 0;
	lf.singly_to = 0;
	send_batch(automatic);
	ui_lastfm_changed();
}

/* ---- signing in ------------------------------------------------------------------------------------------------ */

static void signin_line(podnet_job_t *j, const pod_line_t *l) {
	signin_t *s = j->ud;
	if (l->kind != POD_LINE_LF_SESSION) return;
	SET_TEXT(s->name, l->lf_name);
	SET_TEXT(s->key, l->lf_key);
}

static void signin_end(podnet_job_t *j, podnet_end_t end, const pod_line_t *last) {
	signin_t *s = j->ud;
	if (s->gen == lf.gen) {
		lf.signin = NULL;
		if (end == PODNET_DONE) {
			if (s->name[0] && s->key[0] && prefs_set("lastfm.user", s->name) && prefs_set("lastfm.session", s->key) &&
				prefs_flush()) { /* written now: a sign-in that cannot be kept is told */
				prefs_set("lastfm.stale", "0");
				lf.signin_msg[0] = '\0';
				maybe_send(true);
			} else {
				SET_TEXT(lf.signin_msg, lf_signin_message(NULL, NULL));
			}
		} else if (end == PODNET_FAILED) {
			SET_TEXT(lf.signin_msg, lf_signin_message(last ? last->error : NULL, last ? last->detail : NULL));
		}
		ui_lastfm_changed();
	}
	podnet_wipe(s, sizeof *s);
	free(s);
}

/* Whatever runs goes, and its end will change nothing. */
static void cancel_jobs(void) {
	lf.gen++;
	podnet_job_t *send = lf.send, *signin = lf.signin;
	lf.send = lf.signin = NULL;
	podnet_cancel(send);
	podnet_cancel(signin);
}

/* ---- lastfm.h -------------------------------------------------------------------------------------------------- */

void lastfm_start(userdata_t *ud, library_t *lib) {
	lf.ud = ud;
	lf.lib = lib;
	lf.connected = false;
	lastfm_wifi_changed(wifi_connected()); /* it may have connected already */
}

void lastfm_shutdown(void) {
	lf.gen++; /* the jobs end in pod_shutdown, as stopped: their plays stay */
	lf.send = lf.signin = NULL;
	lf.ud = NULL;
	lf.lib = NULL;
}

void lastfm_played(const char *abs_path, uint64_t listened_ms) {
	if (!lf.ud || !session()[0]) return;
	lib_track_t t;
	if (!library_track_by_path(lf.lib, abs_path, &t)) return;
	if (t.duration_ms <= MIN_DURATION_MS || strcmp(t.artist, UNKNOWN_ARTIST) == 0) return;
	ud_scrobble_t s;
	memset(&s, 0, sizeof s);
	/* Valid UTF-8 whatever the tags held: one line r1net cannot read would fail its whole batch, every time. */
	utf8_sanitize(t.artist, strlen(t.artist), s.artist, sizeof s.artist);
	utf8_sanitize(t.title, strlen(t.title), s.title, sizeof s.title);
	utf8_sanitize(t.album, strlen(t.album), s.album, sizeof s.album);
	if (!s.artist[0] || !s.title[0]) {
		printf("lastfm: a play with no artist or title: not saved\n");
		return;
	}
	s.started = lf_started((int64_t)time(NULL), listened_ms);
	s.duration_s = (int)(t.duration_ms / 1000);
	int dropped = 0;
	if (!userdata_scrobble_add(lf.ud, &s, &dropped)) {
		printf("lastfm: cannot save a play\n");
		return;
	}
	add_count("lastfm.rejected", dropped);
	add_count("lastfm.queue_full", dropped);
	printf("lastfm: a play saved%s\n", lf.send ? ", a send runs" : "");
	maybe_send(true);
	ui_lastfm_changed();
}

void lastfm_wifi_changed(bool connected) {
	if (!lf.ud) return;
	bool connects = connected && !lf.connected;
	lf.connected = connected;
	if (connects) maybe_send(true);
}

void lastfm_drop_network(void) {
	if (lf.send) {
		if (!lf.send->no_wifi_up) SET_TEXT(lf.problem, TR_MARK("No Wi-Fi"));
		podnet_cancel(lf.send);
	}
	if (lf.signin) {
		SET_TEXT(lf.signin_msg, TR_MARK("No Wi-Fi"));
		podnet_cancel(lf.signin);
	}
}

void lastfm_sign_in(const char *user, const char *pass) {
	if (!lf.ud || !user || !pass) return;
	cancel_jobs();
	lf.signin_msg[0] = '\0';
	size_t ulen = strlen(user), plen = strlen(pass);
	if (!ulen || !plen || memchr(user, '\n', ulen)) { /* r1net's stdin could not say it */
		SET_TEXT(lf.signin_msg, TR_MARK("Wrong username or password"));
		ui_lastfm_changed();
		return;
	}
	char *text = malloc(ulen + plen + 3);
	signin_t *s = calloc(1, sizeof *s);
	podnet_job_t *j = podnet_job(PODNET_LF_SIGNIN, PODNET_FIRST, NULL, NULL);
	if (!text || !s || !j) {
		free(text);
		free(s);
		free(j);
		SET_TEXT(lf.signin_msg, lf_signin_message(NULL, NULL));
		ui_lastfm_changed();
		return;
	}
	sprintf(text, "%s\n%s\n", user, pass);
	s->gen = lf.gen;
	j->ud = s;
	j->on_line = signin_line;
	j->on_end = signin_end;
	j->stdin_text = text;
	lf.signin = j;
	podnet_add(j);
	ui_lastfm_changed();
}

void lastfm_send_now(void) {
	maybe_send(false);
}

void lastfm_sign_out(void) {
	if (!lf.ud) return;
	cancel_jobs();
	if (!userdata_scrobbles_clear(lf.ud)) printf("lastfm: cannot discard the plays\n");
	prefs_set("lastfm.user", "");
	prefs_set("lastfm.session", "");
	prefs_set("lastfm.stale", "0");
	prefs_set("lastfm.rejected", "0");
	prefs_set("lastfm.queue_full", "0");
	prefs_set("lastfm.metadata", "0");
	prefs_set("lastfm.future", "0");
	prefs_set("lastfm.too_old", "0");
	prefs_set("lastfm.last_sent", "0");
	lf.problem[0] = lf.signin_msg[0] = '\0';
	ui_lastfm_changed();
}

void lastfm_set_auto(bool on) {
	if (!lf.ud) return;
	prefs_set("lastfm.auto", on ? "1" : "0");
	if (on) maybe_send(true);
	ui_lastfm_changed();
}

void lastfm_clear(void) {
	if (!lf.ud || lf.send) return;
	if (userdata_scrobbles_clear(lf.ud)) printf("lastfm: the plays discarded\n");
	else printf("lastfm: cannot discard the plays\n");
	ui_lastfm_changed();
}

void lastfm_state(ui_lastfm_t *out) {
	memset(out, 0, sizeof *out);
	out->available = lf.ud != NULL;
	out->signed_in = session()[0] != '\0';
	out->stale = stale();
	out->sending = lf.send != NULL;
	out->signing_in = lf.signin != NULL;
	out->auto_send = auto_send();
	SET_TEXT(out->user, prefs_get("lastfm.user", ""));
	out->waiting = lf.ud ? userdata_scrobbles_count(lf.ud) : 0;
	out->rejected = atoi(prefs_get("lastfm.rejected", "0"));
	out->queue_full = atoi(prefs_get("lastfm.queue_full", "0"));
	out->metadata = atoi(prefs_get("lastfm.metadata", "0"));
	out->future = atoi(prefs_get("lastfm.future", "0"));
	out->too_old = atoi(prefs_get("lastfm.too_old", "0"));
	out->last_sent = strtoll(prefs_get("lastfm.last_sent", "0"), NULL, 10);
	SET_TEXT(out->problem, tr(lf.problem));
	SET_TEXT(out->signin_msg, tr(lf.signin_msg));
}
