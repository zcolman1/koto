#include "src/app/dacpump.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>

#include "src/engine/dsp.h"
#include "src/engine/pcm.h"

#define MAX_FRAMES (DP_MAX_RATE / 100) /* 10 ms at the highest rate */

struct dacpump {
	dacpump_src_t src;
	output_t *out;
	dacpump_status_t st;       /* phase, rate, refused, no_host */
	dacpump_status_t reported; /* as of the last dacpump_changed */
	bool open;                 /* the output is open, at st.rate */
	uint64_t last_data;        /* the last read with data (STREAMING) */
	uint64_t held_at;          /* the stream stopped (HELD) */
	uint64_t rate_checked;
	bool retrying;             /* an open failed with OUT_EDEVICE: retried until retry_end */
	uint64_t retry_at, retry_end;
	dsp_t *dsp;                /* NULL: no memory for it, the relay stays bit-perfect */
	unsigned dsp_gen;          /* the settings' generation it was last configured with */
	uint32_t rng;              /* pcm_quantize's dither */
	int32_t buf[MAX_FRAMES * 2];
};

/* The settings every pump runs (dacpump_set_dsp), from any thread; the pumps compare the generation each step. */
static pthread_mutex_t set_mu = PTHREAD_MUTEX_INITIALIZER;
static dsp_settings_t set_now;
static bool set_given;
static unsigned set_gen;

void dacpump_set_dsp(const dsp_settings_t *s) {
	dsp_settings_t c = *s;
	c.rg = RG_OFF; /* no tags in a relay */
	c.speed_x100 = 100;
	pthread_mutex_lock(&set_mu);
	set_now = c;
	set_given = true;
	set_gen++;
	pthread_mutex_unlock(&set_mu);
}

static unsigned settings(dsp_settings_t *out) {
	pthread_mutex_lock(&set_mu);
	*out = set_given ? set_now : dsp_settings_neutral();
	unsigned g = set_gen;
	pthread_mutex_unlock(&set_mu);
	return g;
}

/* The DSP at the open PCM's rate with the latest settings; with the EQ off should it refuse them (as the engine's
 * configure_dsp). The same rate and settings change nothing; an EQ change at the same rate crossfades. */
static void configure(dacpump_t *p) {
	if (!p->dsp || !p->open) return;
	dsp_settings_t s;
	p->dsp_gen = settings(&s);
	if (!dsp_configure(p->dsp, p->st.rate, &s)) {
		fprintf(stderr, "dacpump: the DSP cannot take these settings at %u Hz: EQ off\n", (unsigned)p->st.rate);
		s.eq = dsp_eq_neutral();
		dsp_configure(p->dsp, p->st.rate, &s); /* no filter and no speed stage: it cannot refuse */
	}
}

bool dacpump_raise_priority(void) {
	return setpriority(PRIO_PROCESS, 0, DP_NICE) == 0; /* 0: this thread (Linux) */
}

dacpump_t *dacpump_create(const dacpump_src_t *src, output_t *out) {
	dacpump_t *p = calloc(1, sizeof *p);
	if (!p) return NULL;
	p->src = *src;
	p->out = out;
	p->st.phase = DP_IDLE;
	p->reported = p->st;
	p->dsp = dsp_create();
	return p;
}

static void close_out(dacpump_t *p) {
	if (p->open) p->out->ops->close(p->out);
	p->open = false;
}

static void try_open(dacpump_t *p, uint64_t now) {
	out_format_t f = {.rate = p->st.rate, .channels = 2, .container_bits = 24, .dop = false};
	out_open_t r = p->out->ops->open(p->out, &f);
	if (r == OUT_OK) {
		p->open = true;
		p->retrying = false;
		configure(p);
		if (p->dsp) dsp_reset(p->dsp); /* a new stream: nothing to fade from */
	} else if (r == OUT_EDEVICE && (!p->retrying || now < p->retry_end)) {
		if (!p->retrying) p->retry_end = now + DP_OPEN_RETRY_MS;
		p->retrying = true;
		p->retry_at = now + DP_OPEN_RETRY_GAP_MS;
	} else {
		p->retrying = false;
		p->st.refused = true;
	}
}

/* The stream is at rate: the output follows it (a rate of 0 is refused). */
static void set_rate(dacpump_t *p, uint32_t rate, uint64_t now) {
	p->rate_checked = now;
	if (rate == p->st.rate && (p->open || p->retrying || p->st.refused)) return;
	close_out(p);
	p->retrying = false;
	p->st.rate = rate;
	p->st.refused = rate == 0;
	if (rate) try_open(p, now);
}

/* The wait until deadline, at most w. */
static uint32_t until(uint64_t now, uint64_t deadline, uint32_t w) {
	return deadline <= now ? 0 : deadline - now < w ? (uint32_t)(deadline - now) : w;
}

uint32_t dacpump_step(dacpump_t *p, uint64_t now) {
	long max = p->st.rate >= 100 && p->st.rate <= DP_MAX_RATE ? (long)((p->st.rate + 99) / 100) : MAX_FRAMES; /* 10 ms, rounded up (22050) */
	long n = p->src.read(p->src.ud, p->buf, max);
	p->st.no_host = n < 0;

	if (p->st.phase == DP_IDLE) {
		if (n <= 0) return DP_IDLE_MS;
		/* A new stream: this read is dropped (it can hold the end of the last). */
		p->st.phase = DP_STREAMING;
		p->last_data = now;
		set_rate(p, p->src.rate(p->src.ud), now);
		return 0;
	}

	if (p->st.phase == DP_HELD) {
		if (n <= 0) {
			if (now < p->held_at + DP_CLOSE_MS) return until(now, p->held_at + DP_CLOSE_MS, DP_IDLE_MS);
			close_out(p);
			p->st.phase = DP_IDLE;
			p->st.rate = 0;
			return DP_IDLE_MS;
		}
		/* The host plays again: at the same rate the stream writes on, the filters from silence. */
		p->st.phase = DP_STREAMING;
		if (p->dsp) dsp_reset(p->dsp);
		set_rate(p, p->src.rate(p->src.ud), now);
	} else if (n > 0 && now >= p->rate_checked + DP_RATE_CHECK_MS) {
		set_rate(p, p->src.rate(p->src.ud), now);
	}

	if (p->retrying && now >= p->retry_at) try_open(p, now);
	if (n > 0) {
		p->last_data = now;
		/* A failed write loses those 10 ms; the output recovers on the next. */
		if (p->open) {
			if (p->dsp) {
				pthread_mutex_lock(&set_mu);
				bool fresh = p->dsp_gen != set_gen;
				pthread_mutex_unlock(&set_mu);
				if (fresh) configure(p);
			}
			/* An identity chain leaves the samples bit-perfect; else processed in place (speed 1) and dithered to
			 * the 24-bit container, as the engine does. */
			if (p->dsp && dsp_active(p->dsp) && dsp_process(p->dsp, p->buf, n, p->buf, n) == n)
				pcm_quantize(p->buf, n * 2, 24, &p->rng);
			p->out->ops->write(p->out, p->buf, n);
		}
		return 0;
	}
	if (now >= p->last_data + DP_STOP_MS) {
		/* The stream has stopped: an open PCM is held, else idle. */
		p->retrying = false;
		p->st.refused = false;
		if (p->open) {
			/* Left to run dry, the stream would stop its clocks under a live amp for the whole hold:
			 * drained, the amp goes down behind silence, and the next write wakes it (output_alsa.c). */
			p->out->ops->drain(p->out);
			p->st.phase = DP_HELD;
			p->held_at = now;
			return DP_IDLE_MS;
		}
		p->st.phase = DP_IDLE;
		p->st.rate = 0;
		return DP_IDLE_MS;
	}
	uint32_t w = until(now, p->last_data + DP_STOP_MS, DP_GAP_MS);
	return p->retrying ? until(now, p->retry_at, w) : w;
}

static bool status_equal(const dacpump_status_t *a, const dacpump_status_t *b) {
	return a->phase == b->phase && a->rate == b->rate && a->refused == b->refused && a->no_host == b->no_host;
}

bool dacpump_changed(dacpump_t *p) {
	bool changed = !status_equal(&p->st, &p->reported);
	p->reported = p->st;
	return changed;
}

void dacpump_status(const dacpump_t *p, dacpump_status_t *out) {
	*out = p->st;
}

void dacpump_destroy(dacpump_t *p) {
	if (!p) return;
	close_out(p);
	dsp_destroy(p->dsp);
	free(p);
}
