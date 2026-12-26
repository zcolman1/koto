#include "src/library/thumb_jpeg.h"

#include "src/core/uigate.h"
#include "src/library/thumb_square.h"

#include <errno.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <jpeglib.h>
#include <jerror.h>

/* libjpeg's error manager: a fatal error jumps back to decode with its code
 * in pub.msg_code. Warnings (a damaged or cut-short image) are only counted,
 * in pub.num_warnings, and no message is printed. */
typedef struct {
	struct jpeg_error_mgr pub; /* first: libjpeg sees this as cinfo->err */
	jmp_buf jump;
} error_mgr_t;

#define WINDOW (32 << 10) /* a file is read this much at a time */
/* The most scans of a progressive image: encoders write about 10. Each is a
 * pass over the whole image however few its bytes, so a damaged or hostile
 * file of thousands would decode for hours. */
#define SCANS_MAX 100

/* libjpeg's source manager over a thumb_src_t. */
typedef struct {
	struct jpeg_source_mgr pub; /* first: libjpeg sees this as cinfo->src */
	thumb_src_t src;
	uint64_t pos;    /* the next byte to hand over: 0..src.len */
	uint8_t *win;    /* a file's: WINDOW bytes */
	int err;         /* a failed read's errno */
	bool cut;        /* the file ended before src.len */
} source_t;

/* One decode, kept outside the function that calls setjmp, so that what it
 * holds is still known after a jump. */
typedef struct {
	thumb_jmem_t mem; /* (cinfo.client_data) */
	error_mgr_t err;
	source_t in;
	struct jpeg_progress_mgr progress;
	struct jpeg_decompress_struct cinfo;
	const atomic_bool *cancel;
	bool cancelled;
	bool header;     /* jpeg_read_header has returned */
	uint8_t *row;    /* one scanline */
	square_t square;
} decode_t;

static void error_exit(j_common_ptr cinfo) {
	longjmp(((error_mgr_t *)cinfo->err)->jump, 1);
}

static void output_message(j_common_ptr cinfo) {
	(void)cinfo;
}

static void source_nothing(j_decompress_ptr cinfo) {
	(void)cinfo;
}

/* The next window; past the end of the data an end-of-image marker, as
 * jpeg_mem_src gives (a cut image keeps what it has). A file that cannot be
 * read, or that shrank, ends the decode. */
static boolean source_fill(j_decompress_ptr cinfo) {
	static const JOCTET eoi[2] = {0xff, JPEG_EOI};
	source_t *in = (source_t *)cinfo->src;
	uint64_t left = in->src.len - in->pos;
	if (left == 0) {
		WARNMS(cinfo, JWRN_JPEG_EOF);
		in->pub.next_input_byte = eoi;
		in->pub.bytes_in_buffer = sizeof eoi;
		return TRUE;
	}
	if (in->src.data) {
		in->pub.next_input_byte = in->src.data + in->pos;
		in->pub.bytes_in_buffer = (size_t)left;
		in->pos = in->src.len;
		return TRUE;
	}
	ssize_t got;
	do
		got = pread(in->src.fd, in->win, left < WINDOW ? (size_t)left : WINDOW, (off_t)(in->src.offset + in->pos));
	while (got < 0 && errno == EINTR);
	if (got <= 0) {
		in->err = got < 0 ? errno : 0;
		in->cut = got == 0;
		ERREXIT(cinfo, JERR_INPUT_EOF);
	}
	in->pos += (uint64_t)got;
	in->pub.next_input_byte = in->win;
	in->pub.bytes_in_buffer = (size_t)got;
	return TRUE;
}

/* Past n bytes (a marker's: an embedded profile or thumbnail), unread where
 * they lie beyond the window. */
static void source_skip(j_decompress_ptr cinfo, long n) {
	source_t *in = (source_t *)cinfo->src;
	if (n <= 0)
		return;
	if ((size_t)n <= in->pub.bytes_in_buffer) {
		in->pub.next_input_byte += n;
		in->pub.bytes_in_buffer -= (size_t)n;
		return;
	}
	uint64_t more = (uint64_t)n - in->pub.bytes_in_buffer;
	in->pos = more < in->src.len - in->pos ? in->pos + more : in->src.len;
	in->pub.bytes_in_buffer = 0;
}

/* libjpeg calls it before every row of blocks it reads of a progressive
 * image, and before every scanline it gives: where a decode stops for a
 * cancel or too many scans, and waits for the UI. */
static void progress(j_common_ptr cinfo) {
	if (((j_decompress_ptr)cinfo)->output_scanline % 8 != 0) /* (0 while a progressive one is read) */
		return;
	decode_t *d = (decode_t *)((char *)cinfo->progress - offsetof(decode_t, progress));
	if (d->cancel && atomic_load(d->cancel)) {
		d->cancelled = true;
		longjmp(d->err.jump, 1);
	}
	if (d->cinfo.input_scan_number > SCANS_MAX)
		ERREXIT(cinfo, JERR_BAD_PROGRESSION);
	uigate_wait(THUMB_GATE_MS);
}

/* The result for the fatal error that ended d. */
static thumb_jpeg_result_t failure(const decode_t *d) {
	if (d->cancelled)
		return THUMB_JPEG_CANCELLED;
	if (d->in.err)
		return THUMB_JPEG_CANNOT_READ;
	if (d->in.cut)
		return THUMB_JPEG_CANNOT_DECODE;
	switch (d->err.pub.msg_code) {
	case JERR_NO_BACKING_STORE: /* over the RAM cap with nowhere to spill */
	case JERR_IMAGE_TOO_BIG:
	case JERR_WIDTH_OVERFLOW:
		return THUMB_JPEG_TOO_LARGE;
	case JERR_OUT_OF_MEMORY:
	case JERR_TFILE_CREATE:
	case JERR_TFILE_READ:
	case JERR_TFILE_WRITE:
	case JERR_TFILE_SEEK:
		return THUMB_JPEG_NO_MEMORY;
	default:
		return d->header ? THUMB_JPEG_CANNOT_DECODE : THUMB_JPEG_NOT_IMAGE;
	}
}

/* The coefficient memory a multi-scan image needs: what jdcoefct.c asks for,
 * one whole-image array of blocks a component, padded to its sampling
 * factors. */
static uint64_t coefficient_bytes(const struct jpeg_decompress_struct *c) {
	uint64_t sum = 0;
	for (int ci = 0; ci < c->num_components; ci++) {
		const jpeg_component_info *p = &c->comp_info[ci];
		uint64_t h = p->h_samp_factor, v = p->v_samp_factor;
		sum += (p->width_in_blocks + h - 1) / h * h * ((p->height_in_blocks + v - 1) / v * v) * sizeof(JBLOCK);
	}
	return sum;
}

/* The scale rule's N (of 8) for an image whose shorter side is s: the
 * smallest that leaves it at least min_side, or 8 if none does. */
static unsigned scale_num(unsigned s, int min_side) {
	unsigned n = 1;
	while (n < 8 && (s * n + 7) / 8 < (unsigned)min_side)
		n++;
	return n;
}

static thumb_jpeg_result_t decode(decode_t *d, int min_side, int max_side) {
	struct jpeg_decompress_struct *c = &d->cinfo;
	if (setjmp(d->err.jump))
		return failure(d);
	jpeg_create_decompress(c);
	c->src = &d->in.pub;
	if (jpeg_read_header(c, TRUE) != JPEG_HEADER_OK)
		return THUMB_JPEG_NOT_IMAGE;
	d->header = true;
	if (jpeg_has_multiple_scans(c) && coefficient_bytes(c) > THUMB_JPEG_SPILL_MAX)
		return THUMB_JPEG_TOO_LARGE;

	c->scale_num = scale_num(c->image_width < c->image_height ? c->image_width : c->image_height, min_side);
	c->scale_denom = 8;
	c->dct_method = JDCT_ISLOW;
	c->out_color_space = c->jpeg_color_space == JCS_CMYK || c->jpeg_color_space == JCS_YCCK ? JCS_CMYK : JCS_RGB;
	jpeg_calc_output_dimensions(c);
	const JDIMENSION w = c->output_width, h = c->output_height;
	if ((w < h ? w : h) > THUMB_JPEG_MAX_SIDE)
		return THUMB_JPEG_TOO_LARGE;
	const int comps = c->out_color_components;
	d->row = malloc((size_t)w * (size_t)comps);
	if (!d->row || !square_init(&d->square, w, h, max_side, false))
		return THUMB_JPEG_NO_MEMORY;

	/* Every scanline is decoded (libjpeg 9 cannot skip any). What follows the
	 * last one (up to the EOI) is not read. */
	c->progress = &d->progress;
	jpeg_start_decompress(c);
	while (c->output_scanline < h) {
		JDIMENSION y = c->output_scanline;
		JSAMPROW row = d->row;
		if (jpeg_read_scanlines(c, &row, 1) != 1)
			return THUMB_JPEG_CANNOT_DECODE;
		square_row(&d->square, d->row, comps, y, 0, false);
	}
	square_finish(&d->square);
	return THUMB_JPEG_OK;
}

static int64_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

thumb_jpeg_result_t thumb_jpeg_decode(const thumb_src_t *src, int min_side, int max_side, size_t ram_cap,
									  const char *spill_dir, const atomic_bool *cancel, uint8_t **rgb, int *side,
									  int *read_errno) {
	const int64_t t0 = now_ms();
	*rgb = NULL;
	*side = 0;
	if (read_errno)
		*read_errno = 0;
	if (src->len < 2)
		return THUMB_JPEG_NOT_IMAGE;
	decode_t d = {.mem = {.cap = ram_cap, .spill_dir = spill_dir}, .in = {.src = *src}, .cancel = cancel};
	if (!src->data && !(d.in.win = malloc(WINDOW)))
		return THUMB_JPEG_NO_MEMORY;
	d.in.pub = (struct jpeg_source_mgr){.init_source = source_nothing,
										.fill_input_buffer = source_fill,
										.skip_input_data = source_skip,
										.resync_to_restart = jpeg_resync_to_restart,
										.term_source = source_nothing};
	d.progress.progress_monitor = progress;
	d.cinfo.err = jpeg_std_error(&d.err.pub);
	d.err.pub.error_exit = error_exit;
	d.err.pub.output_message = output_message;
	d.cinfo.client_data = &d.mem; /* (before jpeg_create_decompress, which reads it) */
	thumb_jpeg_result_t r = decode(&d, min_side, max_side);
	jpeg_destroy_decompress(&d.cinfo); /* (closes, and so deletes, any spill file) */
	if (r == THUMB_JPEG_OK) {
		*rgb = d.square.out;
		*side = d.square.n;
		d.square.out = NULL;
	}
	if (r == THUMB_JPEG_CANNOT_READ && read_errno)
		*read_errno = d.in.err;
	square_free(&d.square);
	free(d.row);
	free(d.in.win);
	if (d.mem.stores) { /* one line a spilled cover */
		printf("thumb: spilled %.1f MB to the card, %lld ms\n", (double)d.mem.spill_bytes / 1e6,
			   (long long)(now_ms() - t0));
		fflush(stdout);
	}
	return r;
}
