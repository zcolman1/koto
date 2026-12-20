#ifndef R1_APP_BTDACVOL_H
#define R1_APP_BTDACVOL_H

#include <stdbool.h>
#include <stdint.h>

/* The sender's AVRCP absolute volume and its 16 key steps. The selected
 * Independent / One volume mode is owned by btdac, never inferred here. */

typedef struct {
	int raw;        /* 0-127: the sender's, or ours once a step was written */
} btdacvol_t;

/* The sink PCM appeared with the volume raw (-1 unknown: 64). */
void btdacvol_connected(btdacvol_t *v, int raw);
/* Remember the sender's Volume. */
void btdacvol_sender(btdacvol_t *v, int raw);
/* A key step (dir -1 or +1): the new raw to write, also kept in v. */
int btdacvol_step(btdacvol_t *v, int dir);

#endif
