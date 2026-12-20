#include "src/engine/output_router.h"

#include <stdatomic.h>
#include <stdlib.h>

/* The ops all run on the engine thread; only `want_bt` is set from others.
 * `cur` changes at an open alone, so whatever was opened is what is written
 * to, dropped and closed. Which ops table is in use follows cur, so that the
 * engine sees cur's pause_close_ms, or none (its own config's). */
typedef struct {
	output_t base;
	output_t *dac, *bt;
	output_t *cur;
	bool open; /* cur is open */
	atomic_bool want_bt;
} router_t;

static const struct output_ops router_ops, router_ops_close;

static out_open_t router_open(output_t *o, const out_format_t *f) {
	router_t *r = (router_t *)o;
	output_t *next = atomic_load(&r->want_bt) && r->bt ? r->bt : r->dac;
	if (r->open && next != r->cur) r->cur->ops->close(r->cur); /* the engine closes first; in case */
	r->cur = next;
	r->base.ops = next->ops->pause_close_ms ? &router_ops_close : &router_ops;
	out_open_t res = next->ops->open(next, f);
	r->open = res == OUT_OK;
	return res;
}

static long router_write(output_t *o, const int32_t *frames, long n) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->write(cur, frames, n);
}

static long router_queued(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->queued ? cur->ops->queued(cur) : 0;
}

static long router_delay(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->delay(cur);
}

static void router_drop(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	cur->ops->drop(cur);
}

/* cur's, if it has one (Bluetooth has none). */
static long router_rewind(output_t *o, long keep) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->rewind ? cur->ops->rewind(cur, keep) : 0;
}

static bool router_splice(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->splice && cur->ops->splice(cur);
}

static long router_latency(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->latency ? cur->ops->latency(cur) : cur->ops->delay(cur);
}

static void router_drain(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	cur->ops->drain(cur);
}

static void router_close(output_t *o) {
	router_t *r = (router_t *)o;
	r->cur->ops->close(r->cur);
	r->open = false;
}

static void router_destroy(output_t *o) {
	router_t *r = (router_t *)o;
	if (!r) return;
	r->dac->ops->destroy(r->dac);
	if (r->bt) r->bt->ops->destroy(r->bt);
	free(r);
}

static uint32_t router_pause_close_ms(output_t *o) {
	output_t *cur = ((router_t *)o)->cur;
	return cur->ops->pause_close_ms(cur);
}

static const struct output_ops router_ops = {
	.open = router_open,
	.write = router_write,
	.delay = router_delay,
	.queued = router_queued,
	.drop = router_drop,
	.drain = router_drain,
	.close = router_close,
	.destroy = router_destroy,
	.rewind = router_rewind,
	.splice = router_splice,
	.latency = router_latency,
};

static const struct output_ops router_ops_close = {
	.open = router_open,
	.write = router_write,
	.delay = router_delay,
	.queued = router_queued,
	.drop = router_drop,
	.drain = router_drain,
	.close = router_close,
	.destroy = router_destroy,
	.pause_close_ms = router_pause_close_ms,
	.rewind = router_rewind,
	.splice = router_splice,
	.latency = router_latency,
};

output_t *output_router_create(output_t *dac, output_t *bt) {
	if (!dac) return NULL;
	router_t *r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->dac = dac;
	r->bt = bt;
	r->cur = dac;
	r->base.ops = dac->ops->pause_close_ms ? &router_ops_close : &router_ops;
	atomic_init(&r->want_bt, false);
	return &r->base;
}

void output_router_target(output_t *router, bool bt) {
	atomic_store(&((router_t *)router)->want_bt, bt);
}
