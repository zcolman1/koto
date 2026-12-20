#ifndef R1_OTGNAK_H
#define R1_OTGNAK_H
#include <stdbool.h>
#include <stdint.h>

/* The USB controller's IN NAK interrupt while the audio gadget is up (the USB DAC's interrupt
 * storm, device-notes "The driver's interrupt load").
 *
 * The stock kernel's dwc2 (Ingenic's dwc2_new) sets DIEPMSK.NAKMSK when it enables an isochronous
 * IN endpoint (the DAC's feedback endpoint), to learn the frame number from that endpoint's first
 * NAK. DIEPMSK is shared by every IN endpoint and nothing clears the bit again, so from the first
 * stream on, each NAK on ADB's bulk IN (which a host polls without pause) is an interrupt:
 * 160,000-180,000 a second, over half the CPU, in every phase (idle, paused, playing) until a USB
 * reset. In buffer DMA mode the bit is not needed once the endpoint has its frame: the driver then
 * re-arms each request for the next interval on completion.
 *
 * otgnak keeps the bit off while every active isochronous IN endpoint is armed (DIEPCTL EPENA),
 * and on while one is active but not armed (still waiting for its first NAK). Through /dev/mem,
 * on the R1 only: in the host build, and without /dev/mem, every call is a no-op. */

#define OTG_DIEPMSK_NAK (1u << 13)
#define OTG_DXEPCTL_EPENA (1u << 31)
#define OTG_DXEPCTL_USBACTEP (1u << 15)
#define OTG_DXEPCTL_TYPE_SHIFT 18
#define OTG_DXEPCTL_TYPE_ISO 1u
#define OTG_IN_EPS 8 /* DIEPCTL0..7 */

/* The DIEPMSK the controller should have, from the current one and DIEPCTL1..n-1 (diepctl[0] is
 * EP0's, ignored). */
uint32_t otgnak_want(uint32_t diepmsk, const uint32_t *diepctl, int n);

/* Maps the controller's registers. False (and later calls do nothing) when /dev/mem cannot be
 * opened or mapped. */
bool otgnak_open(void);
/* Reads the registers and writes DIEPMSK if it differs from otgnak_want's. Returns true when it
 * wrote; *was and *now (either may be NULL) get the values before and after. */
bool otgnak_tick(uint32_t *was, uint32_t *now);
void otgnak_close(void);

#endif
