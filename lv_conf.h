/* LVGL configuration shared by the host and target builds. Anything not set
 * here takes LVGL's default (lv_conf_internal.h). */
#ifndef LV_CONF_H
#define LV_CONF_H

#ifndef R1_COLOR_DEPTH
#define R1_COLOR_DEPTH 16
#endif
#define LV_COLOR_DEPTH R1_COLOR_DEPTH

#define LV_MEM_SIZE (4 * 1024 * 1024)
/* A failed assertion (above all an lv_malloc the pool cannot serve) ends the process, which the start script
 * restarts; LVGL's default spins for ever on the one core, with the screen frozen and the keys dead. */
#define LV_ASSERT_HANDLER_INCLUDE <stdlib.h>
#define LV_ASSERT_HANDLER abort();
#define LV_DEF_REFR_PERIOD 16

/* Speed on the R1 (one MIPS core). glibc's memcpy/memset (word copies, prefetch) in place of
 * LVGL's byte loops for misaligned rows; a bitmask per object skips looking up properties no
 * style sets; more anti-aliased circle radii kept (Now Playing alone uses six). */
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_OBJ_STYLE_CACHE 1
#define LV_DRAW_SW_CIRCLE_CACHE_SIZE 16
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
/* The hot RGB565 blends are the app's own, pixel for pixel LVGL's. */
#define LV_USE_DRAW_SW_ASM LV_DRAW_SW_ASM_CUSTOM
#define LV_DRAW_SW_ASM_CUSTOM_INCLUDE "src/ui/lv_blend_custom.h"
/* Pixel formats nothing draws from or into. What stays: RGB565 (the panel, the covers), RGB565A8 and A8 (pictures with
 * alpha, masks), ARGB8888 (LVGL's layers: opacity, clipped corners, transforms) and RGB888 (its gradients). */
#define LV_DRAW_SW_SUPPORT_RGB565_SWAPPED 0
#define LV_DRAW_SW_SUPPORT_ARGB8888_PREMULTIPLIED 0
#define LV_DRAW_SW_SUPPORT_L8 0
#define LV_DRAW_SW_SUPPORT_AL88 0
#define LV_DRAW_SW_SUPPORT_I1 0
#if LV_COLOR_DEPTH != 32 /* the panel's own format at 32 bits */
#define LV_DRAW_SW_SUPPORT_XRGB8888 0
#endif

/* The CJK/Latin Extended fallback fonts are read from a file, never loaded whole. */
#define LV_USE_FS_STDIO 1
#define LV_FS_STDIO_LETTER 'A'
#define LV_USE_TINY_TTF 1
#define LV_TINY_TTF_FILE_SUPPORT 1

/* The FPS/CPU monitor keeps the refresh timer running at idle, so it and LVGL's system monitor under it are built
 * only for a perf build (make ... PERF=1 defines R1_PERF_MONITOR). */
#ifdef R1_PERF_MONITOR
#define LV_USE_SYSMON 1
#define LV_USE_PERF_MONITOR 1
#else
#define LV_USE_SYSMON 0
#define LV_USE_PERF_MONITOR 0
#endif

#define LV_FONT_MONTSERRAT_14 1
#define LV_USE_FONT_COMPRESSED 1 /* the lock's big digits (lock_*_big) */

/* The full-screen Control Panel slides a picture of itself (src/ui/cpanel.c, freeze). */
#define LV_USE_SNAPSHOT 1

/* Widgets neither the app nor r1probe creates (the on-screen keyboard is the app's own, src/ui/keyboard.c). In use:
 * image, label, textarea, arc, bar, line, roller, spinner, switch, and the probe's list (with its button). */
#define LV_USE_ANIMIMG 0
#define LV_USE_BUTTONMATRIX 0
#define LV_USE_CALENDAR 0
#define LV_USE_CANVAS 0
#define LV_USE_CHART 0
#define LV_USE_CHECKBOX 0
#define LV_USE_DROPDOWN 0
#define LV_USE_IMAGEBUTTON 0
#define LV_USE_KEYBOARD 0
#define LV_USE_LED 0
#define LV_USE_MENU 0
#define LV_USE_MSGBOX 0
#define LV_USE_SCALE 0
#define LV_USE_SLIDER 0
#define LV_USE_SPAN 0
#define LV_USE_SPINBOX 0
#define LV_USE_TABLE 0
#define LV_USE_TABVIEW 0
#define LV_USE_TILEVIEW 0
#define LV_USE_WIN 0
#define LV_USE_THEME_SIMPLE 0
#define LV_USE_THEME_MONO 0

#if defined(R1_HOST)
#define LV_USE_SDL 1
#define LV_SDL_INCLUDE_PATH <SDL2/SDL.h>
#elif defined(R1_TARGET)
#define LV_USE_LINUX_FBDEV 1
/* No LVGL evdev: the touch panel has its own reader (src/device/touchpanel.c). */
#endif

#endif
