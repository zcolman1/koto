#ifndef R1_UACNODE_H
#define R1_UACNODE_H
#include <stdint.h>

/* /dev/uac_sa: the USB audio function's capture side. Env override for the host: R1_UAC_NODE,
 * a file or FIFO of frames, with the rate as text in "<path>.rate" (absent: 0). */
typedef struct uacnode uacnode_t;

/* Opens /dev/uac_sa (or the fake) non-blocking. NULL if it cannot be opened. */
uacnode_t *uacnode_open(void);
/* Reads up to max_frames stereo frames (interleaved, left-justified int32: pcm.h's format).
 * Returns the frames read; 0 for none; -1 for no host (EPERM) or any other error. */
long uacnode_read(uacnode_t *n, int32_t *frames, long max_frames);
/* ioctl 1's rate when its format is 1 and its bits 32, else 0 (no stream, or one we cannot play). */
uint32_t uacnode_rate(uacnode_t *n);
void uacnode_close(uacnode_t *n);

#endif
