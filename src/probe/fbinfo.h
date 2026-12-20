#ifndef R1_PROBE_FBINFO_H
#define R1_PROBE_FBINFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The parts of the Linux framebuffer geometry the probe reports. */
typedef struct {
	uint32_t xres, yres, xres_virtual, yres_virtual, bpp, line_length;
	uint32_t red_off, red_len, green_off, green_len, blue_off, blue_len;
} fbinfo_t;

/* "RGB565", "BGR565", "XRGB8888", "ARGB8888" or "unknown". */
const char *fbinfo_format_name(const fbinfo_t *fb);

/* True when the virtual height holds two full frames (page flipping possible). */
bool fbinfo_can_double_buffer(const fbinfo_t *fb);

/* e.g. "480x800 RGB565 stride 960, virtual 480x1600, double-buffer: yes".
 * Returns snprintf's result. */
int fbinfo_describe(const fbinfo_t *fb, char *buf, size_t n);

/* Fill from FBIOGET_VSCREENINFO / FBIOGET_FSCREENINFO. False on any error. */
bool fbinfo_read(const char *dev, fbinfo_t *out);

#endif
