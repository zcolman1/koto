#include "src/app/dacpump.h"
#include "tests/unit/test.h"

/* A fake node and a simulated clock. The source follows a script of
 * segments, each until a time: data at the segment's rate (as a host sends
 * it: frames accrue in real time and a read takes what has accrued, up to
 * max), nothing (reads return 0) or no host (-1). rate() is the segment's
 * rate; a segment with rate 0 still sends data, at 48 kHz (a format the
 * node reports as 0, such as DSD). Time moves only by the waits the pump
 * returns. */

enum { F_NONE, F_NOHOST, F_DATA };

typedef struct {
	uint64_t until;
	int reads;
	uint32_t rate;
} seg_t;

typedef struct {
	const seg_t *script;
	int nseg;
	uint64_t now;       /* the simulated clock */
	uint64_t last_read; /* data accrues from the later of this and the segment's start */
	uint64_t accrued;   /* frames * 1000 not yet read */
	uint32_t next;      /* the index of the next frame sent */
	long first_read;    /* frames in the first read that returned data */
	int reads;          /* read calls */
} fake_t;

static int seg_at(const fake_t *f, uint64_t t) {
	int i = 0;
	while (i < f->nseg - 1 && t >= f->script[i].until) i++;
	return i;
}

static uint64_t seg_start(const fake_t *f, int i) {
	return i ? f->script[i - 1].until : 0;
}

/* The frame the fake sends as number k: arbitrary 32-bit values, low bits
 * set, so any conversion on the way would show. */
static int32_t sample(uint32_t k, int ch) {
	return (int32_t)((k * 2u + (uint32_t)ch) * 0x9E3779B1u);
}

static long fake_read(void *ud, int32_t *frames, long max_frames) {
	fake_t *f = ud;
	f->reads++;
	int i = seg_at(f, f->now);
	const seg_t *s = &f->script[i];
	uint64_t from = f->last_read > seg_start(f, i) ? f->last_read : seg_start(f, i);
	f->last_read = f->now;
	if (s->reads != F_DATA) {
		f->accrued = 0;
		return s->reads == F_NOHOST ? -1 : 0;
	}
	f->accrued += (f->now - from) * (s->rate ? s->rate : 48000);
	long n = (long)(f->accrued / 1000);
	if (n > max_frames) n = max_frames;
	f->accrued -= (uint64_t)n * 1000;
	for (long j = 0; j < n; j++) {
		frames[j * 2] = sample(f->next, 0);
		frames[j * 2 + 1] = sample(f->next, 1);
		f->next++;
	}
	if (n > 0 && f->first_read == 0) f->first_read = n;
	return n;
}

static uint32_t fake_rate(void *ud) {
	fake_t *f = ud;
	return f->script[seg_at(f, f->now)].rate;
}

static void fake_init(fake_t *f, const seg_t *script, int nseg) {
	*f = (fake_t){.script = script, .nseg = nseg};
}

static dacpump_t *pump(fake_t *f, output_t *o) {
	dacpump_src_t src = {.read = fake_read, .rate = fake_rate, .ud = f};
	return dacpump_create(&src, o);
}

/* Steps until the clock reaches until: the last step runs before it. */
static void run_until(dacpump_t *p, fake_t *f, uint64_t until) {
	int guard = 0;
	while (f->now < until && guard++ < 1000000) f->now += dacpump_step(p, f->now);
	CHECK(guard < 1000000);
}

static dacpump_status_t status(const dacpump_t *p) {
	dacpump_status_t s;
	dacpump_status(p, &s);
	return s;
}

static size_t written(output_t *o) {
	size_t n;
	int ch;
	output_capture_frames(o, &n, &ch);
	return n;
}

/* Everything captured is the fake's frames from number first on, in order. */
static bool captured_from(output_t *o, uint32_t first) {
	size_t n;
	int ch;
	const int32_t *s = output_capture_frames(o, &n, &ch);
	if (ch != 2) return false;
	for (size_t i = 0; i < n; i++) {
		uint32_t k = first + (uint32_t)i;
		if (s[i * 2] != sample(k, 0) || s[i * 2 + 1] != sample(k, 1)) return false;
	}
	return true;
}

static void test_dacpump_stream(void) {
	static const seg_t script[] = {{1000, F_NONE, 48000}, {3000, F_DATA, 48000}, {UINT64_MAX, F_NONE, 48000}};
	fake_t f;
	fake_init(&f, script, 3);
	output_t *o = output_capture_create();
	dacpump_t *p = pump(&f, o);
	CHECK(!dacpump_changed(p));
	CHECK(status(p).phase == DP_IDLE);
	/* Idle: a read every 100 ms. */
	for (int i = 0; i < 10; i++) {
		CHECK(dacpump_step(p, f.now) == DP_IDLE_MS);
		f.now += DP_IDLE_MS;
	}
	CHECK(f.reads == 10);
	CHECK(output_capture_opens(o) == 0);
	run_until(p, &f, 2000);
	CHECK(f.first_read > 0);
	CHECK(output_capture_opens(o) == 1);
	out_format_t want = {48000, 2, 24, false};
	out_format_t got = output_capture_format(o, 0);
	CHECK(out_format_equal(&got, &want));
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_STREAMING && s.rate == 48000 && !s.refused && !s.no_host);
	CHECK(dacpump_changed(p));
	CHECK(!dacpump_changed(p));
	/* The first read dropped, everything after it written bit for bit. */
	CHECK(written(o) > 0);
	CHECK(written(o) == f.next - (uint32_t)f.first_read);
	CHECK(captured_from(o, (uint32_t)f.first_read));
	/* Streaming: the reads come at least every 5 ms. */
	int reads = f.reads;
	run_until(p, &f, 2500);
	CHECK(f.reads - reads >= 500 / DP_GAP_MS);
	CHECK(written(o) == f.next - (uint32_t)f.first_read);
	dacpump_destroy(p);
	CHECK(output_capture_closes(o) == 1);
	o->ops->destroy(o);
}

static void test_dacpump_rate_change(void) {
	static const seg_t script[] = {
		{1000, F_NONE, 48000}, {2000, F_DATA, 48000}, {3000, F_DATA, 96000}, {UINT64_MAX, F_NONE, 96000}};
	fake_t f;
	fake_init(&f, script, 4);
	output_t *o = output_capture_create();
	dacpump_t *p = pump(&f, o);
	run_until(p, &f, 2000);
	CHECK(output_capture_opens(o) == 1);
	CHECK(dacpump_changed(p));
	/* Seen within the 100 ms check. */
	run_until(p, &f, 2000 + DP_RATE_CHECK_MS + 1);
	CHECK(output_capture_closes(o) == 1);
	CHECK(output_capture_opens(o) == 2);
	out_format_t want = {96000, 2, 24, false};
	out_format_t got = output_capture_format(o, 1);
	CHECK(out_format_equal(&got, &want));
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_STREAMING && s.rate == 96000 && !s.refused);
	CHECK(dacpump_changed(p));
	run_until(p, &f, 3000);
	CHECK(output_capture_opens(o) == 2);
	CHECK(written(o) == f.next - (uint32_t)f.first_read);
	CHECK(captured_from(o, (uint32_t)f.first_read));
	dacpump_destroy(p);
	o->ops->destroy(o);
}

static void test_dacpump_stop_and_hold(void) {
	static const seg_t script[] = {{1000, F_NONE, 48000}, {3000, F_DATA, 48000}, {10000, F_NONE, 48000},
								   {11000, F_DATA, 48000}, {UINT64_MAX, F_NONE, 48000}};
	fake_t f;
	fake_init(&f, script, 5);
	output_t *o = output_capture_create();
	dacpump_t *p = pump(&f, o);
	/* The last data is read within 5 ms of 3000. */
	run_until(p, &f, 3000 + DP_STOP_MS - DP_GAP_MS - 1);
	CHECK(status(p).phase == DP_STREAMING);
	run_until(p, &f, 3000 + DP_STOP_MS + 1);
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_HELD && s.rate == 48000);
	CHECK(dacpump_changed(p));
	CHECK(output_capture_opens(o) == 1 && output_capture_closes(o) == 0);
	CHECK(output_capture_drains(o) == 1); /* not left to run dry */
	/* Held: a read every 100 ms. */
	int reads = f.reads;
	run_until(p, &f, 9000);
	CHECK(f.reads - reads <= (9000 - 4500) / DP_IDLE_MS + 1);
	/* Data again at 10 s, at the same rate: written on, no new open. */
	size_t before = written(o);
	run_until(p, &f, 10000 + DP_IDLE_MS + 1);
	CHECK(status(p).phase == DP_STREAMING);
	run_until(p, &f, 11000);
	CHECK(output_capture_opens(o) == 1 && output_capture_closes(o) == 0);
	CHECK(written(o) > before);
	/* Stopped again; closed 30 s later. */
	run_until(p, &f, 11000 + DP_STOP_MS + DP_CLOSE_MS - DP_GAP_MS - 1);
	CHECK(status(p).phase == DP_HELD);
	CHECK(output_capture_closes(o) == 0 && output_capture_drains(o) == 2);
	run_until(p, &f, 11000 + DP_STOP_MS + DP_CLOSE_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_IDLE && s.rate == 0);
	CHECK(output_capture_closes(o) == 1);
	dacpump_destroy(p);
	CHECK(output_capture_closes(o) == 1);
	o->ops->destroy(o);
}

static void test_dacpump_refused(void) {
	/* Rate 0 (DSD, or not 32-bit), then 44100. */
	static const seg_t script[] = {
		{1000, F_NONE, 0}, {2000, F_DATA, 0}, {3000, F_DATA, 44100}, {UINT64_MAX, F_NONE, 44100}};
	fake_t f;
	fake_init(&f, script, 4);
	output_t *o = output_capture_create();
	dacpump_t *p = pump(&f, o);
	run_until(p, &f, 1500);
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_STREAMING && s.refused && s.rate == 0);
	int reads = f.reads;
	run_until(p, &f, 2000);
	CHECK(f.reads - reads >= 500 / DP_GAP_MS);
	CHECK(output_capture_opens(o) == 0 && written(o) == 0);
	run_until(p, &f, 2000 + DP_RATE_CHECK_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_STREAMING && !s.refused && s.rate == 44100);
	CHECK(output_capture_opens(o) == 1);
	CHECK(output_capture_format(o, 0).rate == 44100);
	run_until(p, &f, 3000);
	CHECK(written(o) > 0);
	dacpump_destroy(p);
	o->ops->destroy(o);

	/* A rate the DAC refuses (OUT_EFORMAT), then 44100. */
	static const seg_t script2[] = {
		{1000, F_NONE, 768000}, {2000, F_DATA, 768000}, {3000, F_DATA, 44100}, {UINT64_MAX, F_NONE, 44100}};
	fake_init(&f, script2, 4);
	o = output_capture_create();
	output_capture_reject_rate(o, 768000);
	p = pump(&f, o);
	run_until(p, &f, 1500);
	s = status(p);
	CHECK(s.phase == DP_STREAMING && s.refused && s.rate == 768000);
	reads = f.reads;
	run_until(p, &f, 2000);
	CHECK(f.reads - reads >= 500 / DP_GAP_MS);
	CHECK(output_capture_opens(o) == 0 && written(o) == 0);
	run_until(p, &f, 2000 + DP_RATE_CHECK_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_STREAMING && !s.refused && s.rate == 44100);
	CHECK(output_capture_opens(o) == 1);
	run_until(p, &f, 3000);
	CHECK(written(o) > 0);
	dacpump_destroy(p);
	o->ops->destroy(o);

	/* A refused stream that stops has nothing to hold: idle again. */
	static const seg_t script3[] = {{1000, F_NONE, 0}, {2000, F_DATA, 0}, {UINT64_MAX, F_NONE, 0}};
	fake_init(&f, script3, 3);
	o = output_capture_create();
	p = pump(&f, o);
	run_until(p, &f, 2000);
	CHECK(status(p).refused);
	run_until(p, &f, 2000 + DP_STOP_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_IDLE && !s.refused && s.rate == 0);
	CHECK(output_capture_opens(o) == 0);
	dacpump_destroy(p);
	o->ops->destroy(o);
}

static void test_dacpump_no_host(void) {
	static const seg_t script[] = {{1000, F_NONE, 48000}, {2000, F_DATA, 48000}, {UINT64_MAX, F_NOHOST, 48000}};
	fake_t f;
	fake_init(&f, script, 3);
	output_t *o = output_capture_create();
	dacpump_t *p = pump(&f, o);
	run_until(p, &f, 2000);
	CHECK(status(p).phase == DP_STREAMING && !status(p).no_host);
	run_until(p, &f, 2000 + DP_STOP_MS - DP_GAP_MS - 1);
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_STREAMING && s.no_host);
	run_until(p, &f, 2000 + DP_STOP_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_HELD && s.no_host);
	CHECK(output_capture_closes(o) == 0);
	run_until(p, &f, 2000 + DP_STOP_MS + DP_CLOSE_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_IDLE && s.no_host);
	CHECK(output_capture_closes(o) == 1);
	dacpump_destroy(p);
	o->ops->destroy(o);
}

/* An output that records the time of every open, then forwards to a capture. */
typedef struct {
	output_t base;
	output_t *inner;
	const uint64_t *clock;
	int opens;
	uint64_t at[64];
} timed_t;

static out_open_t timed_open(output_t *o, const out_format_t *f) {
	timed_t *t = (timed_t *)o;
	if (t->opens < 64) t->at[t->opens] = *t->clock;
	t->opens++;
	return t->inner->ops->open(t->inner, f);
}
static long timed_write(output_t *o, const int32_t *frames, long n) {
	timed_t *t = (timed_t *)o;
	return t->inner->ops->write(t->inner, frames, n);
}
static void timed_close(output_t *o) {
	timed_t *t = (timed_t *)o;
	t->inner->ops->close(t->inner);
}
static const struct output_ops timed_ops = {.open = timed_open, .write = timed_write, .close = timed_close};

static void test_dacpump_busy_retry(void) {
	static const seg_t script[] = {{1000, F_NONE, 48000}, {UINT64_MAX, F_DATA, 48000}};
	fake_t f;
	fake_init(&f, script, 2);
	output_t *o = output_capture_create();
	timed_t t = {.base = {&timed_ops}, .inner = o, .clock = &f.now};
	output_capture_fail_device(o, true);
	dacpump_t *p = pump(&f, &t.base);
	run_until(p, &f, 1400);
	CHECK(t.opens >= 2);
	for (int i = 1; i < t.opens && i < 64; i++) CHECK(t.at[i] - t.at[i - 1] == DP_OPEN_RETRY_GAP_MS);
	CHECK(output_capture_opens(o) == 0 && written(o) == 0);
	CHECK(!status(p).refused);
	/* The card is free: the next try opens. */
	output_capture_fail_device(o, false);
	uint64_t next = t.at[t.opens - 1] + DP_OPEN_RETRY_GAP_MS;
	run_until(p, &f, next + 1);
	CHECK(output_capture_opens(o) == 1);
	CHECK(t.at[t.opens - 1] == next);
	CHECK(output_capture_format(o, 0).rate == 48000);
	dacpump_status_t s = status(p);
	CHECK(s.phase == DP_STREAMING && !s.refused && s.rate == 48000);
	run_until(p, &f, next + 500);
	CHECK(written(o) > 0);
	dacpump_destroy(p);
	o->ops->destroy(o);

	/* Still busy after 2 s: refused, and the reads go on. */
	fake_init(&f, script, 2);
	o = output_capture_create();
	t = (timed_t){.base = {&timed_ops}, .inner = o, .clock = &f.now};
	output_capture_fail_device(o, true);
	p = pump(&f, &t.base);
	run_until(p, &f, 1000 + DP_IDLE_MS + 1);
	CHECK(t.opens == 1);
	uint64_t first = t.at[0];
	run_until(p, &f, first + DP_OPEN_RETRY_MS - 1);
	CHECK(!status(p).refused);
	run_until(p, &f, first + DP_OPEN_RETRY_MS + 1);
	s = status(p);
	CHECK(s.phase == DP_STREAMING && s.refused && s.rate == 48000);
	CHECK(t.opens == DP_OPEN_RETRY_MS / DP_OPEN_RETRY_GAP_MS + 1);
	int opens = t.opens, reads = f.reads;
	run_until(p, &f, first + DP_OPEN_RETRY_MS + 1000);
	CHECK(t.opens == opens);
	CHECK(f.reads - reads >= 1000 / DP_GAP_MS);
	CHECK(written(o) == 0);
	dacpump_destroy(p);
	o->ops->destroy(o);
}

/* The DSP: with an EQ on, the stream is processed (at 1x whatever the settings' speed, so frame for frame) and
 * dithered to the 24-bit container; with it off again, after the fade, bit for bit. */
static void test_dacpump_eq(void) {
	static const seg_t script[] = {{100, F_NONE, 48000}, {UINT64_MAX, F_DATA, 48000}};
	fake_t f;
	fake_init(&f, script, 2);
	output_t *o = output_capture_create();
	dsp_settings_t s = dsp_settings_neutral();
	s.eq.enabled = true;
	s.eq.bands[0] = (dsp_eq_band_t){.enabled = true, .type = DSP_EQ_PEAK, .hz = 1000, .gain_tdb = 60, .q_x100 = 100};
	s.rg = RG_TRACK;     /* ignored: a relay has no tags */
	s.speed_x100 = 200;  /* ignored: 1x */
	dacpump_set_dsp(&s);
	dacpump_t *p = pump(&f, o);
	run_until(p, &f, 500);
	uint32_t first = (uint32_t)f.first_read;
	CHECK(written(o) > 0);
	CHECK(written(o) == f.next - first);
	CHECK(!captured_from(o, first));
	size_t n;
	int ch;
	const int32_t *c = output_capture_frames(o, &n, &ch);
	bool dithered = true;
	for (size_t i = 0; i < n * 2; i++) dithered = dithered && (c[i] & 0xff) == 0;
	CHECK(dithered);
	/* Off: 100 ms on (well past the 20 ms fade), the samples are the source's. */
	size_t off_at = written(o);
	dsp_settings_t neutral = dsp_settings_neutral();
	dacpump_set_dsp(&neutral);
	run_until(p, &f, 800);
	c = output_capture_frames(o, &n, &ch);
	size_t from = off_at + 48000 / 10;
	CHECK(n > from);
	bool exact = true;
	for (size_t i = from; i < n; i++) {
		uint32_t k = first + (uint32_t)i;
		exact = exact && c[i * 2] == sample(k, 0) && c[i * 2 + 1] == sample(k, 1);
	}
	CHECK(exact);
	dacpump_destroy(p);
	o->ops->destroy(o);
}

void run_dacpump_tests(void) {
	RUN(test_dacpump_stream);
	RUN(test_dacpump_rate_change);
	RUN(test_dacpump_stop_and_hold);
	RUN(test_dacpump_refused);
	RUN(test_dacpump_no_host);
	RUN(test_dacpump_busy_retry);
	RUN(test_dacpump_eq);
}
