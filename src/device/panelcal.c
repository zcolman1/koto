#include "src/device/panelcal.h"

#include "src/core/panel_rgb.h"
#include <string.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

const uint8_t panelcal_stock[PANELCAL_TABLES][PANELCAL_PARAMS] = {
	{0x00, 0x2f, 0x3f, 0x1f, 0x21, 0x2c, 0x2c, 0x61, 0x1c, 0x18, 0xbc, 0x27, 0x59, 0x6a, 0xbb, 0xbe, 0x3e, 0x48},
	{0x00, 0x32, 0x45, 0x26, 0x21, 0x2c, 0x5c, 0x63, 0x1c, 0x19, 0xd3, 0x28, 0x59, 0x6b, 0xdb, 0xde, 0x5f, 0x6b},
	{0x7f, 0x7d, 0x86, 0x89, 0x10, 0x1e, 0x41, 0x77, 0x0d, 0x1d, 0xc8, 0x30, 0x5f, 0x71, 0xc3, 0xbe, 0x3e, 0x48},
	{0x7f, 0x7f, 0x86, 0x93, 0x10, 0x1e, 0x41, 0x89, 0x0d, 0x1d, 0xe0, 0x30, 0x5f, 0x70, 0xe4, 0xdf, 0x5f, 0x6b},
	{0x00, 0x43, 0x6f, 0x60, 0x21, 0x2c, 0x5a, 0x6d, 0x1c, 0x18, 0xc6, 0x27, 0x59, 0x6a, 0xbb, 0xbe, 0x3e, 0x48},
	{0x00, 0x46, 0x75, 0x67, 0x21, 0x2c, 0x5a, 0x7e, 0x1c, 0x19, 0xdd, 0x28, 0x59, 0x6b, 0xdb, 0xde, 0x5f, 0x6b},
};

/* Each channel's stock tables moved along green's minus blue's stock (the one direction measured): blue by 1.00 of
 * it (weaker: green's stock tables), green by 0.05 (weaker), red by -0.15 (stronger); clamped to 0..255, the first
 * value to 0..0x7f (7 bits, as green's 0x7f suggests). Set live with tools/paneltune.py. */
const uint8_t panelcal_calibrated[PANELCAL_TABLES][PANELCAL_PARAMS] = {
	{0x7f, 0x7d, 0x86, 0x89, 0x10, 0x1e, 0x41, 0x77, 0x0d, 0x1d, 0xc8, 0x30, 0x5f, 0x71, 0xc3, 0xbe, 0x3e, 0x48},
	{0x7f, 0x7f, 0x86, 0x93, 0x10, 0x1e, 0x41, 0x89, 0x0d, 0x1d, 0xe0, 0x30, 0x5f, 0x70, 0xe4, 0xdf, 0x5f, 0x6b},
	{0x7f, 0x81, 0x8a, 0x8e, 0x0f, 0x1d, 0x42, 0x78, 0x0c, 0x1d, 0xc9, 0x30, 0x5f, 0x71, 0xc3, 0xbe, 0x3e, 0x48},
	{0x7f, 0x83, 0x89, 0x98, 0x0f, 0x1d, 0x40, 0x8b, 0x0c, 0x1d, 0xe1, 0x30, 0x5f, 0x70, 0xe4, 0xdf, 0x5f, 0x6b},
	{0x00, 0x37, 0x64, 0x50, 0x24, 0x2e, 0x57, 0x6a, 0x1e, 0x17, 0xc4, 0x26, 0x58, 0x69, 0xba, 0xbe, 0x3e, 0x48},
	{0x00, 0x3a, 0x6b, 0x57, 0x24, 0x2e, 0x5e, 0x78, 0x1e, 0x18, 0xdb, 0x27, 0x58, 0x6a, 0xda, 0xde, 0x5f, 0x6b},
};

static bool panel_is_lg35583(void);

static bool kernel_reapplies;

static int kernel_open(void) {
	const char *path = getenv("R1_LCD_GAMMA_PATH");
	return open(path && *path ? path : "/proc/lcd_gamma", O_WRONLY | O_CLOEXEC);
}

bool panelcal_kernel_backed(void) {
	int fd = kernel_open();
	if (fd < 0) return false;
	close(fd);
	return panel_is_lg35583();
}

bool panelcal_reapplied_by_kernel(void) {
	return kernel_reapplies;
}

void panelcal_write(bool calibrated) {
	bool was = kernel_reapplies;
	kernel_reapplies = false;
	int fd = kernel_open();
	if (fd >= 0) {
		if (panel_is_lg35583()) {
			kernel_reapplies = write(fd, calibrated ? "1\n" : "0\n", 2) == 2;
			if (!kernel_reapplies) perror("panelcal: /proc/lcd_gamma");
			else if (!was) printf("panelcal: through the panel's driver (/proc/lcd_gamma)\n");
		}
		close(fd);
	}
	if (!kernel_reapplies) panelcal_write_tables(calibrated ? panelcal_calibrated : panelcal_stock);
}

/* Same curve as paneltune.py, with the panel's BGR order and nearest-even rounding. */
void panelcal_build_rgb(const int rgb[3], uint8_t out[PANELCAL_TABLES][PANELCAL_PARAMS]) {
	for (int i = 0; i < PANELCAL_TABLES; i++) {
		int strength = rgb[2 - i / 2];
		if (strength > PANEL_RGB_LIMIT) strength = PANEL_RGB_LIMIT;
		if (strength < -PANEL_RGB_LIMIT) strength = -PANEL_RGB_LIMIT;
		for (int j = 0; j < PANELCAL_PARAMS; j++) {
			int d = panelcal_stock[2 + i % 2][j] - panelcal_stock[i % 2][j];
			int x = panelcal_stock[i][j] * 100 - strength * d;
			int v = x / 100;
			if (x % 100 > 50 || (x % 100 == 50 && (v & 1))) v++;
			int hi = j ? 255 : 127;
			out[i][j] = v < 0 ? 0 : v > hi ? hi : v;
		}
	}
}

void panelcal_write_rgb(const int rgb[3]) {
	static const int defaults[] = PANEL_RGB_DEFAULT;
	if (!memcmp(rgb, defaults, sizeof defaults) || !panelcal_rgb_supported()) {
		panelcal_write(true);
		return;
	}
	uint8_t tables[PANELCAL_TABLES][PANELCAL_PARAMS];
	panelcal_build_rgb(rgb, tables);
	kernel_reapplies = false; /* the driver only knows stock and the built-in calibration */
	panelcal_write_tables(tables);
}

#if !defined(R1_TARGET)

bool panelcal_rgb_supported(void) {
	return false;
}

static bool panel_is_lg35583(void) {
	return true; /* only a test's $R1_LCD_GAMMA_PATH gets here */
}

bool panelcal_supported(void) {
	return false; /* never map a PC's physical memory */
}

void panelcal_write_tables(const uint8_t t[PANELCAL_TABLES][PANELCAL_PARAMS]) {
	(void)t;
}

#else

#include <sys/mman.h>

#define GPIO_BASE 0x10010000u /* port A */
#define PXPIN 0x00
#define PXINT 0x10
#define PXMSK 0x20
#define PXPAT1 0x30
#define PXPAT0S 0x44
#define PXPAT0C 0x48
#define PIN_SCK (1u << 0)
#define PIN_MOSI (1u << 1)
#define PIN_CS (1u << 30)
#define LCD_ID_ADC "/dev/jz_adc_aux_3"
#define LCD_ID_ST7701S_MV 1000 /* lcd_lg35583.ko: at or above, the ST7701S */

static volatile uint32_t *pa;
/* -1 unread, 0 no, 1 yes */
static int is_lg = -1;
static int pins = -1;

/* The panel samples MOSI on SCK's rising edge; a read back makes each write reach the port (about 0.2 us a level by
 * itself, the driver's own pace), and a short spin adds a margin. Measured on the R1, all six tables: 3.5 ms with no
 * spin, 8 ms with this one, 90 ms with 400 (which held every wake's light back ~110 ms). */
static void set(uint32_t bits, bool on) {
	pa[(on ? PXPAT0S : PXPAT0C) / 4] = bits;
	(void)pa[PXPIN / 4];
	for (volatile int i = 0; i < 20; i++) {
	}
}

static void word(uint16_t v) {
	set(PIN_SCK, false);
	set(PIN_CS, false);
	for (int i = 0; i < 16; i++) {
		set(PIN_MOSI, v & 0x8000);
		v <<= 1;
		set(PIN_SCK, true);
		set(PIN_SCK, false);
	}
	set(PIN_CS, true);
	set(PIN_MOSI, false);
}

/* All three pins are GPIO outputs (interrupt off, mask set, pattern 1 clear), as the driver leaves them. */
static bool pins_are_outputs(void) {
	uint32_t mask = PIN_SCK | PIN_MOSI | PIN_CS;
	return !(pa[PXINT / 4] & mask) && (pa[PXMSK / 4] & mask) == mask && !(pa[PXPAT1 / 4] & mask);
}

static bool panel_is_lg35583(void) {
	if (is_lg >= 0) return is_lg == 1;
	is_lg = 0;
	int mv = -1;
	int fd = open(LCD_ID_ADC, O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		if (read(fd, &mv, sizeof mv) != (ssize_t)sizeof mv) mv = -1;
		close(fd);
	}
	if (mv < 0 || mv >= LCD_ID_ST7701S_MV) {
		printf("panelcal: panel id %d mV: not the LG35583, calibration off\n", mv);
		return false;
	}
	is_lg = 1;
	return true;
}

static bool pins_ready(void) {
	if (pins >= 0) return pins == 1;
	pins = 0;
	int fd = open("/dev/mem", O_RDWR | O_SYNC | O_CLOEXEC);
	if (fd < 0) {
		perror("panelcal: /dev/mem");
		return false;
	}
	void *m = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd, GPIO_BASE);
	close(fd);
	if (m == MAP_FAILED) {
		perror("panelcal: mmap");
		return false;
	}
	pa = m;
	if (!pins_are_outputs()) {
		printf("panelcal: the panel's pins are not GPIO outputs, calibration off\n");
		return false;
	}
	pins = 1;
	return true;
}

bool panelcal_rgb_supported(void) {
	return panel_is_lg35583() && pins_ready();
}

bool panelcal_supported(void) {
	return panel_is_lg35583() && (panelcal_kernel_backed() || pins_ready());
}

void panelcal_write_tables(const uint8_t t[PANELCAL_TABLES][PANELCAL_PARAMS]) {
	if (!panel_is_lg35583() || !pins_ready() || !pins_are_outputs()) return;
	for (int i = 0; i < PANELCAL_TABLES; i++)
		for (int k = 0; k < PANELCAL_PARAMS; k++) {
			uint16_t reg = (uint16_t)((0xe0 + i) << 8 | k);
			word(0x2000 | reg >> 8);
			word(0x0000 | (reg & 0xff));
			word(0x4000 | t[i][k]);
		}
}

#endif
