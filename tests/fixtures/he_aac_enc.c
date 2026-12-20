/* Host-only fixture tool: write a 2.0 s, 1 kHz stereo tone as HE-AAC (AOT 5,
 * 44,100 Hz, 48 kbps) in ADTS with the host's fdk-aac encoder. ffmpeg's own
 * encoder has no SBR, so this is how the fixtures get an HE-AAC track. ADTS
 * can only signal SBR implicitly, so the remuxed .m4a's AudioSpecificConfig
 * says AAC-LC at the 22,050 Hz core rate.
 *
 * ADTS carries no gapless information, so the tool prints the trim for an
 * iTunSMPB on stdout, in 44,100 Hz frames: "<priming> <padding> <valid>".
 * Priming is the encoder's delay (nDelay, which counts the decoder's SBR
 * delay); valid is the tone's length.
 * usage: he_aac_enc <out.aac> */
#include <fdk-aac/aacenc_lib.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define RATE 44100
#define CHANNELS 2
#define FRAMES (2 * RATE)

int main(int argc, char **argv) {
	if (argc != 2) {
		fprintf(stderr, "usage: %s <out.aac>\n", argv[0]);
		return 2;
	}
	HANDLE_AACENCODER h;
	if (aacEncOpen(&h, 0, CHANNELS) != AACENC_OK) {
		fprintf(stderr, "aacEncOpen failed\n");
		return 1;
	}
	const struct {
		AACENC_PARAM param;
		UINT value;
	} params[] = {
		{AACENC_AOT, AOT_SBR},
		{AACENC_SAMPLERATE, RATE},
		{AACENC_CHANNELMODE, MODE_2},
		{AACENC_CHANNELORDER, 1},
		{AACENC_BITRATE, 48000},
		{AACENC_TRANSMUX, TT_MP4_ADTS},
		{AACENC_AFTERBURNER, 1},
	};
	for (size_t i = 0; i < sizeof params / sizeof params[0]; i++) {
		if (aacEncoder_SetParam(h, params[i].param, params[i].value) != AACENC_OK) {
			fprintf(stderr, "aacEncoder_SetParam(0x%x) failed\n", (unsigned)params[i].param);
			return 1;
		}
	}
	if (aacEncEncode(h, NULL, NULL, NULL, NULL) != AACENC_OK) {
		fprintf(stderr, "encoder initialisation failed\n");
		return 1;
	}
	AACENC_InfoStruct info;
	if (aacEncInfo(h, &info) != AACENC_OK) {
		fprintf(stderr, "aacEncInfo failed\n");
		return 1;
	}

	static INT_PCM pcm[FRAMES * CHANNELS];
	for (long i = 0; i < FRAMES; i++) {
		INT_PCM s = (INT_PCM)lrint(0.5 * 32767.0 * sin(2.0 * M_PI * 1000.0 * (double)i / RATE));
		pcm[i * 2] = pcm[i * 2 + 1] = s;
	}

	FILE *out = fopen(argv[1], "wb");
	if (!out) {
		perror(argv[1]);
		return 1;
	}
	static UCHAR outbuf[8192];
	long pos = 0; /* in samples (frames * channels) */
	long units = 0;
	for (;;) {
		void *in_ptr = pcm + pos, *out_ptr = outbuf;
		INT in_id = IN_AUDIO_DATA, in_size = (INT)((FRAMES * CHANNELS - pos) * sizeof(INT_PCM));
		INT in_el = sizeof(INT_PCM), out_id = OUT_BITSTREAM_DATA, out_size = sizeof outbuf, out_el = 1;
		AACENC_BufDesc in_desc = {1, &in_ptr, &in_id, &in_size, &in_el};
		AACENC_BufDesc out_desc = {1, &out_ptr, &out_id, &out_size, &out_el};
		AACENC_InArgs in_args = {0};
		AACENC_OutArgs out_args = {0};
		/* -1 once the tone is used up: flush the encoder's delay line. */
		in_args.numInSamples = pos < FRAMES * CHANNELS ? (INT)(FRAMES * CHANNELS - pos) : -1;
		AACENC_ERROR e = aacEncEncode(h, &in_desc, &out_desc, &in_args, &out_args);
		if (e == AACENC_ENCODE_EOF)
			break;
		if (e != AACENC_OK) {
			fprintf(stderr, "aacEncEncode failed: 0x%x\n", (unsigned)e);
			return 1;
		}
		pos += out_args.numInSamples;
		units += out_args.numOutBytes > 0;
		if (out_args.numOutBytes > 0 && fwrite(outbuf, 1, (size_t)out_args.numOutBytes, out) != (size_t)out_args.numOutBytes) {
			perror(argv[1]);
			return 1;
		}
	}
	aacEncClose(&h);
	if (fclose(out) != 0) {
		perror(argv[1]);
		return 1;
	}
	long decoded = units * (long)info.frameLength;
	if (decoded < (long)info.nDelay + FRAMES) {
		fprintf(stderr, "encoder output too short: %ld frames\n", decoded);
		return 1;
	}
	printf("%u %ld %d\n", info.nDelay, decoded - (long)info.nDelay - FRAMES, FRAMES);
	return 0;
}
