#include "src/device/btsink.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <alsa/asoundlib.h>

#define CHANNELS 2
#define FRAME_BYTES 4 /* stereo S16 */

struct btsink {
	snd_pcm_t *pcm; /* NULL on the fake */
	int fd;         /* the fake's FIFO; -1 on the real PCM */
	uint32_t rate;
	int16_t *buf; /* the S16 frames read, before they widen */
	long cap;     /* buf's size in frames */
	uint8_t carry[FRAME_BYTES]; /* the fake: a partial frame kept for the next read */
	size_t carried;
};

void btsink_widen(const int16_t *in, int32_t *out, size_t samples) {
	for (size_t i = 0; i < samples; i++) out[i] = (int32_t)((uint32_t)(uint16_t)in[i] << 16);
}

static btsink_t *make(uint32_t rate) {
	btsink_t *s = calloc(1, sizeof *s);
	if (s) {
		s->fd = -1;
		s->rate = rate;
	}
	return s;
}

static snd_pcm_t *open_pcm(const char *addr, uint32_t rate) {
	char name[96];
	/* The phone's volume scales the decoded stream; btdac owns the separate DAC level. */
	snprintf(name, sizeof name, "bluealsa:DEV=%s,PROFILE=a2dp,SOFTVOL=yes", addr);
	snd_pcm_hw_params_t *hw;
	snd_pcm_hw_params_alloca(&hw);
	snd_pcm_sw_params_t *sw;
	snd_pcm_sw_params_alloca(&sw);
	snd_pcm_t *pcm = NULL;
	const char *what = "open";
	int err = snd_pcm_open(&pcm, name, SND_PCM_STREAM_CAPTURE, SND_PCM_NONBLOCK);
	if (err < 0) goto fail;
	what = "hw_params_any";
	if ((err = snd_pcm_hw_params_any(pcm, hw)) < 0) goto fail;
	what = "access";
	if ((err = snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED)) < 0) goto fail;
	what = "format";
	if ((err = snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE)) < 0) goto fail;
	what = "channels";
	if ((err = snd_pcm_hw_params_set_channels(pcm, hw, CHANNELS)) < 0) goto fail;
	what = "rate";
	if ((err = snd_pcm_hw_params_set_rate(pcm, hw, rate, 0)) < 0) goto fail; /* exact */
	what = "hw_params";
	if ((err = snd_pcm_hw_params(pcm, hw)) < 0) goto fail;
	/* Start on the first read, which is what begins the capture. */
	what = "sw_params_current";
	if ((err = snd_pcm_sw_params_current(pcm, sw)) < 0) goto fail;
	what = "start_threshold";
	if ((err = snd_pcm_sw_params_set_start_threshold(pcm, sw, 1)) < 0) goto fail;
	what = "sw_params";
	if ((err = snd_pcm_sw_params(pcm, sw)) < 0) goto fail;
	return pcm;
fail:
	fprintf(stderr, "btsink: %s (%s, %u Hz): %s\n", what, name, rate, snd_strerror(err));
	if (pcm) snd_pcm_close(pcm);
	return NULL;
}

btsink_t *btsink_open(const char *addr, uint32_t rate) {
	if (!addr || !rate) return NULL;
	btsink_t *s = make(rate);
	if (!s) return NULL;
#ifndef R1_TARGET
	const char *dir = getenv("R1_BT_SINK");
	if (dir && *dir) {
		char path[512];
		snprintf(path, sizeof path, "%s/%s.pcm", dir, addr);
		/* Non-blocking: a FIFO fake must open with no writer. */
		s->fd = open(path, O_RDONLY | O_NONBLOCK);
		if (s->fd < 0) {
			fprintf(stderr, "btsink: %s: %s\n", path, strerror(errno)); /* as the PCM's reason */
			free(s);
			return NULL;
		}
		return s;
	}
#endif
	s->pcm = open_pcm(addr, rate);
	if (!s->pcm) {
		free(s);
		return NULL;
	}
	return s;
}

static long read_fake(btsink_t *s, long max_frames) {
	uint8_t *bytes = (uint8_t *)s->buf;
	memcpy(bytes, s->carry, s->carried);
	ssize_t got = read(s->fd, bytes + s->carried, (size_t)max_frames * FRAME_BYTES - s->carried);
	if (got < 0) return errno == EAGAIN || errno == EINTR ? 0 : -1;
	if (got == 0) return -1; /* the writer has gone */
	size_t total = s->carried + (size_t)got;
	s->carried = total % FRAME_BYTES;
	memcpy(s->carry, bytes + total - s->carried, s->carried);
	return (long)(total / FRAME_BYTES);
}

long btsink_read(btsink_t *s, int32_t *frames, long max_frames) {
	if (!s || max_frames <= 0) return 0;
	if (max_frames > s->cap) {
		int16_t *grown = realloc(s->buf, (size_t)max_frames * FRAME_BYTES);
		if (!grown) return -1;
		s->buf = grown;
		s->cap = max_frames;
	}
	long n;
	if (s->pcm) {
		snd_pcm_sframes_t got = snd_pcm_readi(s->pcm, s->buf, (snd_pcm_uframes_t)max_frames);
		if (got == -EAGAIN) return 0;
		if (got == -EPIPE) return snd_pcm_prepare(s->pcm) < 0 ? -1 : 0; /* an overrun */
		if (got < 0) return -1;
		n = got;
	} else {
		n = read_fake(s, max_frames);
	}
	if (n > 0) btsink_widen(s->buf, frames, (size_t)n * CHANNELS);
	return n;
}

uint32_t btsink_rate(const btsink_t *s) {
	return s ? s->rate : 0;
}

void btsink_close(btsink_t *s) {
	if (!s) return;
	if (s->pcm) snd_pcm_close(s->pcm);
	if (s->fd >= 0) close(s->fd);
	free(s->buf);
	free(s);
}
