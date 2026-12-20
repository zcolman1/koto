#ifndef R1_DEVICE_AAP_H
#define R1_DEVICE_AAP_H

/* AirPods (and Beats) battery over Apple's own protocol: an L2CAP channel at
 * PSM 0x1001 beside A2DP (the one LibrePods uses). Their HFP sends no battery
 * at all. Measured on the R1 with AirPods Pro (docs/device-notes.md,
 * "Headphone battery"): the handshake, then the notification request, and a
 * battery packet comes in under a second and again at every change, in 1 %
 * steps, per earbud and for the case. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
	int level;	   /* percent; -1 unknown (not reported, or "disconnected": a bud in the case with the lid shut) */
	bool charging;
} aap_cell_t;

typedef struct {
	aap_cell_t left, right, kase, single; /* single: one-piece headphones (AirPods Max) */
} aap_battery_t;

/* Everything unknown. */
void aap_battery_clear(aap_battery_t *b);
/* A packet of n bytes: true when it is a battery packet, which replaces *b
 * (a part it leaves out is unknown). Anything else leaves *b alone. */
bool aap_parse_battery(const uint8_t *p, size_t n, aap_battery_t *b);
/* One number for the device: single when known, else the lower of the buds
 * that are known (the case is left out), else -1. */
int aap_battery_overall(const aap_battery_t *b);

/* One link. Its fd goes in the caller's poll with aap_link_events. */
typedef enum { AAP_CLOSED, AAP_CONNECTING, AAP_HELLO, AAP_OPEN } aap_state_t;
typedef struct {
	int fd;
	aap_state_t state;
	aap_battery_t bat;
} aap_link_t;

/* A closed link. */
void aap_link_init(aap_link_t *l);
/* A non-blocking L2CAP connect to addr ("AA:BB:CC:DD:EE:FF"). False when the
 * socket or the connect fails at once (errno set). */
bool aap_link_open(aap_link_t *l, const char *addr);
/* Tests: fd stands for a socket being connected (a socketpair's end). */
void aap_link_attach(aap_link_t *l, int fd);
/* What to poll for: POLLOUT while connecting, else POLLIN. */
short aap_link_events(const aap_link_t *l);

typedef enum {
	AAP_IDLE,	 /* nothing for the caller (aap_link_events may have changed) */
	AAP_BATTERY, /* l->bat changed */
	AAP_GONE	 /* the connect failed or the link closed: aap_link_close it */
} aap_result_t;
/* The fd is ready: connected (the handshake goes), the handshake's answer
 * (the notification request goes) or packets (battery ones parsed). */
aap_result_t aap_link_ready(aap_link_t *l, short revents);
/* Closes the fd; the battery goes unknown. */
void aap_link_close(aap_link_t *l);

/* The packets sent, for tests. */
extern const uint8_t aap_hello[16], aap_notify[10];

#endif
