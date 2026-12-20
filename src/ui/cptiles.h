/* The Control Panel's tile order (the pref cpanel.tiles_order). Pure. */
#ifndef R1_UI_CPTILES_H
#define R1_UI_CPTILES_H

#include <stdbool.h>
#include <stddef.h>

typedef enum { CPT_DARK, CPT_BT, CPT_WIFI, CPT_SLEEP, CPT_EQ, CPT_NIGHT, CPT_SHUFFLE, CPT_REPEAT, CPT_LOCKNOW,
	CPT_LOCKON, CPT_KEYS, CPT_TIMEOUT, CPT_STANDBY, CPT_RG, CPT_HIGHGAIN, CPT_USBDAC, CPT_BTDAC, CPT_LOCALSEND,
	CPT_RESCAN, CPT_AMBIENT, CPT_CHARGELIMIT, CPT_COUNT } cpt_id_t;
extern const char *const cpt_names[CPT_COUNT];   /* the pref ids, "dark" ... "chargelimit" */
typedef struct { cpt_id_t ids[CPT_COUNT]; int n; } cpt_order_t;
void cpt_parse(const char *pref, int cap, cpt_order_t *out);   /* unknown skipped, dups dropped, capped; empty -> default */
void cpt_format(const cpt_order_t *o, char *buf, size_t n);
bool cpt_enable(cpt_order_t *o, cpt_id_t id, int cap);          /* append; false at the cap (or already on) */
void cpt_disable(cpt_order_t *o, cpt_id_t id);
void cpt_move(cpt_order_t *o, int from, int to);
void cpt_clamp(cpt_order_t *o, int cap);                         /* keep the first cap */
/* The panel's rows of four toggles (the pref cpanel.rows): a valid rows_pref ("1"-"3") wins; else the old
 * cpanel.tiles ("small" gives 3); else 2. */
int cpt_rows_parse(const char *rows_pref, const char *tiles_pref);
int cpt_cap_rows(int rows); /* 4 x rows, rows clamped to 1-3 */

/* The full-screen panel's widgets in their order (the pref cpanel.widgets: names joined by commas, "none" for none).
 * cpw_parse: NULL or "" is the default (up next, then battery); unknown names are skipped and duplicates dropped. */
typedef enum {
	CPW_UPNEXT, CPW_BATTERY, /* the default, in this order */
	CPW_LISTENING, CPW_RECENT, CPW_ADDED, CPW_MOST, CPW_BOOK, CPW_SLEEP, CPW_OUTPUT, CPW_FAVOURITES, CPW_EPISODES,
	CPW_STORAGE,
	CPW_COUNT
} cpw_id_t;
#define CPW_DEFAULT_N 2
/* "upnext", "battery", "listening", "recent", "added", "most", "book", "sleep", "output", "favourites", "episodes",
 * "storage" */
extern const char *const cpw_names[CPW_COUNT];
typedef struct { cpw_id_t ids[CPW_COUNT]; int n; } cpw_order_t;
void cpw_parse(const char *pref, cpw_order_t *out);
void cpw_format(const cpw_order_t *o, char *buf, size_t n); /* "none" when empty */
bool cpw_enable(cpw_order_t *o, cpw_id_t id);                /* append; false if already on */
void cpw_disable(cpw_order_t *o, cpw_id_t id);
void cpw_move(cpw_order_t *o, int from, int to);

#endif
