/*
 * Copyright (c) 2011 Apple Inc. All rights reserved.
 *
 * @APPLE_APACHE_LICENSE_HEADER_START@
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 *
 * @APPLE_APACHE_LICENSE_HEADER_END@
 */

/* A C port of Apple's ALACDecoder.cpp: what changed is listed in
 * alac_frame.h. The bitstream is Apple's: the element loop, the order of the
 * header fields, the entropy decoder (dyn_decomp), the predictor (unpc_block)
 * and the stereo unmixing (unmix*, copyPredictorTo*) are called as Apple's
 * Decode() calls them. Apple's SCE and CPE cases are one routine here
 * (decode_element), since they differ only in the channel count. */

#include "src/decoders/alac_frame.h"

#include "third_party/alac/ALACBitUtilities.h"
#include "third_party/alac/aglib.h"
#include "third_party/alac/dplib.h"
#include "third_party/alac/matrixlib.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* matrix_dec.c writes 20- and 24-bit samples little-endian unless
 * ALACAudioTypes.h sets TARGET_RT_BIG_ENDIAN (PowerPC only); to_int32 reads
 * them that way. */
#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "alac_frame.c reads Apple's packed samples as little-endian"
#endif

#define MAX_FRAME_LENGTH 16384
/* kALACVersion (ALACAudioTypes.h, which this file does not include: its
 * 'alac' constants are multi-character). */
#define ALAC_VERSION 0
/* unpc_block reads and writes up to 32 entries whatever the frame's length
 * (dplib.h: "the i/o buffers must be at least" numactive, up to 31, + 1). */
#define MIN_BUFFER 32
/* Zero bytes after the packet's copy. Every read is checked against the
 * packet's end before it is made, or (headers) just after: what a check
 * cannot stop is a read of at most one element header past it (23 + 32 +
 * 16 + 2 x (16 + 31 x 16) bits, 137 bytes) plus BitBufferRead's 3-byte
 * look-ahead, or dyn_decomp's look-ahead past its limit (under 16 bytes). */
#define PAD 256

struct alac_dec {
	/* the ALACSpecificConfig */
	uint32_t frame_length, sample_rate;
	uint8_t bit_depth, pb, mb, kb, channels;
	uint16_t max_run;
	/* Apple's mMixBufferU, mMixBufferV and mPredictor (mShiftBuffer shares
	 * the predictor's memory, as in Apple's), max(frame_length, MIN_BUFFER)
	 * entries each */
	int32_t *mix[2], *predictor;
	uint16_t *shift;
	/* Apple's packed output for one packet: frame_length x channels samples
	 * of 2 (16-bit) or 3 (20, 24) or 4 (32) bytes */
	uint8_t *packed;
	/* the packet being decoded, with PAD zero bytes after it */
	uint8_t *pkt;
	size_t pkt_cap;
};

static uint32_t be32(const uint8_t *p) {
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void set_err(char *err, size_t errlen, const char *msg) {
	if (err && errlen)
		snprintf(err, errlen, "%s", msg);
}

/* Bits left before the packet's end; negative once a read went past it. */
static int64_t bits_left(const BitBuffer *b) {
	return (int64_t)(b->end - b->cur) * 8 - b->bitIndex;
}

void alac_dec_destroy(alac_dec_t *a) {
	if (!a)
		return;
	free(a->mix[0]);
	free(a->mix[1]);
	free(a->predictor);
	free(a->packed);
	free(a->pkt);
	free(a);
}

alac_dec_t *alac_dec_create(const uint8_t *cookie, size_t len, char *err, size_t errlen) {
	/* As Apple's Init(): skip a 'frma' atom, then an 'alac' atom's header
	 * (size, type, version and flags), when present. */
	if (cookie && len >= 12 && memcmp(cookie + 4, "frma", 4) == 0) {
		cookie += 12;
		len -= 12;
	}
	if (cookie && len >= 12 && memcmp(cookie + 4, "alac", 4) == 0) {
		cookie += 12;
		len -= 12;
	}
	if (!cookie || len < 24) {
		set_err(err, errlen, "ALAC config too short");
		return NULL;
	}
	/* frameLength, compatibleVersion, bitDepth, pb, mb, kb, numChannels,
	 * maxRun, maxFrameBytes and avgBitRate (not needed), sampleRate */
	uint32_t frame_length = be32(cookie);
	uint8_t depth = cookie[5], channels = cookie[9];
	char msg[80];
	if (cookie[4] > ALAC_VERSION) {
		snprintf(msg, sizeof msg, "ALAC version %u is not supported", cookie[4]);
		set_err(err, errlen, msg);
		return NULL;
	}
	if (depth != 16 && depth != 20 && depth != 24 && depth != 32) {
		snprintf(msg, sizeof msg, "%u-bit ALAC is not supported", depth);
		set_err(err, errlen, msg);
		return NULL;
	}
	if (channels < 1 || channels > 2) {
		snprintf(msg, sizeof msg, "%u-channel ALAC is not supported (stereo at most)", channels);
		set_err(err, errlen, msg);
		return NULL;
	}
	/* (set_ag_params computes (1u << kb) - 1; pb and mb are only multiplied) */
	if (cookie[8] > 31) {
		snprintf(msg, sizeof msg, "ALAC kb %u is out of range", cookie[8]);
		set_err(err, errlen, msg);
		return NULL;
	}
	if (frame_length < 1 || frame_length > MAX_FRAME_LENGTH) {
		snprintf(msg, sizeof msg, "ALAC packets of %u frames are not supported", (unsigned)frame_length);
		set_err(err, errlen, msg);
		return NULL;
	}

	alac_dec_t *a = calloc(1, sizeof *a);
	if (!a) {
		set_err(err, errlen, "out of memory");
		return NULL;
	}
	a->frame_length = frame_length;
	a->bit_depth = depth;
	a->pb = cookie[6];
	a->mb = cookie[7];
	a->kb = cookie[8];
	a->channels = channels;
	a->max_run = (uint16_t)(cookie[10] << 8 | cookie[11]);
	a->sample_rate = be32(cookie + 20);
	size_t n = frame_length > MIN_BUFFER ? frame_length : MIN_BUFFER;
	a->mix[0] = calloc(n, sizeof(int32_t));
	a->mix[1] = calloc(n, sizeof(int32_t));
	a->predictor = calloc(n, sizeof(int32_t));
	a->shift = (uint16_t *)a->predictor;
	a->packed = malloc((size_t)frame_length * channels * 4);
	if (!a->mix[0] || !a->mix[1] || !a->predictor || !a->packed) {
		set_err(err, errlen, "out of memory");
		alac_dec_destroy(a);
		return NULL;
	}
	return a;
}

uint32_t alac_dec_frame_length(const alac_dec_t *a) {
	return a->frame_length;
}

uint8_t alac_dec_channels(const alac_dec_t *a) {
	return a->channels;
}

uint8_t alac_dec_bit_depth(const alac_dec_t *a) {
	return a->bit_depth;
}

uint32_t alac_dec_sample_rate(const alac_dec_t *a) {
	return a->sample_rate;
}

/* Apple's FillElement(): skip a fill element's bytes. */
static bool fill_element(BitBuffer *bits) {
	/* 4-bit count or (4-bit + 8-bit count) if 4-bit count == 15
	 * - plus this weird -1 thing I still don't fully understand (Apple) */
	int32_t count = BitBufferReadSmall(bits, 4);
	if (count == 15)
		count += (int32_t)BitBufferReadSmall(bits, 8) - 1;
	if (bits_left(bits) < (int64_t)count * 8)
		return false;
	BitBufferAdvance(bits, (uint32_t)count * 8);
	return true;
}

/* Apple's DataStreamElement(): skip a data stream element's bytes. */
static bool data_stream_element(BitBuffer *bits) {
	BitBufferReadSmall(bits, 4); /* element_instance_tag */
	uint8_t align = BitBufferReadOne(bits);
	/* 8-bit count or (8-bit + 8-bit count) if 8-bit count == 255 */
	uint32_t count = BitBufferReadSmall(bits, 8);
	if (count == 255)
		count += BitBufferReadSmall(bits, 8);
	if (align)
		BitBufferByteAlign(bits, false);
	if (bits_left(bits) < (int64_t)count * 8)
		return false;
	BitBufferAdvance(bits, count * 8);
	return true;
}

/* One SCE (n = 1) or CPE (n = 2) element, after its tag, into channels
 * [channel, channel + n) of a->packed. *frames holds the frame count so far
 * (frame_length until a partial frame sets it); decoded says whether an
 * element already used it. False when the element is malformed. */
static bool decode_element(alac_dec_t *a, BitBuffer *bits, uint32_t n, uint32_t channel, uint32_t *frames,
                           bool decoded, long cap) {
	BitBuffer shift_bits = {0};
	int16_t coefs[2][32]; /* max possible size is 32 although NUMCOEPAIRS is the current limit */
	uint8_t num[2] = {0}, mode[2] = {0}, den_shift[2] = {0}, pb_factor[2] = {0};
	uint8_t mix_bits = 0;
	int8_t mix_res = 0;

	BitBufferReadSmall(bits, 4); /* element instance tag (Apple's mActiveElements, which nothing reads) */
	if (BitBufferRead(bits, 12) != 0) /* the 12 unused header bits */
		return false;
	/* the 1-bit "partial frame" flag, 2-bit "shift-off" flag & 1-bit "escape" flag */
	uint8_t header = (uint8_t)BitBufferRead(bits, 4);
	bool partial = header >> 3;
	uint32_t bytes_shifted = (header >> 1) & 3u;
	bool escape = header & 1;
	if (bytes_shifted == 3)
		return false;
	uint32_t count = *frames;
	if (partial) {
		count = BitBufferRead(bits, 16) << 16;
		count |= BitBufferRead(bits, 16);
	}
	if (count < 1 || count > a->frame_length || count > (uint64_t)cap || (decoded && count != *frames))
		return false;
	*frames = count;

	uint32_t chan_bits = a->bit_depth - bytes_shifted * 8 + (n - 1); /* a pair's side channel has one more */
	if (!escape) {
		/* compressed frame: the rest of the parameters */
		if (chan_bits < 1 || chan_bits > 32)
			return false;
		mix_bits = (uint8_t)BitBufferRead(bits, 8);
		mix_res = (int8_t)BitBufferRead(bits, 8);
		if (mix_bits > 31)
			return false;
		for (uint32_t c = 0; c < n; c++) {
			uint8_t h = (uint8_t)BitBufferRead(bits, 8);
			mode[c] = h >> 4;
			den_shift[c] = h & 0xfu;
			h = (uint8_t)BitBufferRead(bits, 8);
			pb_factor[c] = h >> 5;
			num[c] = h & 0x1fu;
			for (uint32_t i = 0; i < num[c]; i++)
				coefs[c][i] = (int16_t)BitBufferRead(bits, 16);
		}
		if (bits_left(bits) <= 0)
			return false;

		/* if shift active, skip the interleaved shifted values but remember where they start */
		if (bytes_shifted) {
			uint64_t skip = (uint64_t)bytes_shifted * 8 * n * count;
			if ((int64_t)skip > bits_left(bits))
				return false;
			shift_bits = *bits;
			BitBufferAdvance(bits, (uint32_t)skip);
		}

		/* decompress and run the predictor for each channel */
		for (uint32_t c = 0; c < n; c++) {
			if (bits_left(bits) <= 0)
				return false;
			/* dyn_decomp stops at byteSize bytes from where it starts:
			 * what is left, not the whole packet */
			bits->byteSize = (uint32_t)(bits->end - bits->cur);
			AGParamRec ag;
			set_ag_params(&ag, a->mb, (a->pb * pb_factor[c]) / 4, a->kb, count, count, a->max_run);
			uint32_t used;
			if (dyn_decomp(&ag, bits, a->predictor, (int32_t)count, (int32_t)chan_bits, &used) != 0)
				return false;
			if (mode[c] == 0) {
				unpc_block(a->predictor, a->mix[c], (int32_t)count, coefs[c], num[c], chan_bits, den_shift[c]);
			} else {
				/* the special "numActive == 31" mode can be done in-place */
				unpc_block(a->predictor, a->predictor, (int32_t)count, NULL, 31, chan_bits, 0);
				unpc_block(a->predictor, a->mix[c], (int32_t)count, coefs[c], num[c], chan_bits, den_shift[c]);
			}
		}
	} else {
		/* uncompressed frame: into the mix buffers, for the common output code */
		if (bytes_shifted)
			return false;
		chan_bits = a->bit_depth;
		if ((int64_t)chan_bits * n * count > bits_left(bits))
			return false;
		uint32_t shift = 32 - chan_bits;
		for (uint32_t i = 0; i < count; i++)
			for (uint32_t c = 0; c < n; c++) {
				/* (BitBufferRead reads at most 16 bits at a time) */
				if (chan_bits <= 16) {
					uint32_t v = BitBufferRead(bits, (uint8_t)chan_bits);
					a->mix[c][i] = (int32_t)(v << shift) >> shift;
				} else {
					uint32_t v = BitBufferRead(bits, 16);
					a->mix[c][i] = ((int32_t)(v << 16) >> shift) | (int32_t)BitBufferRead(bits, (uint8_t)(chan_bits - 16));
				}
			}
	}

	/* now read the shifted values into the shift buffer */
	if (bytes_shifted) {
		for (uint32_t i = 0; i < count * n; i++)
			a->shift[i] = (uint16_t)BitBufferRead(&shift_bits, (uint8_t)(bytes_shifted * 8));
	}

	/* un-mix the data and convert to the packed output format
	 * - note that mixRes = 0 means just interleave so we use that path for uncompressed frames */
	uint32_t stride = a->channels;
	int32_t frames_in = (int32_t)count;
	switch (a->bit_depth) {
	case 16: {
		int16_t *out16 = (int16_t *)a->packed + channel;
		if (n == 1)
			for (uint32_t i = 0; i < count; i++)
				out16[i * stride] = (int16_t)a->mix[0][i];
		else
			unmix16(a->mix[0], a->mix[1], out16, stride, frames_in, mix_bits, mix_res);
		break;
	}
	case 20: {
		uint8_t *out20 = a->packed + channel * 3;
		if (n == 1)
			copyPredictorTo20(a->mix[0], out20, stride, frames_in);
		else
			unmix20(a->mix[0], a->mix[1], out20, stride, frames_in, mix_bits, mix_res);
		break;
	}
	case 24: {
		uint8_t *out24 = a->packed + channel * 3;
		if (n == 2)
			unmix24(a->mix[0], a->mix[1], out24, stride, frames_in, mix_bits, mix_res, a->shift, (int32_t)bytes_shifted);
		else if (bytes_shifted)
			copyPredictorTo24Shift(a->mix[0], a->shift, out24, stride, frames_in, (int32_t)bytes_shifted);
		else
			copyPredictorTo24(a->mix[0], out24, stride, frames_in);
		break;
	}
	default: { /* 32 */
		int32_t *out32 = (int32_t *)a->packed + channel;
		if (n == 2)
			unmix32(a->mix[0], a->mix[1], out32, stride, frames_in, mix_bits, mix_res, a->shift, (int32_t)bytes_shifted);
		else if (bytes_shifted)
			copyPredictorTo32Shift(a->mix[0], a->shift, out32, stride, frames_in, (int32_t)bytes_shifted);
		else
			copyPredictorTo32(a->mix[0], out32, stride, frames_in);
		break;
	}
	}
	return true;
}

/* Apple's packed samples (n of them) to left-justified int32. */
static void to_int32(const alac_dec_t *a, int32_t *out, size_t n) {
	switch (a->bit_depth) {
	case 16: {
		const int16_t *in = (const int16_t *)a->packed;
		for (size_t i = 0; i < n; i++)
			out[i] = (int32_t)((uint32_t)(uint16_t)in[i] << 16);
		break;
	}
	case 20: /* (left-justified in 24 bits) */
	case 24: {
		const uint8_t *in = a->packed;
		for (size_t i = 0; i < n; i++, in += 3)
			out[i] = (int32_t)((uint32_t)in[0] << 8 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 24);
		break;
	}
	default:
		memcpy(out, a->packed, n * sizeof *out);
		break;
	}
}

long alac_dec_decode(alac_dec_t *a, const uint8_t *pkt, size_t len, int32_t *out, long cap) {
	if (!a || (!pkt && len) || !out || cap <= 0 || len > UINT32_MAX - PAD)
		return -1;
	if (len + PAD > a->pkt_cap) {
		uint8_t *p = realloc(a->pkt, len + PAD);
		if (!p)
			return -1;
		a->pkt = p;
		a->pkt_cap = len + PAD;
	}
	if (len)
		memcpy(a->pkt, pkt, len);
	memset(a->pkt + len, 0, PAD);

	BitBuffer bits;
	BitBufferInit(&bits, a->pkt, (uint32_t)len);
	uint32_t channel = 0, frames = a->frame_length;
	/* (as Apple's release build: done once every channel is decoded, without
	 * reading on to the END that follows) */
	while (channel < a->channels) {
		if (bits_left(&bits) < 3) /* not even an element's tag */
			return -1;
		uint8_t tag = BitBufferReadSmall(&bits, 3);
		switch (tag) {
		case ID_SCE:
		case ID_LFE: /* mono/LFE channel */
		case ID_CPE: { /* stereo channel pair */
			uint32_t n = tag == ID_CPE ? 2 : 1;
			if (channel + n > a->channels)
				return -1;
			if (!decode_element(a, &bits, n, channel, &frames, channel > 0, cap))
				return -1;
			channel += n;
			break;
		}
		case ID_DSE: /* data stream element -- parse but ignore */
			if (!data_stream_element(&bits))
				return -1;
			break;
		case ID_FIL: /* fill element -- parse but ignore */
			if (!fill_element(&bits))
				return -1;
			break;
		default: /* END before every channel; CCE, PCE: unsupported */
			return -1;
		}
	}
	to_int32(a, out, (size_t)frames * a->channels);
	return (long)frames;
}
