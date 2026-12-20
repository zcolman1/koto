/* The panel's colour calibration. The R1's LG35583 panel shows neutral greys cyan; its gamma tables (one pair a
 * channel: E0/E1 blue, E2/E3 green, E4/E5 red, as the BGR bit 3600=08 maps them; a higher table is a weaker
 * colour) are rewritten with ones set by eye against an accurate display (2026-11-16: red +15, green -5, blue -100
 * on tools/paneltune.py's scale). Written over the panel's own bit-banged SPI pins (CS PA30, SCK PA00, MOSI PA01) through
 * /dev/mem; the panel is write only. lcd_lg35583.ko sets the stock tables again at every power-on (an unblank), so
 * they are written after each. A koto kernel's lcd_lg35583.ko has both sets itself, behind /proc/lcd_gamma ("1"
 * calibrated, "0" stock), and sets the chosen one at every power-on: then that is written instead of the pins. R1s with the ST7701S panel (ADC channel 3 at 1000 mV or more) are left alone. */
#ifndef R1_DEVICE_PANELCAL_H
#define R1_DEVICE_PANELCAL_H

#include <stdbool.h>
#include <stdint.h>

#define PANELCAL_TABLES 6
#define PANELCAL_PARAMS 18

/* E0..E5, 18 values each: as stock lcd_lg35583.ko sets them, and calibrated. */
extern const uint8_t panelcal_stock[PANELCAL_TABLES][PANELCAL_PARAMS];
extern const uint8_t panelcal_calibrated[PANELCAL_TABLES][PANELCAL_PARAMS];

/* The panel is an LG35583, and its driver takes the calibration or its pins can be driven (false on the host). */
bool panelcal_supported(void);
/* Custom tables need direct access even when the driver supports the two presets. */
bool panelcal_rgb_supported(void);
void panelcal_build_rgb(const int rgb[3], uint8_t out[PANELCAL_TABLES][PANELCAL_PARAMS]);
void panelcal_write_rgb(const int rgb[3]);
/* The panel's driver takes the calibration: /proc/lcd_gamma ($R1_LCD_GAMMA_PATH) opens for writing. */
bool panelcal_kernel_backed(void);
/* The last panelcal_write went to the driver, which sets the same tables at every power-on by itself. */
bool panelcal_reapplied_by_kernel(void);
/* Writes all six tables, calibrated or stock, through the driver or else the pins (about 8 ms). The panel must be on (after an unblank), and nothing
 * else may blank or unblank meanwhile. Does nothing unless supported. */
void panelcal_write(bool calibrated);
/* Writes these six tables (tools/paneltune.py's helper, src/tools/paneltune.c); as panelcal_write. */
void panelcal_write_tables(const uint8_t t[PANELCAL_TABLES][PANELCAL_PARAMS]);

#endif
