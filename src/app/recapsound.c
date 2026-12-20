#include "src/app/recapsound.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "src/app/ambient.h"
#include "src/app/btdac.h"
#include "src/app/player.h"
#include "src/app/recapsnd.h"
#include "src/app/usbdac.h"
#include "src/library/library.h"
#include "src/ui/ui.h"

#define FADE_IN_MS 400  /* a snippet's fade in (a switch: the one before fades out over half of it first) */
#define OFF_MS 300      /* an off on a card with no song, or the play key's */
#define OFF_END_MS 1000 /* the close's off */

static struct {
	engine_t *engine;     /* NULL: no audio */
	recapsnd_t r;
	uint64_t duration_ms; /* r.path's length, from its playable check in recapsound_play */
} rs;

static bool available(void) {
	return rs.engine && !usbdac_on() && !btdac_on() && !player_output_blocked(false);
}

/* rel is playable: a regular file under the card's root, not DSD, and in the library. Its absolute path into abs, its
 * length into *duration_ms. */
static bool playable(const char *rel, char *abs, size_t cap, uint64_t *duration_ms) {
	library_t *lib = ui_library();
	const char *root = lib ? library_root(lib) : NULL;
	struct stat st;
	lib_track_t t;
	if (!root || !rel[0] || recapsnd_skips(rel) || snprintf(abs, cap, "%s/%s", root, rel) >= (int)cap) return false;
	if (stat(abs, &st) != 0 || !S_ISREG(st.st_mode) || !library_track_by_path(lib, abs, &t)) return false;
	*duration_ms = t.duration_ms;
	return true;
}

/* The current card's song (r.path, found playable by recapsound_play) to the engine: from a third of it for 30 s (a
 * short song whole), looped, at 0 dB under the music's volume, fading in. False in a DAC mode, with no card, or when
 * the engine's queue is full. A file gone since its check is the engine's "card file gone" (recapsound_event). */
static bool send(void) {
	const char *rel = rs.r.path;
	engine_ambient_t a = {.kind = AMB_FILE, .gain_db10 = 0, .fade_ms = FADE_IN_MS};
	library_t *lib = ui_library();
	const char *root = lib ? library_root(lib) : NULL;
	if (!available() || !root || snprintf(a.path, sizeof a.path, "%s/%s", root, rel) >= (int)sizeof a.path) {
		printf("recap sound: %s not sent (no card, or a DAC mode)\n", rel);
		fflush(stdout);
		return false;
	}
	recapsnd_window(rs.duration_ms, &a.start_ms, &a.length_ms);
	if (!engine_set_ambient(rs.engine, &a)) {
		fprintf(stderr, "r1player: recap sound: the engine is busy\n");
		return false;
	}
	printf("recap sound: %s from %u ms\n", rel, (unsigned)a.start_ms);
	fflush(stdout);
	return true;
}

/* The snippet off: over fade_ms, or at once (what the output holds of it dropped while the music is not playing). */
static void off(uint32_t fade_ms, bool at_once) {
	engine_ambient_t a = {.kind = AMB_OFF, .at_once = at_once, .fade_ms = at_once ? 0 : fade_ms};
	if (!rs.engine || !engine_set_ambient(rs.engine, &a)) {
		if (rs.engine) fprintf(stderr, "r1player: recap sound: the engine is busy\n");
		return;
	}
	printf("recap sound: off%s\n", at_once ? " at once" : "");
	fflush(stdout);
}

/* The rules' bits carried out, in order: the music paused, the voice lent or given back, the off (none when the
 * voice's return sent Ambient's own sound, which fades the snippet out as a switch), the current song sent, the music
 * resumed. off_ms is the off's fade. */
static void carry(unsigned bits, uint32_t off_ms) {
	if (bits & RS_PAUSE_MUSIC) player_pause();
	if (bits & RS_LEND) ambient_lend();
	bool back = (bits & RS_RETURN) && ambient_return();
	/* At the close the off goes whether or not the rules think a snippet sounds: a refused send, or an engine off
	 * for an earlier song heard after the next was sent, can leave one playing (with none, the engine only answers). */
	if (bits & RS_OFF_NOW) off(0, true);
	else if ((bits & (RS_OFF | RS_RETURN)) && !back) off(off_ms, false);
	if ((bits & RS_SEND) && !send()) rs.r.sounding = false; /* not heard: the same song may be asked again */
	if (bits & RS_RESUME_MUSIC) player_resume();
}

void recapsound_init(engine_t *engine) {
	rs.engine = engine;
	memset(&rs.r, 0, sizeof rs.r);
}

void recapsound_begin(void) {
	bool music = player_playing() || player_playing_soon();
	/* Ambient's sound (or its fade out) is in the voice now. Lent with it, it counts as sounding, so it gives way to
	 * the first card's snippet, or fades out on a card with none, and a jack out or the close turns it off. */
	bool held = ambient_playing();
	unsigned bits = recapsnd_begin(&rs.r, available(), music);
	if (!rs.r.active) return;
	rs.r.sounding = held;
	printf("recap sound: on%s\n", bits & RS_PAUSE_MUSIC ? ", the music paused" : "");
	fflush(stdout);
	carry(bits, OFF_MS);
}

bool recapsound_play(const char *rel) {
	char abs[PATH_MAX];
	uint64_t duration_ms;
	if (!rs.r.active || !rel || !playable(rel, abs, sizeof abs, &duration_ms)) return false;
	rs.duration_ms = duration_ms; /* recapsnd_play makes rel the current song, sent now or by a later toggle */
	carry(recapsnd_play(&rs.r, rel), OFF_MS);
	return true;
}

void recapsound_quiet(void) {
	carry(recapsnd_quiet(&rs.r), OFF_MS);
}

void recapsound_toggle(void) {
	if (rs.r.active && !rs.r.dead && !rs.r.sounding && player_output_blocked(true)) return;
	carry(recapsnd_toggle(&rs.r), OFF_MS);
}

void recapsound_end(void) {
	if (!rs.r.active) return;
	unsigned bits = recapsnd_end(&rs.r);
	printf("recap sound: done%s\n", bits & RS_RESUME_MUSIC ? ", the music resumed" : "");
	fflush(stdout);
	carry(bits, OFF_END_MS);
}

bool recapsound_active(void) {
	return rs.r.active;
}

bool recapsound_owns_play_key(void) {
	return rs.r.active && !rs.r.dead;
}

void recapsound_event(const engine_event_t *ev) {
	if (ev->type == EV_STATE) {
		if (!rs.r.active) return;
		bool was = rs.r.dead;
		unsigned bits = recapsnd_state(&rs.r, ev->state == ENGINE_PLAYING);
		if (rs.r.dead && !was) {
			printf("recap sound: the music started: silent until the stories close\n");
			fflush(stdout);
		}
		carry(bits, OFF_MS);
		return;
	}
	if (ev->type != EV_AMBIENT) return;
	printf("recap sound: engine %s%s%s\n", ev->ambient ? "on" : "off", ev->message[0] ? " " : "", ev->message);
	fflush(stdout);
	/* An off the engine made on its own (a file gone, too short, a release): nothing sounds now. */
	if (!ev->ambient && ev->message[0]) rs.r.sounding = false;
}

void recapsound_off_now(void) {
	carry(recapsnd_jack_out(&rs.r), 0);
}

void recapsound_jack_out(void) {
	if (!player_on_bt()) recapsound_off_now();
}
