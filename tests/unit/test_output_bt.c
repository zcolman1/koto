#include "src/engine/btsrc.h"
#include "src/engine/output.h"
#include "test.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tests/unit/btsrc_ref.h"

/* The private plug: bluealsa's PCM for the device, converted to the rate it
 * fixed at connect. */
static void test_bt_config_text(void) {
	char buf[256];
	int n = output_bt_config(buf, sizeof buf, "02:00:00:00:00:A1", 48000);
	CHECK(n > 0 && (size_t)n == strlen(buf));
	CHECK(strstr(buf, "pcm." OUTPUT_BT_PCM " ") == buf);
	CHECK(strstr(buf, "type plug") != NULL);
	CHECK(strstr(buf, "slave { pcm \"bluealsa:DEV=02:00:00:00:00:A1,PROFILE=a2dp\" rate 48000 }") != NULL);
	n = output_bt_config(buf, sizeof buf, "02:00:00:00:00:a1", 44100);
	CHECK(n > 0 && strstr(buf, "DEV=02:00:00:00:00:a1,PROFILE=a2dp\" rate 44100 }") != NULL);
}

/* Rate 0: no rate, the plug converts to whatever the PCM takes. */
static void test_bt_config_without_rate(void) {
	char buf[256];
	CHECK(output_bt_config(buf, sizeof buf, "02:00:00:00:00:A1", 0) > 0);
	CHECK(strstr(buf, "slave { pcm \"bluealsa:DEV=02:00:00:00:00:A1,PROFILE=a2dp\" }") != NULL);
	CHECK(strstr(buf, "rate") == NULL);
}

/* Only an address goes into the config text: nothing that could close the
 * string or add to the config. */
static void test_bt_config_refuses_bad_addresses(void) {
	char buf[256];
	CHECK(output_bt_config(buf, sizeof buf, NULL, 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "", 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "30:7A:D2:8E:41", 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "02:00:00:00:00:A1:00", 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "30:7A:D2:8E:41:1G", 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "02-00-00-00-00-A1", 48000) == -1);
	CHECK(output_bt_config(buf, sizeof buf, "30:7A:D2:8E:41:\"}", 48000) == -1);
}

static void test_bt_config_too_small(void) {
	char buf[32];
	CHECK(output_bt_config(buf, sizeof buf, "02:00:00:00:00:A1", 48000) == -1);
	CHECK(output_bt_config(buf, 0, "02:00:00:00:00:A1", 48000) == -1);
}

static void test_bt_retryable(void) {
	static const int yes[] = {EBUSY, EAGAIN, ENODEV, EIO, ETIMEDOUT, ECONNREFUSED};
	for (size_t i = 0; i < sizeof yes / sizeof *yes; i++) {
		CHECK(output_bt_retryable(yes[i]));
		CHECK(output_bt_retryable(-yes[i])); /* as alsa-lib returns them */
	}
	CHECK(!output_bt_retryable(EINVAL));
	CHECK(!output_bt_retryable(-EINVAL));
	CHECK(!output_bt_retryable(-ENOENT));
	CHECK(!output_bt_retryable(-ENOMEM));
	CHECK(!output_bt_retryable(0));
}

/* Write errors that mean the headset has gone (the engine pauses), and ones
 * that do not. */
static void test_bt_gone(void) {
	static const int yes[] = {ENODEV, ENOTCONN, ECONNRESET, ESHUTDOWN, EIO, EBADFD};
	for (size_t i = 0; i < sizeof yes / sizeof *yes; i++) {
		CHECK(output_bt_gone(yes[i]));
		CHECK(output_bt_gone(-yes[i]));
	}
	CHECK(!output_bt_gone(-EPIPE)); /* an underrun: opened again first */
	CHECK(!output_bt_gone(-EAGAIN));
	CHECK(!output_bt_gone(-EINVAL));
	CHECK(!output_bt_gone(0));
}

/* The level (dB, full scale 0) of frequency hz in the left channel of n
 * S16 stereo frames at rate. */
static double level_db(const int16_t *x, long n, double hz, double rate) {
	double w = 2.0 * M_PI * hz / rate, re = 0.0, im = 0.0;
	for (long i = 0; i < n; i++) {
		re += x[2 * i] * cos(w * (double)i);
		im -= x[2 * i] * sin(w * (double)i);
	}
	return 20.0 * log10(2.0 * sqrt(re * re + im * im) / (double)n / 32768.0);
}

/* 44100 -> 48000 (the link's rate): one second in, one second out; a tone
 * keeps its level, and the alias linear interpolation leaves (15 kHz ->
 * 18.9 kHz, about -15 dB there) is not heard. */
static void test_btsrc_converts_cleanly(void) {
	const long in_n = 44100, out_cap = 48100;
	int32_t *in = malloc((size_t)in_n * 2 * sizeof *in);
	int16_t *out = malloc((size_t)out_cap * 2 * sizeof *out);
	CHECK(in && out);
	for (double hz = 1000.0; hz <= 15000.0; hz += 14000.0) {
		for (long i = 0; i < in_n; i++) {
			int32_t v = (int32_t)lrint(0.5 * 2147483647.0 * sin(2.0 * M_PI * hz * (double)i / 44100.0));
			in[2 * i] = in[2 * i + 1] = v;
		}
		btsrc_t *s = btsrc_create(2, 44100, 48000);
		CHECK(s != NULL);
		long used = 0, n = 0;
		for (long at = 0; at < in_n; at += used) /* in pieces, as the output writes them */
			n += btsrc_process(s, in + 2 * at, in_n - at < 4096 ? in_n - at : 4096, &used, out + 2 * n, out_cap - n);
		CHECK(btsrc_latency(s) > 0);
		n += btsrc_flush(s, out + 2 * n, out_cap - n);
		CHECK(n >= 47998 && n <= 48002);
		CHECK(btsrc_latency(s) == 0);
		const int16_t *mid = out + 2 * 4000; /* past the start's edge */
		CHECK(fabs(level_db(mid, 40000, hz, 48000.0) - 20.0 * log10(0.5)) < 0.2);
		CHECK(level_db(mid, 40000, 48000.0 - (44100.0 - hz), 48000.0) < -80.0);
		btsrc_destroy(s);
	}
	CHECK(btsrc_create(3, 44100, 48000) == NULL && btsrc_create(2, 0, 48000) == NULL);
	/* a damaged header's rate: a table of 1260 x 768 taps, or over 768 kHz */
	CHECK(btsrc_create(2, 551285, 44100) == NULL && btsrc_create(2, 1000000, 48000) == NULL);
	free(in);
	free(out);
}

/* Every engine rate to every link rate gets a converter (none falls back to
 * the plug's linear one). */
static void test_btsrc_every_rate(void) {
	static const uint32_t ins[] = {8000, 11025, 16000, 22050, 32000, 44100, 48000, 88200, 96000, 176400, 192000};
	static const uint32_t links[] = {16000, 32000, 44100, 48000};
	for (size_t i = 0; i < sizeof ins / sizeof *ins; i++) {
		for (size_t k = 0; k < sizeof links / sizeof *links; k++) {
			if (ins[i] == links[k]) continue;
			btsrc_t *s = btsrc_create(2, ins[i], links[k]);
			if (!s) fprintf(stderr, "btsrc: no converter for %u -> %u\n", (unsigned)ins[i], (unsigned)links[k]);
			CHECK(s != NULL);
			btsrc_destroy(s);
		}
	}
}

/* The converter against the one it was made from (btsrc_ref.h), sample for
 * sample: full-scale noise and squares at the rates the links use, in pieces of
 * every size, with the room for the output running out, and the flush. */
static void test_btsrc_matches_reference(void) {
	static const struct {
		uint32_t in, out;
		int ch;
	} cases[] = {{44100, 48000, 2}, {44100, 48000, 1}, {48000, 44100, 2}, {96000, 48000, 2}, {192000, 44100, 2},
				 {176400, 48000, 2}, {8000, 48000, 2}, {11025, 32000, 1}, {192000, 16000, 1}, {22050, 44100, 2}};
	enum { IN = 9000, CAP = IN * 6 + 64 };
	int32_t *in = malloc((size_t)IN * 2 * sizeof *in);
	int16_t *a = malloc((size_t)CAP * 2 * sizeof *a), *b = malloc((size_t)CAP * 2 * sizeof *b);
	CHECK(in && a && b);
	uint32_t x = 12345;
	for (long i = 0; i < IN * 2; i++) {
		x = x * 1664525u + 1013904223u;
		in[i] = i % 4000 < 1000 ? (i / 74 & 1 ? INT32_MAX : INT32_MIN) : (int32_t)x;
	}
	for (size_t c = 0; c < sizeof cases / sizeof *cases; c++) {
		const int ch = cases[c].ch;
		btsrc_t *s = btsrc_create(ch, cases[c].in, cases[c].out);
		refsrc_t *r = refsrc_create(ch, cases[c].in, cases[c].out);
		CHECK(s && r);
		if (!s || !r) break;
		for (int round = 0; round < 2; round++) { /* again after the flush: it starts afresh */
			long at = 0, n = 0, steps = 0;
			while (at < IN) {
				x = x * 1664525u + 1013904223u;
				long k = (x >> 16) % 5 == 0 ? (long)((x >> 8) % 7) : (long)((x >> 8) % 3000);
				long cap = (x >> 4) % 3 == 0 ? (long)((x >> 12) % 200) : CAP - n;
				if (k > IN - at) k = IN - at;
				if (cap > CAP - n) cap = CAP - n;
				long ua = 0, ub = 0;
				long na = btsrc_process(s, in + at * ch, k, &ua, a + n * ch, cap);
				long nb = refsrc_process(r, in + at * ch, k, &ub, b + n * ch, cap);
				CHECK(na == nb && ua == ub);
				if (na != nb || ua != ub || ++steps > 100000) break;
				n += na;
				at += ua;
			}
			CHECK(at == IN);
			for (;;) {
				long cap = n % 2 ? 37 : 4096;
				if (cap > CAP - n) cap = CAP - n;
				long na = btsrc_flush(s, a + n * ch, cap), nb = refsrc_flush(r, b + n * ch, cap);
				CHECK(na == nb);
				if (na != nb || na == 0) break;
				n += na;
			}
			CHECK(n > 0 && memcmp(a, b, (size_t)n * (size_t)ch * sizeof *a) == 0);
		}
		btsrc_destroy(s);
		refsrc_destroy(r);
	}
	free(in);
	free(a);
	free(b);
}

/* A tail longer than the room given (8 -> 48 kHz can hold more than the
 * drain's chunk): the flush gives it in pieces, all of it, and forgets the
 * input only once it is out. */
static void test_btsrc_flush_in_pieces(void) {
	enum { IN = 3000, CAP = 64 };
	int32_t *in = calloc((size_t)IN * 2, sizeof *in);
	int16_t *out = malloc((size_t)(IN * 6 + 16) * 2 * sizeof *out);
	CHECK(in && out);
	btsrc_t *s = btsrc_create(2, 8000, 48000);
	CHECK(s != NULL);
	long used = 0, n = 0, m, flushes = 0;
	n = btsrc_process(s, in, IN, &used, out, IN * 6 + 16);
	CHECK(used == IN && btsrc_latency(s) > 0);
	while ((m = btsrc_flush(s, out, CAP)) > 0) {
		n += m;
		flushes++;
		if (m == CAP) CHECK(btsrc_latency(s) > 0); /* more to come */
	}
	CHECK(n == IN * 6);
	CHECK(flushes >= 2);
	CHECK(btsrc_latency(s) == 0);
	btsrc_destroy(s);
	free(in);
	free(out);
}

/* What this end holds, for the engine's pacing: the ring's frames at the link's rate, in the track's,
 * with what the converter holds; never the link's own latency (bluealsa's 150 ms on AirPods is in
 * delay only, and would keep the engine paced with the ring running dry). */
static void test_bt_queued_frames(void) {
	CHECK(output_bt_queued_frames(4800, 48000, 48000, 0) == 4800);
	CHECK(output_bt_queued_frames(48000, 44100, 48000, 0) == 44100);
	CHECK(output_bt_queued_frames(24000, 44100, 48000, 37) == 22050 + 37);
	CHECK(output_bt_queued_frames(4800, 96000, 48000, 12) == 9600 + 12);
	CHECK(output_bt_queued_frames(0, 44100, 48000, 0) == 0);
	CHECK(output_bt_queued_frames(-5, 44100, 48000, 3) == 3); /* an error from avail: an empty ring */
	CHECK(output_bt_queued_frames(4800, 44100, 0, 0) == 0);  /* not open */
}

/* The engine paces against an output only when it says what it holds (output.h, engine_pace). */
static void test_bt_offers_queued(void) {
	output_t *o = output_bt_create();
	CHECK(o != NULL);
	CHECK(o->ops->queued != NULL);
	if (o->ops->queued) CHECK(o->ops->queued(o) == 0); /* nothing open */
	o->ops->destroy(o);
}

void run_output_bt_tests(void) {
	RUN(test_bt_queued_frames);
	RUN(test_bt_offers_queued);
	RUN(test_btsrc_converts_cleanly);
	RUN(test_btsrc_every_rate);
	RUN(test_btsrc_matches_reference);
	RUN(test_btsrc_flush_in_pieces);
	RUN(test_bt_config_text);
	RUN(test_bt_config_without_rate);
	RUN(test_bt_config_refuses_bad_addresses);
	RUN(test_bt_config_too_small);
	RUN(test_bt_retryable);
	RUN(test_bt_gone);
}
