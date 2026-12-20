#ifndef R1_APP_EQSTORE_H
#define R1_APP_EQSTORE_H

#include <stdbool.h>
#include <stddef.h>

#include "src/engine/dsp.h"
#include "src/ui/ui.h"

/* The equalizer's saved settings: <state dir>/eq/<n>.eq, at most UI_EQ_MAX. Implemented in
 * eqstore.c and eqimport.c (step 6b-iii, T2); this header is the shared interface. A file has
 * lines name=, kind=graphic|parametric, peq= (dsp_eq_format_filters text), in that order. */

typedef enum { EQ_GRAPHIC, EQ_PARAMETRIC } eq_kind_t;
typedef struct {
	int id;
	char name[UI_EQ_NAME_MAX + 1];
	eq_kind_t kind;
	dsp_eq_settings_t eq;
} eq_setting_t;

#define EQSTORE_SAVE_MS 1000
#define EQIMPORT_MAX_BYTES 65536 /* a larger file "Can't read the file" */

bool eqstore_init(const char *state_dir);                 /* makes <dir>/eq, reads it; false: no dir (list empty) */
size_t eqstore_count(void);
size_t eqstore_list(eq_setting_t *out, size_t cap);       /* newest (highest id) first */
const eq_setting_t *eqstore_get(int id);                  /* NULL: none; valid until the next change to the list */
int eqstore_create(eq_kind_t kind);                       /* written at once; -1: full, no dir or not written */
bool eqstore_set_eq(int id, const dsp_eq_settings_t *eq); /* held now, written EQSTORE_SAVE_MS after the last */
bool eqstore_rename(int id, const char *name);            /* false: empty, taken, or no such id; saved as set_eq */
int eqstore_duplicate(int id);                            /* "<name> 2", ...; written at once; -1 as create */
bool eqstore_delete(int id);                              /* the file removed */
/* Reads and parses a ParametricEQ .txt, adds it (named after the file) and writes it at once: its id, or -1 with
 * the reason in why: the parser's, "Equalizer list full" or "Couldn't save the equalizer". */
int eqstore_import(const char *path, char *why, size_t n);
bool eqstore_flush(void);                                 /* pending writes now; false: one failed */
/* Ten enabled peaks at the graphic centres, Q 1.41, gains -120..120 in multiples of 5. */
bool eqstore_is_graphic(const dsp_eq_settings_t *eq);
/* Parses ParametricEQ text into eq's bands (the rest neutral); false with the spec's reason in why. */
bool eqimport_parse(const char *text, size_t len, dsp_eq_settings_t *eq, char *why, size_t n);

typedef struct {
	void (*arm)(bool on);
	void (*save_failed)(void);
} eqstore_hooks_t;
void eqstore_set_hooks(const eqstore_hooks_t *h);         /* as sound_hooks_t; NULL: the app's own */

#endif
