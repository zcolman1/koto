#include "src/engine/engine_priv.h"

#include "src/engine/pcm.h"
#include "src/engine/resample.h"

#include <stdint.h>
#include <stdlib.h>

/* The engine at a speed other than 1 (struct engine: engine_priv.h): the
 * point heard, and the DSP's output written.
 *
 * Speed. At any speed but 1 (`speed`, the loaded track's, x100) the DSP's
 * speed stage (sonic) does not make exactly input / speed output frames: its
 * output length drifts (-0.6% at 3x at 8 kHz), so a position is never
 * output x speed. `pos` stays the next source frame fed to the DSP (always
 * dec_pos once a chunk is in), and the input behind the output made so far
 * ends at pos - dsp_pending. Only what is still to be heard after that (the
 * output's queue, the resampler's held tail, output not yet written) is
 * converted back at the nominal speed, so the error is bounded by that
 * suffix and sonic's pitch period however long a book plays. `src0` is where
 * this run of output began (a restart's point, or 0 after a gapless switch):
 * the point heard is never before it. `wpos` counts output frames written
 * since then (from minus the previous track's resampler tail after a gapless
 * switch, as at speed 1), so past[] can find a point heard in an earlier
 * track. Restarts (a pause, seek, speed change or restore) begin at a source
 * frame with an empty speed stage and resampler: no lead-in, `phase` and
 * `skip` stay 0. A pass reads SPEED_PASS_FRAMES x speed source frames, so it
 * writes about SPEED_PASS_FRAMES output frames at any speed; that block is
 * written whole, across short writes (`unwritten` counts what is still to
 * go), and never decoded again. At a track's end the stage is flushed and
 * written before the next loads, which starts with an empty stage (the EQ
 * carries on when gapless). A track below the stage's 8000 Hz plays at 1x. */

/* At a speed other than 1: the source frame heard when `queued` output
 * frames of this track are still to be heard after what has been written.
 * The input behind the output made so far ends at pos - dsp_pending; what
 * follows the point heard (queued, the resampler's held tail and the block
 * not yet written) is taken back from there at the nominal speed, never to
 * before src0 (see the top of the file). */
static uint64_t speed_point(const engine_t *e, uint64_t queued) {
	if (!e->seg_live) return e->pos;
	uint64_t held = (uint64_t)dsp_pending(e->dsp); /* all fed since src0 */
	uint64_t end = e->pos > held ? e->pos - held : 0;
	uint64_t after = queued + (uint64_t)held_units(e) + (uint64_t)e->unwritten;
	uint64_t back = after * e->speed / (100 * (uint64_t)e->factor);
	return end > e->src0 + back ? end - back : e->src0;
}

/* The same for a track that ended (past[]), with rem of its output frames
 * still to be heard; in output frames of it (source frames x factor). */
static uint64_t past_point(const engine_t *e, const past_t *p, uint64_t rem) {
	if (p->speed == 100) return p->frames - rem;
	uint64_t back = rem * p->speed / (100 * (uint64_t)e->factor);
	return (p->src_end > p->src0 + back ? p->src_end - back : p->src0) * (uint64_t)e->factor;
}

/* Where the output heard is, while PLAYING: in the loaded track (NULL) or in
 * the track returned, which ended while its end is still queued (just after a
 * gapless switch), with *units the point in it in output frames (source
 * frames x factor, plus `phase`). Beyond the history: the oldest's start; with
 * no history, the loaded track's start. */
const past_t *locate_heard(engine_t *e, uint64_t *units) {
	long d = e->out_open ? e->out->ops->delay(e->out) : 0;
	int64_t queued = d > 0 ? d : 0;
	if (queued <= e->wpos) {
		*units = e->speed == 100 ? (uint64_t)(e->wpos - queued)
								 : speed_point(e, (uint64_t)queued) * (uint64_t)e->factor;
		return NULL;
	}
	uint64_t rem = (uint64_t)(queued - e->wpos); /* output frames of earlier tracks still queued */
	for (int i = e->npast - 1; i >= 0; i--) {
		if (rem <= e->past[i].frames) {
			*units = past_point(e, &e->past[i], rem);
			return &e->past[i];
		}
		rem -= e->past[i].frames;
	}
	*units = e->npast || e->speed == 100 ? 0 : e->src0 * (uint64_t)e->factor;
	return e->npast ? &e->past[0] : NULL;
}

/* Frames of the current track heard so far: written minus still queued (at
 * speed, see speed_point). Right after a gapless switch the queue still holds
 * the previous track's tail: then it is the start of this one. */
uint64_t played_frames(engine_t *e) {
	if (e->out_open && e->state == ENGINE_PLAYING) {
		uint64_t units;
		if (locate_heard(e, &units)) return e->speed == 100 ? 0 : e->src0;
		return units / (uint64_t)e->factor;
	}
	return e->pos;
}

/* Ensures e->dspbuf can hold a full chunk's output from the current speed stage. */
static bool ensure_dspbuf(engine_t *e) {
	long need = dsp_max_out(e->dsp, CHUNK_FRAMES);
	if (need <= 0) return false;
	if (need <= e->dspcap && e->dspbuf) return true;
	int32_t *b = realloc(e->dspbuf, (size_t)need * 2 * sizeof *b);
	if (!b) return false;
	e->dspbuf = b;
	e->dspcap = need;
	return true;
}

/* At speed: n frames of the DSP's output, through the resampler when
 * upsampling (in CHUNK_FRAMES slices so rsbuf stays bounded to CHUNK_FRAMES * factor),
 * with ambient mixed in, dithered and written whole (a short
 * write is carried on from where it stopped; `unwritten` is what is still to go,
 * so that a failure still knows the point heard). Returns false if the write failed. */
static bool write_speed(engine_t *e, int32_t *p, long n) {
	if (e->factor > 1) {
		long rem_in = n;
		while (rem_in > 0) {
			long k = rem_in > CHUNK_FRAMES ? CHUNK_FRAMES : rem_in;
			long m = resampler_process(e->rs, p, k, e->rsbuf, CHUNK_FRAMES * e->factor);
			if (m < 0) return false;
			p += k * 2;
			rem_in -= k;
			amb_mix_out(e, e->rsbuf, m);
			pcm_quantize(e->rsbuf, m * 2, e->out_bits, &e->rng);
			int32_t *q = e->rsbuf;
			long left = m;
			while (left > 0) {
				e->unwritten = left + rem_in * e->factor;
				long w = out_write(e, q, left);
				if (w <= 0) return false;
				if (w > left) w = left;
				q += w * 2;
				left -= w;
				e->wpos += w;
			}
		}
		e->unwritten = 0;
		return true;
	}
	amb_mix_out(e, p, n);
	pcm_quantize(p, n * 2, e->out_bits, &e->rng);
	e->unwritten = n;
	while (e->unwritten > 0) {
		long w = out_write(e, p, e->unwritten);
		if (w <= 0) return false;
		if (w > e->unwritten) w = e->unwritten;
		p += w * 2;
		e->unwritten -= w;
		e->wpos += w;
	}
	return true;
}

/* At speed: what the stage still holds of the track, which ends here, is
 * written, so that the next starts from an empty stage. False if that failed
 * (the engine has stopped, or paused: write_failed). */
bool flush_speed(engine_t *e) {
	if (e->speed == 100 || !e->seg_live || !e->out_open) return true;
	long n = ensure_dspbuf(e) ? dsp_flush(e->dsp, e->dspbuf, e->dspcap) : -1;
	if (n < 0) {
		emit_error(e, e->index, "DSP failed", NULL);
		error_stop(e);
		return false;
	}
	if (!write_speed(e, e->dspbuf, n)) {
		write_failed(e);
		return false;
	}
	return true;
}

/* At speed: a decoded chunk (stereo) through the DSP and out, starting a new
 * run of output at pos if none is live. Returns false if the DSP or the write
 * failed (the engine has stopped, or paused: write_failed). */
bool play_speed(engine_t *e, const int32_t *p, long got) {
	if (!e->seg_live) {
		e->src0 = e->pos;
		e->wpos = 0;
		e->phase = 0;
		e->unwritten = 0;
		if (e->factor > 1) {
			resampler_reset(e->rs);
			e->rs_live = true;
			e->skip = 0;
		}
		e->seg_live = true;
	}
	long n = ensure_dspbuf(e) ? dsp_process(e->dsp, p, got, e->dspbuf, e->dspcap) : -1;
	if (n < 0) {
		emit_error(e, e->index, "DSP failed", NULL);
		error_stop(e);
		return false;
	}
	e->pos = e->dec_pos;
	if (!write_speed(e, e->dspbuf, n)) {
		write_failed(e);
		return false;
	}
	return true;
}

/* The speed the loaded track plays at with settings s: 1 below the 8000 Hz
 * the speed stage needs. */
uint16_t track_speed(const engine_t *e, const dsp_settings_t *s) {
	return e->afmt.rate < 8000 ? 100 : s->speed_x100;
}
