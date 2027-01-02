#include "src/engine/engine_priv.h"

#include "src/engine/ambient.h"
#include "src/engine/pcm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The ambient sound (struct engine: engine_priv.h; the noises, the rate
 * converter, the gains and the loop's blend: ambient.h; what callers see:
 * engine_set_ambient in engine.h).
 *
 * One source, owned by the engine thread: a noise generator, or a card file's
 * decoder and a rate converter, under one gain (the app's, its ramps and the
 * fades). amb_mix_out makes it at the output's rate, out_req's rate x factor
 * (set up again when that changes: a reopen at another format), and adds it
 * into what a write path is about to dither: play_chunk's plain path, the
 * resampler's output (write_upsampled) and the speed stage's (write_speed).
 * While the music is not PLAYING, engine_main writes it alone
 * (amb_idle_chunk), and music that starts cuts that first (amb_idle_end), so
 * that the music starts at once and its place stays exact.
 *
 * The cut. Whatever would drop what the output holds while ambient plays (a
 * pause, a resume, a seek, a skip, a stop, a new queue: out_cut) cuts it
 * instead where it can (amb_cut): the output keeps its next REWIND_KEEP_MS
 * and pulls the rest back (its rewind), and ambient plays on through the cut
 * with no gap, where a drop stops the stream (on the R1 the amp goes down and
 * up again behind silence: about 190 ms of it). The record keeps what was
 * mixed at the output's rate, frame by frame, REC_MS of it (more than the
 * output holds): the ambient part, at its gain, and the music part. The
 * ambient of every frame after the kept point (pulled back, or mixed and
 * never written) is replayed from it before any more is made, so the source
 * never steps back and what follows mixes with it seamlessly; the rest of a
 * short write is replayed the same way. Music pulled back fades out over
 * CUT_FADE_MS under it, written at once (cut_fade), rather than stop on a
 * step. Anything else written (DoP, the music with ambient off), a drop, a
 * close or another rate leaves the record empty, and with nothing to cut
 * from, or an output that cannot rewind (Bluetooth), the cut is the drop it
 * replaces.
 *
 * The loop. It is the file, or a region of it: frames [first, end) (region).
 * With the file's length known it plays up to the loop's last `blend`
 * frames, where a second decoder opens the file again at the loop's first
 * frame (head) and the two cross over (amb_blend: equal power); the head then
 * plays on as the file, so each pass is the loop less one blend. With the
 * length unknown, or a file that ends before its length said, it starts over
 * at the loop's end or the file's (a seek to first, else a reopen sought
 * there), with no blend. A read error, or an open or seek that fails, turns
 * ambient off ("card file gone"); so does an end with nothing read since the
 * last start over, so that an empty file cannot spin.
 *
 * On and off. A start fades in from silence, an off fades out to it, and the
 * file is closed once the gain is quiet (amb_settle), each over the
 * setting's fade_ms (0: AMB_FADE_MS); at_once skips the fade, and while the
 * music is not PLAYING drops what the output holds first. A switch to
 * another sound with fade_ms fades the one heard out over fade_ms / 2 first,
 * the new setting waiting (amb_apply), and starts it once quiet. While
 * the music is not PLAYING, an end without at_once (a fade's, or its file
 * failing) plays out what the output holds (idle_play_out).
 * Failures elsewhere (the device, a whole CMD_RELEASE, an error stop) end it at once
 * (amb_stop). Its own failures at the output while it plays alone (an open
 * or a write) end it too, with the output closed and no retry. */

/* What a cut leaves queued: the R1's hardware pointer moves in steps of about
 * 24 ms, so the DMA can be a step past what ALSA reports. Two steps. */
#define REWIND_KEEP_MS 50
/* The fade of the music a cut pulls back. */
#define CUT_FADE_MS 20
/* The record: more than the output holds (500 ms on the R1). */
#define REC_MS 600

bool amb_active(const engine_t *e) {
	return e->amb.set.kind != AMB_OFF;
}

static void say(engine_t *e, bool on, const char *why) {
	engine_event_t ev = make_event(e, EV_AMBIENT);
	ev.ambient = on;
	snprintf(ev.message, sizeof ev.message, "%s", why);
	emit(e, &ev);
}

static void close_file(engine_t *e) {
	if (e->amb.dec) decoder_close(e->amb.dec);
	if (e->amb.head) decoder_close(e->amb.head);
	e->amb.dec = e->amb.head = NULL;
}

/* The record's rings go: 2 x REC_MS at the output's rate (3.7 MB at 384 kHz), made again by
 * the next start's set_rate. */
static void free_record(struct amb_state *a) {
	free(a->ring_amb);
	free(a->ring_mus);
	a->ring_amb = a->ring_mus = NULL;
	a->cap = 0;
	a->ring_rate = 0;
}

/* A loop over the record's rings (cut_fade, regain) calls amb_mix_out, which can end ambient
 * (its file gone): the rings stay until the loop is done. */
static void replay_begin(struct amb_state *a) {
	a->replaying = true;
}

static void replay_end(engine_t *e) {
	e->amb.replaying = false;
	if (!amb_active(e)) free_record(&e->amb);
}

/* Off now, with EV_AMBIENT off saying why, and its record's memory given back. An output left
 * open and idle (the music not PLAYING) starts its close timer. It stays as it is, unstopped:
 * this is reached from amb_mix_out, which can be inside out_idle's flush
 * (the callers that end ambient alone: idle_play_out). */
static void finish(engine_t *e, const char *why) {
	struct amb_state *a = &e->amb;
	close_file(e);
	a->set.kind = AMB_OFF;
	a->going = a->switching = a->rising = a->announce = false;
	amb_forget(e); /* nothing is replayed, and what is written next is not mixed */
	if (!a->replaying) free_record(a); /* else replay_end's, once the loop over the rings is done */
	amb_gain_init(&a->gain, a->gain.rate);
	say(e, false, why);
	if (e->state != ENGINE_PLAYING && e->out_open) keep_open(e);
}

void amb_stop(engine_t *e, const char *why) {
	if (amb_active(e)) finish(e, why);
}

/* Ambient alone has made its last chunk: what the output holds plays out and
 * the close timer starts after it. Left to run dry, a wired stream would stop
 * its clocks under a live amp (output_alsa.c), and on Bluetooth a close timer
 * of 0 would cut the end off. Nothing while the music is PLAYING. */
static void idle_play_out(engine_t *e) {
	if (e->state == ENGINE_PLAYING || !e->out_open) return;
	out_idle(e, true);
	keep_open(e);
}

/* At the thread's end: quietly. */
void amb_free(engine_t *e) {
	struct amb_state *a = &e->amb;
	close_file(e);
	a->set.kind = AMB_OFF;
	a->switching = false;
	free_record(a);
}

/* The record no longer describes what the output holds: it starts empty. */
void amb_forget(engine_t *e) {
	struct amb_state *a = &e->amb;
	a->from = a->written = a->mixed = a->back = 0;
}

/* n frames went to the output (out_write): the record moves on over them if
 * they are what was mixed, else it is no longer the output's. */
void amb_written(engine_t *e, long n) {
	struct amb_state *a = &e->amb;
	if (a->written + (uint64_t)n <= a->mixed)
		a->written += (uint64_t)n;
	else
		amb_forget(e);
}

/* The record's rings for the output's rate, made when that changes (not per
 * write) and empty. Without the memory there are none, and no cuts. */
static void record_for(engine_t *e, uint32_t rate) {
	struct amb_state *a = &e->amb;
	amb_forget(e);
	free(a->ring_amb);
	free(a->ring_mus);
	a->cap = (long)((uint64_t)rate * REC_MS / 1000);
	a->ring_amb = malloc((size_t)a->cap * 2 * sizeof *a->ring_amb);
	a->ring_mus = malloc((size_t)a->cap * 2 * sizeof *a->ring_mus);
	if (!a->ring_amb || !a->ring_mus) {
		fprintf(stderr, "engine: ambient: no memory to cut: drops instead\n");
		free(a->ring_amb);
		free(a->ring_mus);
		a->ring_amb = a->ring_mus = NULL;
		a->cap = 0;
	}
	a->ring_rate = rate;
}

/* The card file at path, if it opens as one it can play (stereo or mono, a
 * rate); NULL otherwise, logged. */
static decoder_t *open_file(const char *path, audio_format_t *f) {
	char err[96] = "";
	decoder_t *d = decoder_open_ex(path, f, NULL, err, sizeof err);
	if (d && (f->channels == 0 || f->channels > 2 || f->rate == 0)) {
		snprintf(err, sizeof err, "unsupported format (%u channels, %u Hz)", (unsigned)f->channels,
				 (unsigned)f->rate);
		decoder_close(d);
		d = NULL;
	}
	if (!d) fprintf(stderr, "engine: ambient: %s: %s\n", path, err);
	return d;
}

/* The file again from the loop's start (the blend's head, or a start over):
 * NULL if it no longer opens, or not as it did, or does not seek there. */
static decoder_t *reopen(engine_t *e) {
	audio_format_t f;
	decoder_t *d = open_file(e->amb.set.path, &f);
	if (d && (f.rate != e->amb.afmt.rate || f.channels != e->amb.afmt.channels ||
			  (e->amb.first && !decoder_seek(d, e->amb.first)))) {
		decoder_close(d);
		d = NULL;
	}
	return d;
}

/* n frames (at most AMB_IN_FRAMES) of d into dst as stereo, across short
 * reads. Returns the frames read (fewer only at its end), or -1 on an error. */
static long read_stereo(engine_t *e, decoder_t *d, int32_t *dst, long n) {
	bool mono = e->amb.afmt.channels == 1;
	long got = 0;
	while (got < n) {
		long r = decoder_read(d, mono ? e->amb.raw : dst + 2 * got, n - got);
		if (r < 0) return -1;
		if (r == 0) break;
		if (mono) pcm_mono_to_stereo(e->amb.raw, dst + 2 * got, r);
		got += r;
	}
	return got;
}

/* n frames (at most AMB_IN_FRAMES) of the loop into dst, at the file's rate
 * (see the top of the file). False on a failure. */
static bool loop_read(engine_t *e, int32_t *dst, long n) {
	struct amb_state *a = &e->amb;
	while (n > 0) {
		long want = n;
		if (a->blend && !a->head) {
			uint64_t from = a->end - (uint64_t)a->blend;
			if (a->at >= from) {
				if (!(a->head = reopen(e))) return false;
				a->k = 0;
			} else if (a->at + (uint64_t)want > from) {
				want = (long)(from - a->at);
			}
		}
		if (a->head) {
			uint64_t left = (uint64_t)a->blend - a->k;
			if ((uint64_t)want > left) want = (long)left;
			long t = read_stereo(e, a->dec, a->tail, want), h = read_stereo(e, a->head, dst, want);
			if (t < 0 || h < 0) return false;
			/* Either short of its length: silence for the rest of the blend. */
			memset(a->tail + 2 * t, 0, (size_t)(want - t) * 2 * sizeof *a->tail);
			memset(dst + 2 * h, 0, (size_t)(want - h) * 2 * sizeof *dst);
			amb_blend(dst, a->tail, dst, want, a->k, (uint64_t)a->blend);
			a->k += (uint64_t)want;
			if (a->k == (uint64_t)a->blend) { /* the head plays on as the file */
				decoder_close(a->dec);
				a->dec = a->head;
				a->head = NULL;
				a->at = a->first + (uint64_t)a->blend;
				a->run = (uint64_t)a->blend;
			}
		} else {
			if (a->end && a->at + (uint64_t)want > a->end) want = a->at < a->end ? (long)(a->end - a->at) : 0;
			long got = read_stereo(e, a->dec, dst, want);
			if (got < 0) return false;
			a->at += (uint64_t)got;
			a->run += (uint64_t)got;
			if (got < want || (a->end && a->at >= a->end)) { /* the loop's end, or the file's: start over */
				if (a->run == 0) return false;
				if (!decoder_seek(a->dec, a->first)) {
					decoder_close(a->dec);
					if (!(a->dec = reopen(e))) return false;
				}
				a->at = a->first;
				a->run = 0;
			}
			want = got;
		}
		dst += 2 * want;
		n -= want;
	}
	return true;
}

/* Sets the source up for the output's rate: a noise made at it, a file
 * converted to it (from a fresh converter), a ramp under way given the time it
 * had left. */
static void set_rate(engine_t *e, uint32_t rate) {
	struct amb_state *a = &e->amb;
	if (a->set.kind == AMB_FILE)
		amb_conv_init(&a->conv, a->afmt.rate, rate);
	else
		amb_noise_init(&a->noise, a->set.kind, rate, a->seed++);
	if (a->gain.rate != rate) {
		uint32_t ms = a->gain.rate ? (uint32_t)((uint64_t)a->gain.left * 1000 / a->gain.rate) : 0;
		a->gain.rate = rate;
		if (a->gain.left) amb_gain_to(&a->gain, a->gain.target, ms);
	}
	if (rate != a->ring_rate) record_for(e, rate);
	a->rate = rate;
}

/* The output frames of the next block, at most n: no more than AMB_OUT_FRAMES,
 * nor than take AMB_IN_FRAMES of a file's (0: a file too fast to convert to
 * this output). */
static long block(const struct amb_state *a, long n) {
	long b = n < AMB_OUT_FRAMES ? n : AMB_OUT_FRAMES;
	if (a->set.kind == AMB_FILE && a->conv.in_rate != a->conv.out_rate) {
		uint64_t most = ((uint64_t)AMB_IN_FRAMES * a->conv.out_rate - a->conv.ph) / a->conv.in_rate;
		if ((uint64_t)b > most) b = (long)most;
	}
	return b;
}

/* b frames (block's) of the source into out, before its gain. False when its
 * file failed, or b is 0 (a file too fast to convert). */
static bool render(engine_t *e, long b) {
	struct amb_state *a = &e->amb;
	if (a->set.kind != AMB_FILE) {
		amb_noise_render(&a->noise, a->out, b);
		return true;
	}
	if (b == 0 || !loop_read(e, a->in, amb_conv_need(&a->conv, b))) return false;
	amb_conv_process(&a->conv, a->in, a->out, b);
	return true;
}

/* True while the output is shaped here: ambient plays, or the music's gain is
 * not 0 dB (DoP and bit-perfect go with it). */
bool amb_shapes(const engine_t *e) {
	return amb_active(e) || e->amb.music_on;
}

/* The music's gain to db10 (clamped to [AMB_GAIN_MIN_DB x 10, 0]), ramping
 * over AMB_RAMP_MS from where it is. True when its target changed. */
static bool set_music(engine_t *e, int db10) {
	struct amb_state *a = &e->amb;
	db10 = db10 < AMB_GAIN_MIN_DB * 10 ? AMB_GAIN_MIN_DB * 10 : db10 > 0 ? 0 : db10;
	if (db10 == a->music_db10) return false;
	a->music_db10 = db10;
	if (!a->music_on) { /* from 1 */
		uint32_t rate = e->out_open ? e->out_req.rate * (uint32_t)e->factor : 0;
		amb_gain_init(&a->music, rate ? rate : AMB_NOISE_RATE);
		a->music.cur = INT32_MAX;
		a->music_on = true;
	}
	fprintf(stderr, "engine: music gain %.1f dB\n", db10 / 10.0);
	amb_gain_to(&a->music, amb_db10_q31(db10), AMB_RAMP_MS);
	return true;
}

/* n frames of the music in p at its gain, at rate (a ramp under way kept to
 * the time it had left). True when p changed. */
static bool music_gain(engine_t *e, int32_t *p, long n, uint32_t rate) {
	struct amb_state *a = &e->amb;
	if (!a->music_on) return false;
	amb_gain_t *g = &a->music;
	if (rate && g->rate != rate) {
		uint32_t ms = g->rate ? (uint32_t)((uint64_t)g->left * 1000 / g->rate) : 0;
		g->rate = rate;
		if (g->left) amb_gain_to(g, g->target, ms);
	}
	amb_scale(p, n, g);
	if (amb_gain_unity(g)) a->music_on = false;
	return true;
}

/* The music in p (n frames, stereo, at the output's rate) at its gain, and
 * ambient added at its own: first what a cut pulled back, replayed from the
 * record, then more made. Each frame's ambient and music go in the record,
 * before their gains. True when p changed, and so is to be dithered. False
 * when p is as it was: ambient is off (or its file failed at once) and the
 * music is at 0 dB. */
bool amb_mix_out(engine_t *e, int32_t *p, long n) {
	struct amb_state *a = &e->amb;
	if (n <= 0) return false;
	uint32_t rate = e->out_req.rate * (uint32_t)e->factor;
	if (!amb_active(e)) return music_gain(e, p, n, rate);
	if (!rate) return false; /* not reachable: the output is open */
	if (rate != a->rate) set_rate(e, rate);
	if (a->mixed > a->written) { /* the rest of a short write, never to be written */
		if (a->back < a->mixed) a->back = a->mixed;
		a->mixed = a->written;
	}
	for (long i = 0; i < n;) {
		int32_t *q = p + 2 * i, *amb = a->out;
		long b = n - i, slot = 0;
		bool replay = false;
		if (a->ring_amb) { /* the frames' place in the rings, up to their end */
			slot = (long)(a->mixed % (uint64_t)a->cap);
			if (b > a->cap - slot) b = a->cap - slot;
			amb = a->ring_amb + 2 * slot;
			replay = a->mixed < a->back;
			if (replay && (uint64_t)b > a->back - a->mixed) b = (long)(a->back - a->mixed);
		}
		if (!replay) {
			b = block(a, b);
			if (!render(e, b)) {
				finish(e, "card file gone");
				bool gained = music_gain(e, q, n - i, rate); /* the rest at the music's gain all the same */
				return i > 0 || gained;
			}
			if (amb != a->out) memcpy(amb, a->out, (size_t)b * 2 * sizeof *amb); /* into the record */
		}
		if (amb != a->out) memcpy(a->ring_mus + 2 * slot, q, (size_t)b * 2 * sizeof *q);
		music_gain(e, q, b, rate);
		amb_mix(q, amb, b, &a->gain);
		if (amb != a->out) {
			a->mixed += (uint64_t)b;
			if (a->mixed - a->from > (uint64_t)a->cap) a->from = a->mixed - (uint64_t)a->cap;
		}
		i += b;
	}
	if (a->announce) {
		a->announce = false;
		say(e, true, "");
	}
	return true;
}

/* The output ambient alone writes to (see engine_set_ambient): the one open,
 * unless a track is loaded whose format it is not (ensure_output); with none
 * open and no track, or the track's format refused, ambient's own. */
static out_open_t idle_output(engine_t *e) {
	struct amb_state *a = &e->amb;
	if (e->out_open && !e->out_req.dop && (!e->dec || a->own)) return OUT_OK;
	if (e->dec) {
		out_open_t r = ensure_output(e);
		if (r != OUT_EFORMAT) return r;
	}
	out_format_t f = {.rate = a->set.kind == AMB_FILE ? a->afmt.rate : AMB_NOISE_RATE, .channels = 2,
					  .container_bits = 24};
	out_open_t r = ensure_output_for(e, &f);
	a->own = r == OUT_OK;
	return r;
}

/* One pass (e->pass frames) of ambient alone, while the music is not PLAYING. An output that
 * cannot be opened or written turns it off ("device gone"), closed, with no
 * retry; a fade out with no output open ends at once. */
void amb_idle_chunk(engine_t *e) {
	if (e->amb.going && !e->out_open) {
		finish(e, "");
		return;
	}
	if (idle_output(e) != OUT_OK) { /* closed by ensure_output */
		finish(e, "device gone");
		return;
	}
	int32_t *p = e->stereo;
	memset(p, 0, sizeof e->stereo);
	if (amb_mix_out(e, p, e->pass)) {
		pcm_quantize(p, e->pass * 2, e->out_bits, &e->rng);
		long w = out_write(e, p, e->pass);
		if (w <= 0) {
			e->out_gone = false;
			out_stop(e, false);
			amb_stop(e, "device gone"); /* its file may have failed in this chunk: said already */
			return;
		}
		e->amb.idle_written += (uint64_t)(w < e->pass ? w : e->pass);
	}
	if (!amb_active(e)) idle_play_out(e); /* its file failed: that was the last */
}

/* The music starts: what the output holds of ambient alone is cut (or
 * dropped). */
void amb_idle_end(engine_t *e) {
	if (e->amb.idle_written) out_cut(e);
}

/* The music pulled back by a cut, record frames [at, end), fades out over its
 * first CUT_FADE_MS (or all of it, if less), mixed with the ambient replayed
 * and dithered as every write is, and written at once. Nothing when that
 * music is silence: ambient alone was pulled back. */
static void cut_fade(engine_t *e, uint64_t at, uint64_t end) {
	struct amb_state *a = &e->amb;
	uint64_t len = (uint64_t)a->rate * CUT_FADE_MS / 1000, cap = (uint64_t)a->cap;
	if (len > end - at) len = end - at;
	bool music = false;
	for (uint64_t k = at; k < at + len && !music; k++) {
		const int32_t *m = a->ring_mus + 2 * (k % cap);
		music = m[0] || m[1];
	}
	if (!music) return;
	replay_begin(a);
	for (uint64_t k = 0; k < len;) {
		long c = len - k < CHUNK_FRAMES ? (long)(len - k) : CHUNK_FRAMES;
		int32_t *p = e->stereo;
		/* Read before amb_mix_out records over them. */
		for (long i = 0; i < c; i++) {
			const int32_t *m = a->ring_mus + 2 * ((at + k + (uint64_t)i) % cap);
			int64_t g = (int64_t)(len - k - (uint64_t)i), d = (int64_t)len + 1;
			p[2 * i] = (int32_t)(m[0] * g / d);
			p[2 * i + 1] = (int32_t)(m[1] * g / d);
		}
		amb_mix_out(e, p, c);
		pcm_quantize(p, c * 2, e->out_bits, &e->rng);
		/* A failure shows at the next write; a short one's rest is replayed. */
		if (out_write(e, p, c) < c) break;
		k += (uint64_t)c;
	}
	replay_end(e);
}

/* A cut (see the top of the file), in place of a drop: true when made, the
 * output keeping REWIND_KEEP_MS of what it held and the music after that
 * fading, ambient to go on from the record. False, nothing changed, when it
 * cannot be made: ambient off, a DoP stream, an output that cannot rewind or
 * holds nothing, a record that does not cover what it holds; or, after a
 * rewind, should it have pulled back more than that (not reachable): the
 * caller drops, as it would have. */
bool amb_cut(engine_t *e) {
	struct amb_state *a = &e->amb;
	uint32_t rate = e->out_req.rate * (uint32_t)e->factor;
	if (!amb_active(e) || !e->out_open || e->out_req.dop || !a->ring_amb || rate != a->rate || !e->out->ops->rewind)
		return false;
	long queued = e->out->ops->delay(e->out), keep = (long)((uint64_t)rate * REWIND_KEEP_MS / 1000), n = 0;
	uint64_t known = a->written - a->from;
	if (queued <= 0 || (uint64_t)queued > known) return false;
	if (queued > keep) { /* else there is nothing to pull back */
		n = e->out->ops->rewind(e->out, keep);
		if (n <= 0 || (uint64_t)n > known) return false;
	}
	uint64_t at = a->written - (uint64_t)n, end = a->mixed;
	if (a->back < end) a->back = end;
	a->written = a->mixed = at;
	cut_fade(e, at, end);
	return true;
}

/* A regain (see engine_set_ambient): after a change of gains, what the
 * output holds past REWIND_KEEP_MS is mixed again from the record, the music
 * and ambient at the new gains, and written at once. Returns when the new
 * gains are heard, in ms, or -1 when it cannot be made (as amb_cut, and with
 * part of a write still to go). */
static long regain(engine_t *e) {
	struct amb_state *a = &e->amb;
	uint32_t rate = e->out_req.rate * (uint32_t)e->factor;
	if (!amb_active(e) || !e->out_open || e->out_req.dop || !a->ring_amb || rate != a->rate || !e->out->ops->rewind ||
		a->mixed != a->written || a->back > a->mixed || e->unwritten > 0)
		return -1;
	long queued = e->out->ops->delay(e->out), keep = (long)((uint64_t)rate * REWIND_KEEP_MS / 1000);
	uint64_t known = a->written - a->from;
	if (queued <= 0 || (uint64_t)queued > known) return -1;
	if (queued <= keep) return (long)frames_to_ms((uint64_t)queued, rate);
	long n = e->out->ops->rewind(e->out, keep);
	if (n <= 0) return -1;
	if ((uint64_t)n > known) n = (long)known; /* not reachable */
	uint64_t at = a->written - (uint64_t)n, end = a->mixed, cap = (uint64_t)a->cap;
	a->back = end;
	a->written = a->mixed = at;
	replay_begin(a);
	for (uint64_t k = at; k < end;) {
		long c = end - k < CHUNK_FRAMES ? (long)(end - k) : CHUNK_FRAMES;
		int32_t *p = e->stereo;
		for (long i = 0; i < c; i++) { /* the music before its gain; amb_mix_out records it again as it was */
			const int32_t *m = a->ring_mus + 2 * ((k + (uint64_t)i) % cap);
			p[2 * i] = m[0];
			p[2 * i + 1] = m[1];
		}
		amb_mix_out(e, p, c);
		pcm_quantize(p, c * 2, e->out_bits, &e->rng);
		if (out_write(e, p, c) < c) break; /* a failure shows at the next write; a short one's rest is replayed */
		k += (uint64_t)c;
	}
	replay_end(e);
	fprintf(stderr, "engine: ambient regain, %ld ms mixed again\n", (long)frames_to_ms((uint64_t)n, rate));
	return REWIND_KEEP_MS;
}

/* What the output holds, in ms (0 with none open). */
static long held_ms(engine_t *e) {
	uint32_t rate = e->out_req.rate * (uint32_t)e->factor;
	if (!e->out_open || !rate) return 0;
	long q = e->out->ops->delay(e->out);
	return q > 0 ? (long)frames_to_ms((uint64_t)q, rate) : 0;
}

/* The loop of s in a file of f: its first frame and its frames (0: to the
 * file's end, its length not known, or only estimated), and its blend
 * (amb_blend_frames of its frames; -1, too short to loop). With the length
 * known, a region past the file's end is moved back into it, and one that starts past its end with no
 * length of its own is empty (too short). */
static long region(const engine_ambient_t *s, const audio_format_t *f, uint64_t *first, uint64_t *n) {
	uint64_t total = f->total_estimated ? 0 : f->total_frames;
	*first = (uint64_t)s->start_ms * f->rate / 1000;
	*n = (uint64_t)s->length_ms * f->rate / 1000;
	if (!total) return *n && amb_blend_frames(*n, f->rate) < 0 ? -1 : 0;
	if (!s->length_ms) *n = total > *first ? total - *first : 0;
	if (*n > total) *n = total;
	if (*first > total - *n) *first = total - *n;
	return *n ? amb_blend_frames(*n, f->rate) : -1;
}

/* Another sound: the old one's file closed, the new one set up (a noise's
 * generator, or the file opened at its loop's start and its blend measured)
 * at the rate in use, if any. False when it cannot play: then ambient is off,
 * said with the reason. */
static bool start(engine_t *e, const engine_ambient_t *s) {
	struct amb_state *a = &e->amb;
	close_file(e);
	/* What a cut pulled back of the old one, or a short write left, is not
	 * replayed. */
	a->back = 0;
	a->mixed = a->written;
	if (s->kind == AMB_FILE) {
		audio_format_t f;
		uint64_t first = 0, n = 0;
		decoder_t *d = open_file(s->path, &f);
		long blend = d ? region(s, &f, &first, &n) : 0;
		const char *why = !d ? "card file gone" : blend < 0 ? "too short to loop" : NULL;
		if (!why && first && !decoder_seek(d, first)) {
			fprintf(stderr, "engine: ambient: %s: does not seek to %u ms\n", s->path, (unsigned)s->start_ms);
			why = "card file gone";
		}
		if (why) {
			if (d) decoder_close(d);
			finish(e, why);
			return false;
		}
		a->dec = d;
		a->afmt = f;
		a->first = a->at = first;
		a->end = n ? first + n : 0;
		a->blend = blend;
		a->k = a->run = 0;
	}
	a->set.kind = s->kind;
	memcpy(a->set.path, s->path, sizeof a->set.path);
	a->set.start_ms = s->start_ms;
	a->set.length_ms = s->length_ms;
	uint32_t rate = a->rate;
	a->rate = 0;
	if (rate) set_rate(e, rate);
	return true;
}

/* The same sound: the same kind, and for a card file the same file and
 * region. */
static bool same_sound(const engine_ambient_t *a, const engine_ambient_t *b) {
	return a->kind == b->kind && (a->kind != AMB_FILE || (strcmp(a->path, b->path) == 0 &&
														  a->start_ms == b->start_ms && a->length_ms == b->length_ms));
}

/* s (a sound, not an off) from what plays now: was, whether anything does;
 * same, whether that is s's sound; fade, whether s's gain fades in to its
 * level (over its fade_ms, less from part way) rather than ramps there. */
static void turn_on(engine_t *e, const engine_ambient_t *s, bool was, bool same, bool fade) {
	struct amb_state *a = &e->amb;
	if (!same && !start(e, s)) {
		if (was) idle_play_out(e); /* the sound before it was the last */
		return;
	}
	int g = s->gain_db10 < AMB_GAIN_MIN_DB * 10 ? AMB_GAIN_MIN_DB * 10 : s->gain_db10 > 0 ? 0 : s->gain_db10;
	if (!was || g != a->set.gain_db10) {
		if (g == AMB_GAIN_MIN_DB * 10) fprintf(stderr, "engine: ambient gain silent\n");
		else fprintf(stderr, "engine: ambient gain %.1f dB\n", g / 10.0);
	}
	a->set.gain_db10 = g;
	if (!was) amb_gain_init(&a->gain, a->rate ? a->rate : AMB_NOISE_RATE);
	/* A fade in takes its length from silence, less from part way (none to silence). */
	int32_t to = amb_db10_q31(g);
	uint32_t ms = AMB_RAMP_MS, len = s->fade_ms ? s->fade_ms : AMB_FADE_MS;
	if (fade && a->gain.cur < to) {
		uint32_t f = (uint32_t)((int64_t)len * (to - a->gain.cur) / to);
		if (f > ms) ms = f;
	}
	amb_gain_to(&a->gain, to, ms);
	a->rising = fade;
	if (!same || a->going) a->announce = true;
	a->going = false;
	if (!was && e->dec && e->afmt.dop) dop_leave(e);
}

/* ITEM_AMBIENT: the latest settings (see engine_set_ambient). A switch (a
 * sound other than the one heard, with fade_ms): the one heard fades out over
 * fade_ms / 2 while the setting waits, latest wins, and once it is quiet
 * amb_settle starts it, fading in over fade_ms; an off meanwhile lets the
 * fade out go on, to off. */
static void apply_sound(engine_t *e, const engine_ambient_t *s) {
	struct amb_state *a = &e->amb;
	bool was = amb_active(e);
	if (s->kind == AMB_OFF) {
		if (!was) {
			say(e, false, ""); /* an acknowledgement */
		} else if (s->at_once) {
			if (e->state != ENGINE_PLAYING && e->out_open) out_drop(e);
			finish(e, "");
		} else if (a->switching) {
			a->switching = false;
			a->going = true;
		} else if (!a->going) {
			a->going = true;
			a->rising = false;
			amb_gain_to(&a->gain, 0, s->fade_ms ? s->fade_ms : AMB_FADE_MS);
		}
		return;
	}
	if (a->switching) {
		a->next = *s;
		return;
	}
	bool same = was && same_sound(s, &a->set);
	if (!same && was && s->fade_ms && a->gain.cur > 0) {
		a->switching = true;
		a->next = *s;
		a->going = a->rising = false;
		amb_gain_to(&a->gain, 0, s->fade_ms / 2);
		return;
	}
	/* Another sound with fade_ms fades in, though nothing was heard to switch from. */
	turn_on(e, s, was, same, !was || a->going || (a->rising && a->gain.left) || (!same && s->fade_ms));
}

/* ITEM_AMBIENT with the music's gain (the lift, see engine_set_ambient): a
 * change of either gain while ambient plays at a level is a regain, and a
 * ticket is answered with when the gains are heard. */
void amb_apply(engine_t *e, const engine_ambient_t *s) {
	struct amb_state *a = &e->amb;
	bool was = amb_active(e);
	int32_t before = a->gain.target;
	bool music = set_music(e, s->music_db10);
	apply_sound(e, s);
	long ms = -1;
	if (was && amb_active(e) && !a->going && !a->switching && (music || a->gain.target != before)) ms = regain(e);
	if (!s->ticket) return;
	if (ms < 0) ms = held_ms(e);
	engine_event_t ev = make_event(e, EV_GAINS);
	ev.seq = s->ticket;
	ev.ms = (uint64_t)ms + AMB_RAMP_MS;
	emit(e, &ev);
}

/* After each pass: a fade out that has reached silence ends, once what a cut
 * pulled back of it has been replayed: an off's with EV_AMBIENT off once what
 * the output holds of it has played out, a switch's with the sound waiting
 * started. */
void amb_settle(engine_t *e) {
	struct amb_state *a = &e->amb;
	if (!amb_active(e) || !(a->going || a->switching) || !amb_gain_quiet(&a->gain) || a->mixed < a->back) return;
	if (a->switching) {
		a->switching = false;
		turn_on(e, &a->next, true, false, true);
		return;
	}
	idle_play_out(e);
	finish(e, "");
}
