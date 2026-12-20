#include "src/engine/output.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
	output_t base;
	pthread_mutex_t mu;
	pthread_cond_t cv;         /* signalled by release */
	pthread_cond_t blocked_cv; /* signalled when a writer parks on the gate */
	int blocked;               /* writers parked on the gate */

	bool is_open;
	int channels;         /* of the most recent open */
	uint64_t reject_mask; /* bit b set: open fails for container_bits b */
	bool reject_dop;
	uint32_t reject_rates[8];
	int nreject_rates;
	bool fail_device;
	bool gone_device;
	bool fail_writes;
	bool gone_writes;
	size_t delay_frames;  /* simulated device queue (output_capture_set_delay) */
	size_t since;         /* frames written since the last open, drop or drain (a rewind leaves its keep) */
	bool reject_rewind;
	bool can_splice;
	int splices;
	bool pace;            /* output_capture_set_pace */
	uint32_t rate;        /* of the most recent open */
	struct timespec t0;   /* pacing: the last open, drop or drain, or the pace set */
	size_t paced;         /* frames written since t0 */

	int32_t *samples;
	size_t frames;
	size_t cap_samples;

	out_format_t *formats;
	int opens, closes;
	int drains, drained_closes;
	int drops, rewinds, delay_calls;
	bool drained;         /* nothing written, dropped or opened since the last drain */
	int cap_formats;

	bool gated;
	size_t gate_frames;
} capture_t;

/* Pacing restarts from now. Called with mu held. */
static void pace_from_now(capture_t *c) {
	clock_gettime(CLOCK_MONOTONIC, &c->t0);
	c->paced = 0;
}

/* Pacing: when the frames written since t0, less delay_frames, will have
 * played at the open's rate. False when not pacing. Called with mu held. */
static bool pace_due(const capture_t *c, struct timespec *due) {
	if (!c->pace || !c->rate) return false;
	size_t ahead = c->paced > c->delay_frames ? c->paced - c->delay_frames : 0;
	uint64_t ns = (uint64_t)ahead * 1000000000ull / c->rate + (uint64_t)c->t0.tv_nsec;
	due->tv_sec = c->t0.tv_sec + (time_t)(ns / 1000000000ull);
	due->tv_nsec = (long)(ns % 1000000000ull);
	return true;
}

static out_open_t cap_open(output_t *o, const out_format_t *f) {
	capture_t *c = (capture_t *)o;
	out_open_t ok = OUT_EFORMAT;
	pthread_mutex_lock(&c->mu);
	bool rate_refused = false;
	for (int i = 0; i < c->nreject_rates; i++) rate_refused |= c->reject_rates[i] == f->rate;
	if (c->fail_device || c->gone_device) {
		ok = c->fail_device ? OUT_EDEVICE : OUT_EGONE;
	} else if (!rate_refused && !(f->dop && c->reject_dop) &&
			   (f->container_bits >= 64 || !(c->reject_mask & (1ull << f->container_bits)))) {
		if (c->opens == c->cap_formats) {
			int cap = c->cap_formats ? c->cap_formats * 2 : 4;
			out_format_t *nf = realloc(c->formats, (size_t)cap * sizeof *nf);
			if (!nf) {
				ok = OUT_EDEVICE;
				goto out;
			}
			c->formats = nf;
			c->cap_formats = cap;
		}
		c->formats[c->opens++] = *f;
		c->channels = f->channels;
		c->is_open = true;
		c->drained = false;
		c->since = 0;
		c->rate = f->rate;
		pace_from_now(c);
		ok = OUT_OK;
	}
out:
	pthread_mutex_unlock(&c->mu);
	return ok;
}

static long cap_write(output_t *o, const int32_t *frames, long n) {
	capture_t *c = (capture_t *)o;
	long done = 0;
	pthread_mutex_lock(&c->mu);
	if (!c->is_open || c->fail_writes || c->gone_writes) {
		long r = c->is_open && !c->fail_writes ? OUT_WRITE_GONE : -1;
		pthread_mutex_unlock(&c->mu);
		return r;
	}
	while (done < n) {
		long chunk = n - done;
		if (c->gated) {
			if (c->frames >= c->gate_frames) {
				c->blocked++;
				pthread_cond_broadcast(&c->blocked_cv);
				pthread_cond_wait(&c->cv, &c->mu);
				c->blocked--;
				continue;
			}
			if ((size_t)chunk > c->gate_frames - c->frames) {
				chunk = (long)(c->gate_frames - c->frames);
			}
		}
		size_t ch = (size_t)c->channels;
		size_t want = (c->frames + (size_t)chunk) * ch;
		if (want > c->cap_samples) {
			size_t cap = c->cap_samples ? c->cap_samples : 4096;
			while (cap < want) cap *= 2;
			int32_t *ns = realloc(c->samples, cap * sizeof *ns);
			if (!ns) {
				done = -1;
				break;
			}
			c->samples = ns;
			c->cap_samples = cap;
		}
		memcpy(c->samples + c->frames * ch, frames + (size_t)done * ch,
			   (size_t)chunk * ch * sizeof *frames);
		c->frames += (size_t)chunk;
		c->since += (size_t)chunk;
		c->paced += (size_t)chunk;
		c->drained = false;
		done += chunk;
	}
	struct timespec due;
	bool wait = done > 0 && pace_due(c, &due);
	pthread_mutex_unlock(&c->mu);
	while (wait && clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &due, NULL) == EINTR) {
	}
	return done;
}

/* The last delay_frames frames written since the stream (re)started are
 * "queued, not yet heard": delay reports them, drop discards them from the
 * record, and drain plays them (keeps them). */
static size_t queued(const capture_t *c) {
	return c->since < c->delay_frames ? c->since : c->delay_frames;
}

static long cap_delay(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->delay_calls++;
	long d = (long)queued(c);
	pthread_mutex_unlock(&c->mu);
	return d;
}

static void cap_drop(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	if (c->is_open) c->drops++;
	c->frames -= queued(c);
	c->drained = false;
	c->since = 0;
	pace_from_now(c);
	pthread_mutex_unlock(&c->mu);
}

/* All but keep of the queue go from the record, as a drop takes it all; the
 * queue is then keep, and pacing goes on as if what went had never been
 * written, so the writes that follow fill the queue again at once. */
static long cap_rewind(output_t *o, long keep) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	size_t q = queued(c), k = keep > 0 ? (size_t)keep : 0, n = 0;
	if (c->is_open && !c->reject_rewind && q > k) {
		n = q - k;
		c->frames -= n;
		c->since = k;
		c->paced = c->paced > n ? c->paced - n : 0;
		c->drained = false;
		c->rewinds++;
	}
	pthread_mutex_unlock(&c->mu);
	return (long)n;
}

static bool cap_splice(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	bool ok = c->is_open && c->can_splice;
	if (ok) {
		size_t n = queued(c);
		c->splices++;
		c->frames -= n;
		c->since = 0;
		c->paced = c->paced > n ? c->paced - n : 0;
		c->drained = false;
	}
	pthread_mutex_unlock(&c->mu);
	return ok;
}

static void cap_drain(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->drains++;
	c->drained = true;
	c->since = 0;
	pace_from_now(c);
	pthread_mutex_unlock(&c->mu);
}

static void cap_close(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	if (c->is_open) {
		c->is_open = false;
		c->closes++;
		if (c->drained) c->drained_closes++;
	}
	c->since = 0;
	pthread_mutex_unlock(&c->mu);
}

static void cap_destroy(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_cond_destroy(&c->blocked_cv);
	pthread_cond_destroy(&c->cv);
	pthread_mutex_destroy(&c->mu);
	free(c->samples);
	free(c->formats);
	free(c);
}

static const struct output_ops capture_ops = {
	.open = cap_open,
	.write = cap_write,
	.delay = cap_delay,
	.queued = cap_delay,
	.drop = cap_drop,
	.drain = cap_drain,
	.close = cap_close,
	.destroy = cap_destroy,
	.rewind = cap_rewind,
	.splice = cap_splice,
};

output_t *output_capture_create(void) {
	capture_t *c = calloc(1, sizeof *c);
	if (!c) return NULL;
	c->base.ops = &capture_ops;
	c->channels = 2;
	pthread_mutex_init(&c->mu, NULL);
	pthread_cond_init(&c->cv, NULL);
	pthread_condattr_t attr;
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	pthread_cond_init(&c->blocked_cv, &attr);
	pthread_condattr_destroy(&attr);
	return &c->base;
}

const int32_t *output_capture_frames(output_t *o, size_t *frames, int *channels) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	*frames = c->frames;
	*channels = c->channels;
	const int32_t *p = c->samples;
	pthread_mutex_unlock(&c->mu);
	return p;
}

int output_capture_opens(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->opens;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_closes(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->closes;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_drains(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->drains;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_delay_calls(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->delay_calls;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_drops(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->drops;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_splices(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->splices;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_rewinds(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->rewinds;
	pthread_mutex_unlock(&c->mu);
	return n;
}

int output_capture_drained_closes(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	int n = c->drained_closes;
	pthread_mutex_unlock(&c->mu);
	return n;
}

out_format_t output_capture_format(output_t *o, int open_index) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	out_format_t f = c->formats[open_index];
	pthread_mutex_unlock(&c->mu);
	return f;
}

void output_capture_set_gate(output_t *o, size_t max_frames) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->gated = true;
	c->gate_frames = max_frames;
	pthread_cond_broadcast(&c->cv); /* a writer parked below a raised limit goes on */
	pthread_mutex_unlock(&c->mu);
}

void output_capture_release(output_t *o) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->gated = false;
	pthread_cond_broadcast(&c->cv);
	pthread_mutex_unlock(&c->mu);
}

void output_capture_reject_bits(output_t *o, int container_bits) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	if (container_bits >= 0 && container_bits < 64) c->reject_mask |= 1ull << container_bits;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_reject_dop(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->reject_dop = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_reject_rate(output_t *o, uint32_t rate) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	if (c->nreject_rates < (int)(sizeof c->reject_rates / sizeof *c->reject_rates))
		c->reject_rates[c->nreject_rates++] = rate;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_fail_device(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->fail_device = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_gone_device(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->gone_device = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_fail_writes(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->fail_writes = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_gone_writes(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->gone_writes = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_set_pace(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->pace = on;
	pace_from_now(c);
	pthread_mutex_unlock(&c->mu);
}

void output_capture_reject_rewind(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->reject_rewind = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_set_splice(output_t *o, bool on) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->can_splice = on;
	pthread_mutex_unlock(&c->mu);
}

void output_capture_set_delay(output_t *o, long frames) {
	capture_t *c = (capture_t *)o;
	pthread_mutex_lock(&c->mu);
	c->delay_frames = frames > 0 ? (size_t)frames : 0;
	pthread_mutex_unlock(&c->mu);
}

bool output_capture_wait_blocked(output_t *o, int timeout_ms) {
	capture_t *c = (capture_t *)o;
	struct timespec dl;
	clock_gettime(CLOCK_MONOTONIC, &dl);
	dl.tv_sec += timeout_ms / 1000;
	dl.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
	if (dl.tv_nsec >= 1000000000L) {
		dl.tv_sec++;
		dl.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&c->mu);
	while (c->blocked == 0) {
		if (pthread_cond_timedwait(&c->blocked_cv, &c->mu, &dl) != 0) break;
	}
	bool blocked = c->blocked > 0;
	pthread_mutex_unlock(&c->mu);
	return blocked;
}
