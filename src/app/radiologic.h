/* The pure rules of internet radio (radio.c uses them), apart from it so that the unit tests can link them. */
#ifndef R1_RADIOLOGIC_H
#define R1_RADIOLOGIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One line of r1net radio-play's stdout. */
typedef enum {
	RADIO_LINE_JUNK,   /* not one of the lines below */
	RADIO_LINE_FORMAT, /* {"format":"mp3"|"aac"|"ogg","bitrate":kbps}: format, bitrate (0 unknown) */
	RADIO_LINE_TITLE,  /* {"title":text}: title ("" when the stream sends none) */
	RADIO_LINE_ERROR,  /* {"error":code,"detail":text}: error, detail */
} radio_line_kind_t;

typedef struct {
	radio_line_kind_t kind;
	char format[8];
	int bitrate;
	char title[256];
	char error[32], detail[256];
} radio_line_t;

/* Parses one line (len bytes) into *out, which is cleared first. Texts are valid UTF-8, cut on a character boundary
 * to fit. False (kind RADIO_LINE_JUNK) for anything that is not a JSON object of one of the kinds above. */
bool radio_parse_line(const char *line, size_t len, radio_line_t *out);

/* The wait before the station is started again after its nth failure in a row: 2 s, 5 s, 10 s; -1 for more (stop). */
int radio_retry_wait_ms(int failures);

/* The bytes to hold before sound starts: 3 s of the stream (48 KiB when kbps is unknown), at most 192 KiB. */
size_t radio_prebuffer_bytes(int kbps);

/* The station's row text, the known parts: "Netherlands · MP3 128 kbps", "MP3 128 kbps", "Netherlands · MP3". */
void radio_station_line(const char *country, const char *codec, int kbps, char *out, size_t cap);

/* The playing stream's format: "MP3 128 kbps", "AAC", "Vorbis 96 kbps", "Opus". format is r1net's ("mp3", "aac",
 * "ogg"); codec is the directory's, which names Ogg's contents ("OGG" is Vorbis unless it says OPUS). */
void radio_badge(const char *format, const char *codec, int kbps, char *out, size_t cap);

/* What decodes the stream. */
typedef enum { RADIO_CODEC_NONE, RADIO_CODEC_MP3, RADIO_CODEC_ADTS, RADIO_CODEC_VORBIS, RADIO_CODEC_OPUS } radio_codec_t;

/* The decoder for r1net's format: mp3, aac (ADTS); ogg is Opus when "OpusHead" is in the head (n bytes), else Vorbis.
 * RADIO_CODEC_NONE for any other format. */
radio_codec_t radio_kind(const char *format, const uint8_t *head, size_t n);

/* Whether Wi-Fi goes back off when the radio stops: only if the radio turned it on (ours), it is still on, and
 * none of the podcasts' work, Spotify's helper and LocalSend's helper uses it. */
bool radio_wifi_back_off(bool ours, bool wifi_on, bool pod_busy, bool spotify, bool lsend);

/* The logo looked for on the station's website when its favicon cannot be made: the homepage's scheme, host and port
 * with "/apple-touch-icon.png" (the square PNG most sites keep there). False, out "", for a homepage that is not an
 * http(s) address with a host, or a result that does not fit cap. */
bool radio_touch_icon(const char *homepage, char *out, size_t cap);

/* A budget of log lines (a station's song titles: it chooses how often they change): burst at once, then one more
 * every every_ms. Zeroed is full. */
typedef struct {
	uint64_t at_ms;
	unsigned spent;
	bool started;
} radio_budget_t;
/* Whether a line may be written at now_ms (one is spent then). */
bool radio_budget_take(radio_budget_t *b, uint64_t now_ms, unsigned burst, uint64_t every_ms);

#endif
