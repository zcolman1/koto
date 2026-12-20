#ifndef R1_UEVENT_H
#define R1_UEVENT_H
#include <stdbool.h>
#include <stddef.h>

typedef struct {
	char buf[2048];
	size_t n;
	/* name: POWER_SUPPLY_NAME or SWITCH_NAME; state: SWITCH_STATE; NULL if absent. */
	const char *action, *subsystem, *name, *state;
	const char *devname, *devtype; /* DEVNAME, DEVTYPE; NULL if absent */
	const char *usb_state;         /* USB_STATE (usb_gadget: CONNECTED, CONFIGURED, DISCONNECTED); NULL if absent */
} uevent_msg_t;

/* Copies the message. False for a message that is not the kernel's
 * ("action@devpath\0KEY=VALUE\0..."); libudev's are refused. */
bool uevent_parse(const char *buf, size_t n, uevent_msg_t *out);
/* NETLINK_KOBJECT_UEVENT, group 1, nonblocking, close-on-exec; -1 on failure. */
int uevent_open(void);
/* The next parsable message; false when none is left. */
bool uevent_read(int fd, uevent_msg_t *out);

#endif
