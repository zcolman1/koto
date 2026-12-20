#include "fbinfo.h"

#include <stdio.h>

#ifdef __linux__
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

const char *fbinfo_format_name(const fbinfo_t *fb) {
	if (fb->bpp == 16 && fb->green_off == 5 && fb->green_len == 6 && fb->red_len == 5 && fb->blue_len == 5) {
		if (fb->red_off == 11 && fb->blue_off == 0) return "RGB565";
		if (fb->red_off == 0 && fb->blue_off == 11) return "BGR565";
	}
	/* fb_var_screeninfo's transp field is not carried, so a 32-bit layout with
	 * this channel order is reported as XRGB8888. */
	if (fb->bpp == 32 && fb->red_off == 16 && fb->green_off == 8 && fb->blue_off == 0 &&
		fb->red_len == 8 && fb->green_len == 8 && fb->blue_len == 8)
		return "XRGB8888";
	return "unknown";
}

bool fbinfo_can_double_buffer(const fbinfo_t *fb) { return fb->yres_virtual >= 2 * fb->yres; }

int fbinfo_describe(const fbinfo_t *fb, char *buf, size_t n) {
	return snprintf(buf, n, "%ux%u %s stride %u, virtual %ux%u, double-buffer: %s", fb->xres, fb->yres,
					fbinfo_format_name(fb), fb->line_length, fb->xres_virtual, fb->yres_virtual,
					fbinfo_can_double_buffer(fb) ? "yes" : "no");
}

bool fbinfo_read(const char *dev, fbinfo_t *out) {
#ifdef __linux__
	int fd = open(dev, O_RDONLY);
	if (fd < 0) return false;
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	bool ok = ioctl(fd, FBIOGET_VSCREENINFO, &var) == 0 && ioctl(fd, FBIOGET_FSCREENINFO, &fix) == 0;
	close(fd);
	if (!ok) return false;
	*out = (fbinfo_t){
		.xres = var.xres, .yres = var.yres, .xres_virtual = var.xres_virtual, .yres_virtual = var.yres_virtual,
		.bpp = var.bits_per_pixel, .line_length = fix.line_length,
		.red_off = var.red.offset, .red_len = var.red.length,
		.green_off = var.green.offset, .green_len = var.green.length,
		.blue_off = var.blue.offset, .blue_len = var.blue.length,
	};
	return true;
#else
	(void)dev;
	(void)out;
	return false;
#endif
}
