#include "src/app/system.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lvgl.h"
#include "src/app/alive.h"
#include "src/app/btdac.h"
#include "src/app/duties.h"
#include "src/app/keybind.h"
#include "src/app/lsend.h"
#include "src/app/sysrules.h"
#include "src/app/usbdac.h"
#include "src/core/lang.h"
#include "src/core/prefs.h"
#include "src/core/uptcheck.h"
#include "src/device/battery.h"
#include "src/device/child.h"
#include "src/device/display.h"
#include "src/device/panelcal.h"
#include "src/core/panel_rgb.h"

#include "src/device/power.h"
#include "src/device/storage.h"
#include "src/device/usbgadget.h"

#include "build/version.h" /* R1_VERSION, R1_BUILD_DATE: written by make (the Makefile's VERSION_H) */

static int panel_rgb[3] = PANEL_RGB_DEFAULT;
static bool system_panel_cal(void);

static char state_dir[512];

void system_set_state_dir(const char *dir) {
	snprintf(state_dir, sizeof state_dir, "%s", dir ? dir : "");
}

const char *system_state_dir(void) {
	return state_dir;
}

/* ---- the card and the USB cable ------------------------------------------------ */

#define CARD_WAIT_MS 2000      /* start-up: the wait for the card node's add uevent */
#define CARD_WAIT_STEP_MS 100  /* and how often the node is looked for meanwhile */
#define HOST_WAIT_MS 2000      /* ruling R19: an exported start's wait for the computer to configure */
#define HOST_WAIT_STEP_MS 100  /* and how often the UDC's state is read meanwhile */
#define HOST_WINDOW_MS 5000    /* decision 4: a storage gadget bound for a host to find */
#define EJECT_CHECK_MS 2000    /* ruling R9: lun.0/file re-read while exported (no uevent says) */
#define ANSWERED_ENV "R1_USB_ANSWERED" /* the prompt's answer, kept across a re-execute */
#define GONE_ENV "R1_CARD_GONE"        /* the re-execute is for a removal: the next start does not wait */
#define FAILED_ENV "R1_EXPORT_FAILED"  /* the export did not happen: the next start says so once */
#define DAC_ENV "R1_DAC_START"         /* the re-execute took the card back for the USB DAC: it starts */
#define DAC_REBIND_MS 3000     /* ruling R9: after the USB DAC's start or stop, its own rebind's disconnect */

/* What system_finish does before the re-execute. */
typedef enum { PEND_NONE, PEND_RESTART, PEND_LAZY_UMOUNT, PEND_EXPORT, PEND_UNEXPORT, PEND_UPDATE } pending_t;

static struct {
	loop_t *loop;
	bool managed;           /* decision 6 */
	char mp[1024];          /* the mount point, the library root */
	card_mode_t mode;
	char err[256];          /* the mount's (or the library's) error line */
	bool screen_on;
	bool host;              /* a computer has configured the gadget (and not left) */
	bool connected;         /* the cable has not been seen to go since a host was */
	bool usb_online;        /* external power, as last read on a usb supply event */
	bool answered;          /* this connection's prompt was answered or dismissed (decision 5) */
	uint64_t rebind_until;  /* until then a gadget disconnect with the supply online is the USB DAC's rebind */
	bool gone;              /* this run ends for the card's removal */
	bool dac_next;          /* the USB DAC starts once the card is back (this run's end, or the next's start) */
	bool sheet;             /* the USB sheet is open */
	bool closing;           /* the sheet is being closed for the cable going: not an answer */
	bool window_up;         /* decision 4's storage gadget is bound */
	lv_timer_t *window;     /* its 5 s */
	lv_timer_t *eject_timer; /* while exported */
	pending_t pending;
	char why[32];
	bool quitting;
	bool export_failed;     /* this run could not export the card */
} sys = {.mode = CARD_ONLINE, .screen_on = true};

static uint64_t mono_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

static bool management_on(void) {
#if defined(R1_TARGET)
	const char *chosen = getenv("R1_LIBRARY_ROOT");
	return !(chosen && *chosen);
#else
	const char *mounts = getenv("R1_MOUNTS");
	return mounts && *mounts;
#endif
}

static void check_stop(void);

/* Ends the run: main closes everything, then system_finish does `p` and re-executes.
 * Once per run: what comes after the first is ignored. */
static void restart(pending_t p, const char *why) {
	if (sys.quitting) return;
	sys.quitting = true;
	check_stop(); /* an update's check lets go of the card before it goes */
	sys.pending = p;
	snprintf(sys.why, sizeof sys.why, "%s", why);
	lsend_card_changed(false); /* LocalSend lets go of the card before it goes */
	if (sys.window) lv_timer_delete(sys.window);
	sys.window = NULL;
	if (sys.eject_timer) lv_timer_delete(sys.eject_timer);
	sys.eject_timer = NULL;
	duties_quit(3, why);
}

static void card_event(card_ev_t ev) {
	static const char *const why[] = {[CE_ADDED] = "card inserted", [CE_REMOVED] = "card removed",
		[CE_RETRY] = "retry", [CE_STOP] = "stop", [CE_HOST_GONE] = "unplugged", [CE_EJECTED] = "ejected"};
	card_act_t act = sysrules_card(sys.mode, ev);
	if (act != CA_NONE && act != CA_ABSENT && ev == CE_REMOVED) sys.gone = true; /* the next start need not wait */
	switch (act) {
	case CA_NONE: return;
	case CA_ABSENT:
		/* The error page's card pulled out: No card, with no restart. A mount the library could
		 * not use goes now, so that the next insert's start does not find it. */
		printf("card: removed\n");
		if (storage_mounted(sys.mp) && !storage_umount(sys.mp, true)) printf("card: lazy unmount failed\n");
		sys.mode = CARD_ABSENT;
		ui_card(UI_CARD_NONE, NULL);
		lsend_card_changed(false);
		return;
	case CA_RESTART: restart(PEND_RESTART, why[ev]); return;
	case CA_RESTART_LAZY_UMOUNT: restart(PEND_LAZY_UMOUNT, why[ev]); return;
	case CA_RESTART_UNEXPORT:
		/* Stop, an eject or a card pulled out while the computer stays: the prompt was
		 * this connection's; it does not come back after the re-execute. */
		if (ev != CE_HOST_GONE) sys.answered = true;
		else sys.answered = sys.connected = false; /* the answer goes with the cable */
		restart(PEND_UNEXPORT, why[ev]);
		return;
	}
}

/* Start-up only: the node, as its add uevent comes or within CARD_WAIT_MS. The node is
 * also looked for every CARD_WAIT_STEP_MS: it may appear after its uevent (mdev), or its
 * uevent may have come to the run that re-executed. */
static bool wait_for_node(void) {
	int fd = uevent_open();
	uint64_t t0 = mono_ms(), until = t0 + CARD_WAIT_MS;
	bool found = storage_card_present();
	while (!found) {
		uint64_t now = mono_ms();
		if (now >= until) break;
		int step = (int)(until - now < CARD_WAIT_STEP_MS ? until - now : CARD_WAIT_STEP_MS);
		if (fd >= 0) {
			struct pollfd p = {.fd = fd, .events = POLLIN};
			if (poll(&p, 1, step) > 0) {
				uevent_msg_t m;
				bool added = false;
				while (uevent_read(fd, &m)) storage_card_uevent(&m, &added);
				(void)added; /* the node decides, below */
			}
		} else {
			struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)step * 1000000L};
			nanosleep(&ts, NULL);
		}
		found = storage_card_present();
	}
	if (fd >= 0) close(fd);
	if (found) printf("card: the node came after %u ms\n", (unsigned)(mono_ms() - t0));
	else printf("card: waited %d ms for the node; none came\n", CARD_WAIT_MS);
	return found;
}

/* Start-up only, the card exported and no cable read: the run before bound the gadget just
 * now (the export), and the computer needs about 0.7 s to enumerate it again. Early in boot
 * the supplies read no cable either (ruling R19). The UDC is read every HOST_WAIT_STEP_MS
 * until it is configured or HOST_WAIT_MS is over. *waited: how long it took. */
static bool wait_for_host(int *waited) {
	uint64_t t0 = mono_ms(), until = t0 + HOST_WAIT_MS;
	bool host = usbg_state() == UDC_CONFIGURED;
	while (!host) {
		uint64_t now = mono_ms();
		if (now >= until) break;
		int step = (int)(until - now < HOST_WAIT_STEP_MS ? until - now : HOST_WAIT_STEP_MS);
		struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)step * 1000000L};
		nanosleep(&ts, NULL);
		host = usbg_state() == UDC_CONFIGURED;
	}
	*waited = (int)(mono_ms() - t0);
	return host;
}

static bool mount_card(void) {
	if (storage_mount(sys.mp, sys.err, sizeof sys.err)) {
		printf("card: mounted at %s\n", sys.mp);
		sys.mode = CARD_ONLINE;
		return true;
	}
	printf("card: cannot mount: %s\n", sys.err[0] ? sys.err : "no reason given");
	sys.mode = CARD_ERROR;
	return false;
}

bool system_card_start(const char *mount_point) {
	snprintf(sys.mp, sizeof sys.mp, "%s", mount_point);
	const char *answered = getenv(ANSWERED_ENV);
	sys.answered = answered && strcmp(answered, "1") == 0;
	unsetenv(ANSWERED_ENV); /* the mount and the ADB script need not see it */
	const char *gone = getenv(GONE_ENV);
	bool removed = gone && strcmp(gone, "1") == 0; /* after a removal no node means none */
	unsetenv(GONE_ENV);
	const char *failed = getenv(FAILED_ENV);
	sys.export_failed = failed && strcmp(failed, "1") == 0; /* the toast waits for the UI */
	unsetenv(FAILED_ENV);
	const char *dac = getenv(DAC_ENV);
	sys.dac_next = dac && strcmp(dac, "1") == 0;
	unsetenv(DAC_ENV);
	sys.managed = management_on();
	if (!sys.managed) {
		sys.mode = CARD_ONLINE;
		return true;
	}
	/* The computer (ruling R19): the cable is in, or the UDC is configured. Exported with
	 * neither, the start waits up to HOST_WAIT_MS for the UDC: the run before this one bound
	 * the gadget just now (the export), and the computer may still be enumerating it. Only
	 * a UDC still not configured then means the computer has gone. A computer that leaves
	 * later says so with DISCONNECTED or the supply going offline. */
	battery_t b;
	battery_read(&b);
	card_facts_t f = {.mounted = storage_mounted(sys.mp), .present = storage_card_present(),
		.exported = usbg_exported(), .host = b.external || usbg_state() == UDC_CONFIGURED, .waited = removed};
	int host_waited = 0;
	if (f.exported && !f.host) f.host = wait_for_host(&host_waited);
	printf("card: start: mounted=%d present=%d exported=%d host=%d (waited %d ms)\n", f.mounted, f.present,
		f.exported, f.host, host_waited);
	for (;;) {
		switch (sysrules_start(&f)) {
		case CS_USE:
			printf("card: already mounted at %s\n", sys.mp);
			sys.mode = CARD_ONLINE;
			return true;
		case CS_LAZY_UMOUNT:
			printf("card: listed at %s without its node; unmounting lazily\n", sys.mp);
			if (!storage_umount(sys.mp, true)) printf("card: lazy unmount failed\n");
			f.mounted = false;
			continue;
		case CS_MOUNT: return mount_card();
		case CS_WAIT:
			f.present = wait_for_node();
			f.waited = true;
			continue;
		case CS_UNEXPORT_MOUNT: /* exported, and the computer has gone while nobody watched */
			printf("card: the computer has gone; taking the card back\n");
			if (!usbg_unexport()) printf("usb: cannot take the card back from the gadget\n");
			f.exported = false;
			continue;
		case CS_EXPORTED:
			printf("card: exported to the computer\n");
			sys.mode = CARD_EXPORTED;
			return false;
		case CS_ABSENT:
			printf("card: none\n");
			sys.mode = CARD_ABSENT;
			return false;
		}
	}
}

void system_card_failed(const char *err) {
	sys.mode = CARD_ERROR;
	snprintf(sys.err, sizeof sys.err, "%s", err ? err : "");
}

/* ---- the USB cable ----------------------------------------------------------- */

static ui_usb_mode_t usb_pref(void) {
	const char *usb = prefs_get("usb.on_connect", "ask");
	if (strcmp(usb, "dac") == 0) return UI_USB_DAC;
	return strcmp(usb, "storage") == 0 ? UI_USB_STORAGE : strcmp(usb, "charge") == 0 ? UI_USB_CHARGE : UI_USB_ASK;
}

static void window_end(void) {
	if (sys.window) lv_timer_delete(sys.window);
	sys.window = NULL;
	if (!sys.window_up) return;
	sys.window_up = false;
	if (!usbg_unexport()) printf("usb: cannot remove the storage gadget\n");
}

/* The window's end: the gadget stays only while a computer's question is open. */
static void window_due(lv_timer_t *t) {
	(void)t;
	sys.window = NULL; /* a repeat count of 1: LVGL deletes it after this */
	if (sys.host && !sys.answered && usb_pref() == UI_USB_ASK) return;
	window_end();
}

/* Decision 4: with ADB off nothing is bound, so a computer cannot enumerate the R1; a
 * storage gadget without a medium is bound for HOST_WINDOW_MS. */
static void window_start(void) {
	if (sys.window_up || sys.answered || sys.mode != CARD_ONLINE || usbg_adb_gadget() || usbdac_on()) return;
	if (!usbg_export(false)) {
		printf("usb: cannot bind the storage gadget\n");
		usbg_unexport(); /* nothing half-built left */
		return;
	}
	sys.window_up = true;
	sys.window = lv_timer_create(window_due, HOST_WINDOW_MS, NULL);
	lv_timer_set_repeat_count(sys.window, 1);
}

static void export_card(void) {
	sys.answered = true;
	restart(PEND_EXPORT, "mass storage");
}

/* Connect: a cable in (a charger's too: nothing tells them apart until a computer configures
 * us), the card online and not the USB DAC's. */
static bool usb_connectable(void) {
	return sys.managed && !sys.quitting && sys.mode == CARD_ONLINE && (sys.usb_online || sys.host) && !usbdac_on();
}

/* The USB DAC starts or stops (ruling R9): with a cable in, that is this connection's answer (the
 * pref dac must not start the mode again after Stop, the sheet must not come back), and the
 * gadget's rebind sends a disconnect that is not the cable going. */
static void dac_rebind(void) {
	if (sys.usb_online || sys.host) sys.answered = true;
	sys.rebind_until = mono_ms() + DAC_REBIND_MS;
}

/* The USB DAC: a storage window still bound goes first (with ADB off its r1_storage holds the
 * UDC; the mode builds its own gadget). An exported card is taken back first (spec §3 step 2):
 * its unexport is the re-execute, and the next run starts the mode (DAC_ENV); mass_storage.0
 * would else stay linked ahead of uac_sa, and the host would make no sound card of it. */
static void dac_start(void) {
	if (btdac_on()) { /* one DAC mode at a time */
		printf("dac: not started: the Bluetooth DAC is on\n");
		return;
	}
	if (sys.mode == CARD_EXPORTED) {
		if (sys.quitting) return;
		printf("dac: the card is exported; taking it back first\n");
		sys.answered = true; /* this connection's answer, as Stop's */
		sys.dac_next = true;
		restart(PEND_UNEXPORT, "USB DAC");
		return;
	}
	window_end();
	dac_rebind();
	usbdac_start(sys.loop);
}

/* From the cable (the pref or the sheet): the mode, and its page, which shows a failed start's
 * error too. ui_go is false until the page exists: the mode runs regardless. */
static void dac_from_cable(void) {
	sys.answered = true;
	if (btdac_on()) { /* the sheet's choice: not over the Bluetooth DAC, nor its page */
		printf("dac: not started: the Bluetooth DAC is on\n");
		ui_toast(tr("Bluetooth DAC is on"));
		return;
	}
	dac_start();
	ui_go("dac");
}

static void on_usb_choice(int choice) {
	sys.sheet = false;
	if (sys.closing || sys.quitting) return;
	sys.answered = true; /* closed without a choice: Charge only, for this connection */
	if (choice == 0 && sys.mode == CARD_ONLINE) export_card();
	else if (choice == 2) dac_from_cable();
	else window_end();
}

void system_usb_eval(void) {
	if (sys.quitting || !sys.managed) return;
	usb_facts_t f = {.pref = usb_pref(), .host = sys.host, .card_online = sys.mode == CARD_ONLINE,
		.screen_on = sys.screen_on, .answered = sys.answered, .dac_on = usbdac_on(), .btdac_on = btdac_on()};
	switch (sysrules_usb(&f)) {
	case UA_SHEET:
		/* Keep tracking plugs and removals. Home will re-evaluate the current
		 * connection without treating a deferred prompt as an answer. */
		if (!sys.sheet && !ui_setup_active()) {
			sys.sheet = true;
			ui_usb_sheet(on_usb_choice);
		}
		break;
	case UA_EXPORT: export_card(); break;
	case UA_DAC: dac_from_cable(); break;
	case UA_HELD: /* ruling R7: this connection's answer, so the Bluetooth DAC's end starts nothing */
		sys.answered = true;
		printf("dac: not started: the Bluetooth DAC is on (until the cable goes)\n");
		break;
	case UA_NONE: break;
	}
}

/* The cable went: a new connection starts from scratch. */
static void cable_gone(void) {
	if (sys.sheet) {
		sys.closing = true;
		ui_usb_sheet_close();
		sys.closing = false;
	}
	sys.host = sys.connected = sys.answered = false;
	window_end();
}

/* A usb_gadget or udc event (m), or the usb supply's (supply; m NULL: lost messages).
 * The probe: a computer's connect is USB_STATE CONNECTED then CONFIGURED, its going
 * DISCONNECTED (with a udc change); a charger sends only power_supply events, the same
 * as a computer's. Without USB_STATE the UDC's state is read (R8). */
static void usb_event(const uevent_msg_t *m, bool supply) {
	bool host, gone, cable_in = false;
	if (m && m->usb_state) {
		host = strcmp(m->usb_state, "CONFIGURED") == 0;
		gone = strcmp(m->usb_state, "DISCONNECTED") == 0;
	} else if (supply) {
		/* The supply says whether a cable is in (a charger's or a computer's alike); the
		 * UDC, whether a computer has configured us already. */
		battery_t b;
		battery_read(&b);
		gone = !b.external;
		cable_in = b.external && !sys.usb_online;
		sys.usb_online = b.external;
		host = !gone && usbg_state() == UDC_CONFIGURED;
	} else {
		udc_state_t st = usbg_state();
		host = st == UDC_CONFIGURED;
		gone = st == UDC_NOT_ATTACHED;
	}
	if (gone && !supply && (mono_ms() < sys.rebind_until || usbdac_rebinding(DAC_REBIND_MS))) {
		/* The USB DAC's own unbind (R9): the cable stays while the supply reads online. */
		battery_t b;
		battery_read(&b);
		if (b.external) {
			printf("usb: the USB DAC's rebind, not the cable\n");
			gone = false;
			host = false;
		}
	}
	if (sys.mode == CARD_EXPORTED) {
		if (gone) card_event(CE_HOST_GONE);
		else if (usbg_ejected()) card_event(CE_EJECTED); /* as eject_due, sooner if an event comes */
		return;
	}
	if (gone) {
		cable_gone();
		return;
	}
	if (cable_in) window_start();
	if (host) sys.connected = true;
	sys.host = host;
	system_usb_eval();
}

static void eject_due(lv_timer_t *t) {
	(void)t;
	if (usbg_ejected()) card_event(CE_EJECTED);
}

/* The last update's failure, kept by system_finish across the re-execute: shown once. */
static void update_error_toast(void) {
	char path[600], line[256];
	snprintf(path, sizeof path, "%s/update-error", state_dir);
	FILE *f = fopen(path, "r");
	if (!f) return;
	bool got = fgets(line, sizeof line, f) != NULL;
	fclose(f);
	unlink(path);
	if (!got) return;
	line[strcspn(line, "\r\n")] = '\0';
	if (line[0]) ui_toast_status(TOAST_ERROR, "%s", line);
}

void system_start(loop_t *loop) {
	sys.loop = loop;
	sys.screen_on = !display_is_asleep(); /* a re-execute in the dark starts dark */
	if (!ui_library() && sys.mode == CARD_ONLINE) sys.mode = CARD_ERROR; /* root not a mount point */
	switch (sys.mode) {
	case CARD_ABSENT: ui_card(UI_CARD_NONE, NULL); break;
	case CARD_ERROR: ui_card(UI_CARD_ERROR, sys.err); break;
	case CARD_EXPORTED: ui_card(UI_CARD_COMPUTER, NULL); break;
	case CARD_ONLINE: ui_card(UI_CARD_ONLINE, NULL); break;
	}
	lsend_card_changed(sys.mode == CARD_ONLINE);
	update_error_toast(); /* over the card page too */
	if (!sys.managed) return;
	battery_t b;
	battery_read(&b);
	sys.usb_online = b.external;
	sys.host = sys.connected = usbg_state() == UDC_CONFIGURED;
	if (sys.dac_next) { /* the run before took the card back for the USB DAC */
		sys.dac_next = false;
		if (sys.mode != CARD_EXPORTED) { /* never a second re-execute */
			dac_from_cable();
			return;
		}
		printf("dac: the card is still exported; the USB DAC does not start\n");
	}
	if (sys.mode == CARD_EXPORTED) {
		sys.connected = true; /* as system_card_start decided: Stop or an eject keeps the answer */
		sys.eject_timer = lv_timer_create(eject_due, EJECT_CHECK_MS, NULL);
		return;
	}
	/* An answer passed on by the run before is the connection's only while the cable is
	 * still in: one pulled during the re-execute (an eject, then the unplug) sent its gone
	 * event to nobody, and the next plug must ask again (decision 5). */
	if (!sys.usb_online && !sys.host) sys.answered = false;
	if (sys.usb_online && !sys.host) window_start();
	system_usb_eval();
	if (sys.export_failed) { /* after the sheet comes back: opening it hides a toast */
		sys.export_failed = false;
		ui_toast_status(TOAST_ERROR, tr("Couldn't share the card"));
	}
}

static void uevent_handle(const uevent_msg_t *m) {
	/* The USB DAC's host line, card management or not. */
	bool supply = m && m->subsystem && strcmp(m->subsystem, "power_supply") == 0 && m->name && strcmp(m->name, "usb") == 0;
	if (!m || supply || usbg_udc_uevent(m)) usbdac_usb_event();
	if (!m) { /* lost messages: the card and the cable as they are now */
		if (!sys.managed) return;
		bool present = storage_card_present();
		/* The error page's card still there is no insert: Retry is the user's. */
		if ((sys.mode == CARD_ONLINE || sys.mode == CARD_ERROR) && !present) card_event(CE_REMOVED);
		else if (sys.mode == CARD_ABSENT && present) card_event(CE_ADDED);
		else usb_event(NULL, true);
		return;
	}
	if (!sys.managed) return;
	bool added;
	if (storage_card_uevent(m, &added)) {
		card_event(added ? CE_ADDED : CE_REMOVED);
		return;
	}
	if (supply || usbg_udc_uevent(m)) usb_event(supply ? NULL : m, supply);
}

void system_uevent(const uevent_msg_t *m) {
	if (sys.quitting) return;
	uevent_handle(m);
	if (!sys.quitting) ui_usb_changed(); /* the Control Panel's USB sheet, open over a cable coming or going */
}

void system_screen(bool on) {
	sys.screen_on = on;
	if (!sys.managed || sys.quitting) return;
	if (!on) {
		ui_usb_sheet_close(); /* dismissed in the dark: Charge only for this connection */
		return;
	}
	system_usb_eval();
}

void system_card_retry(void) {
	card_event(CE_RETRY);
}

void system_usb_stop(void) {
	card_event(CE_STOP);
}

void system_usb_connect(void) {
	if (!usb_connectable()) return;
	if (sys.sheet) { /* the cable's question, answered here */
		sys.closing = true;
		ui_usb_sheet_close();
		sys.closing = false;
		sys.sheet = false;
	}
	window_end();
	export_card();
}

void system_dac_start(void) {
	dac_start();
}

void system_dac_stop(void) {
	bool on = usbdac_on();
	usbdac_stop();
	if (on) dac_rebind();
}

/* Nothing of this run may reach the next: an fd without FD_CLOEXEC survives execv. */
static void close_on_exec_all(void) {
	long max = sysconf(_SC_OPEN_MAX);
	if (max < 0 || max > 4096) max = 4096;
	for (int fd = 3; fd < max; fd++) {
		int fl = fcntl(fd, F_GETFD);
		if (fl >= 0 && !(fl & FD_CLOEXEC)) fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
	}
}

/* The update's step after the shutdown: the card is unmounted, bootmode.sh sets recovery,
 * the R1 reboots. False: it failed, and the reason is kept for the next start. */
/* log is the English line for the log; shown the translated reason the next start toasts. */
static void update_failed(const char *log, const char *shown) {
	printf("koto: %s\n", log);
	char path[600];
	snprintf(path, sizeof path, "%s/update-error", state_dir);
	FILE *f = fopen(path, "w");
	if (f) {
		fprintf(f, "%s\n", shown);
		fclose(f);
	}
	snprintf(sys.why, sizeof sys.why, "update failed");
}

/* The start script's stopping file (R1_STOPPING; the target's is on tmpfs, the host's in the
 * state directory). Init's shutdown ends this process after the power action: the file tells
 * the script that the end is not a crash and that nothing is to start again. */
static void stopping_path(char *out, size_t cap) {
	const char *e = getenv("R1_STOPPING");
#if defined(R1_TARGET)
	snprintf(out, cap, "%s", e && *e ? e : "/tmp/koto-stopping");
#else
	if (e && *e) snprintf(out, cap, "%s", e);
	else snprintf(out, cap, "%s/stopping", state_dir);
#endif
}

bool system_power(bool reboot) {
	check_stop();
	alive_healthy(); /* asked of a working koto: this start did not fail, however soon it ends */
	char path[600];
	stopping_path(path, sizeof path);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) fprintf(stderr, "koto: cannot write %s: %s\n", path, strerror(errno));
	else close(fd);
	printf("koto: stopping for the %s\n", reboot ? "reboot" : "power off");
	int ring = display_alone_outlive(); /* "Restarting" goes on moving while init stops everything, koto first */
	if (power_exec(reboot)) return true;
	if (ring > 0) {
		kill(ring, SIGKILL);
		waitpid(ring, NULL, 0); /* off the framebuffer before a re-execute opens it */
	}
	unlink(path); /* still running: an end from now on is the script's to count */
	return false;
}

bool system_update_next(void) {
	return sys.pending == PEND_UPDATE;
}

static int bootmode(const char *arg) {
	const char *argv[] = {dev_env("R1_BOOTMODE", "/usr/bin/bootmode.sh"), arg, NULL};
	return child_run(argv, child_limit_ms(), NULL, 0);
}

static bool update_step(void) {
	sync();
	/* The card must be released before recovery: no bootmode if it is not (one retry). */
	if (!storage_umount(sys.mp, false) && !storage_umount(sys.mp, false)) {
		update_failed("Update failed: the card could not be released", tr("Update failed: the card could not be released"));
		return false;
	}
	alive_beat(); /* the unmount may have taken a while */
	int rc = bootmode("Recovery");
	if (rc != 0) {
		char msg[96], shown[192];
		if (rc < 0 || rc == 127) {
			snprintf(msg, sizeof msg, "Update failed: bootmode.sh did not run");
			snprintf(shown, sizeof shown, "%s", tr("Update failed: bootmode.sh did not run"));
		} else {
			snprintf(msg, sizeof msg, "Update failed: bootmode.sh exited %d", rc);
			snprintf(shown, sizeof shown, tr("Update failed: bootmode.sh exited %d"), rc);
		}
		update_failed(msg, shown);
		return false;
	}
	printf("koto: update: recovery set, rebooting\n");
	fflush(stdout);
	if (system_power(true)) return true;
	/* No reboot: a recovery left in mtd5 would install at any later reboot. No argument writes the normal kernel. */
	bootmode(NULL);
	update_failed("Update failed: could not restart", tr("Update failed: could not restart"));
	return false;
}

int system_finish(char **argv) {
	alive_beat(); /* the card's step and the re-execute: koto.sh allows 90 s without one */
	check_stop();
	switch (sys.pending) {
	case PEND_LAZY_UMOUNT:
		/* The error page's card may not be mounted at all (its mount failed). */
		if (sys.mode == CARD_ERROR && !storage_mounted(sys.mp)) break;
		if (!storage_umount(sys.mp, true)) printf("card: lazy unmount failed\n");
		break;
	case PEND_EXPORT:
		/* Never export a card that is still mounted here: both sides would write it. */
		if (!storage_umount(sys.mp, false)) {
			printf("card: cannot unmount; not exported\n");
			sys.export_failed = true;
		} else if (!usbg_export(true)) {
			printf("usb: cannot export the card\n");
			sys.export_failed = true;
		} else sys.window_up = false; /* the export took over its gadget; on a failure it goes below */
		break;
	case PEND_UNEXPORT:
		if (!usbg_unexport()) printf("usb: cannot take the card back from the gadget\n");
		break;
	case PEND_UPDATE:
		if (update_step()) return 0; /* rebooting (the host only logs it) */
		break;
	case PEND_RESTART:
	case PEND_NONE: break;
	}
	if (sys.window_up && !usbg_unexport()) printf("usb: cannot remove the storage gadget\n");
	if (sys.export_failed) {
		setenv(FAILED_ENV, "1", 1);
		printf("usb: the export failed; the next start says so\n");
	}
	if (display_is_asleep()) {
		setenv(DISPLAY_DARK_ENV, "1", 1);
		printf("display: the screen is off; the next start stays dark\n");
	}
	/* A failed export is not an answer kept: the prompt comes back while the cable stays in. */
	if (sys.answered && sys.connected && !sys.export_failed) {
		setenv(ANSWERED_ENV, "1", 1);
		printf("usb: this connection's answer is kept\n");
	}
	if (sys.dac_next) {
		setenv(DAC_ENV, "1", 1);
		printf("dac: the next run starts the USB DAC\n");
	}
	if (sys.gone) {
		setenv(GONE_ENV, "1", 1);
		printf("card: removed; the next start does not wait for it\n");
	}
	printf("koto: restart (%s)\n", sys.why[0] ? sys.why : "asked");
	fflush(stdout);
	fflush(stderr);
	const char *no = getenv("R1_NO_REEXEC");
	if (no && strcmp(no, "1") == 0) return 0;
	close_on_exec_all();
	execv("/proc/self/exe", argv);
	fprintf(stderr, "koto: cannot re-execute: %s\n", strerror(errno));
	return 1; /* the start script counts it and starts koto again */
}

/* r1.upt (any case) at the root of the card, while it is online: its path (cap bytes) and its stat. */
static bool update_file(char *path, size_t cap, struct stat *st) {
	if (sys.mode != CARD_ONLINE || !sys.mp[0]) return false;
	DIR *d = opendir(sys.mp);
	if (!d) return false;
	struct dirent *e;
	bool found = false;
	while (!found && (e = readdir(d))) {
		if (strcasecmp(e->d_name, "r1.upt") != 0) continue;
		snprintf(path, cap, "%s/%s", sys.mp, e->d_name);
		found = stat(path, st) == 0 && S_ISREG(st->st_mode);
	}
	closedir(d);
	return found;
}

static void find_update(ui_system_t *out) {
	char path[1300];
	struct stat st;
	if (!update_file(path, sizeof path, &st)) return;
	const char *name = strrchr(path, '/') + 1;
	out->update_ready = true;
	snprintf(out->update_name, sizeof out->update_name, "%.*s", (int)sizeof out->update_name - 1, name);
	out->update_size = (uint64_t)st.st_size;
	out->update_mtime = (int64_t)st.st_mtime;
}

void system_get(ui_system_t *out) {
	memset(out, 0, sizeof *out);
	out->usb = usb_pref();
	out->usb_storage = sys.mode == CARD_EXPORTED;
	out->usb_connectable = usb_connectable();
	out->lights = system_lights();
	out->charge_limit = system_charge_limit();
	out->charge_limit_last = system_charge_limit_last();
	out->screen_timeout_s = 30; /* as duties reads it: unset or not a number is 30 */
	const char *to = prefs_get("display.timeout", NULL);
	if (to && *to) {
		char *end;
		long n = strtol(to, &end, 10);
		if (*end == '\0' && n >= 0) out->screen_timeout_s = (int)(n > 86400 ? 86400 : n);
	}
	out->standby_on = strcmp(prefs_get("power.standby", "1"), "0") != 0;
	out->standby_after_s = 60; /* as duties reads it: unset or not a number is 60 */
	const char *sa = prefs_get("power.standby_after", NULL);
	if (sa && *sa) {
		char *end;
		long n = strtol(sa, &end, 10);
		if (*end == '\0' && n >= 0) out->standby_after_s = (int)(n > 86400 ? 86400 : n);
	}
	out->suspend_available = power_suspend_available();
	out->keys_screen_off = strcmp(prefs_get("power.keys_screen_off", "1"), "0") != 0;
	out->pause_on_unplug = strcmp(prefs_get("audio.pause_on_unplug", "1"), "0") != 0;
	out->resume_on_replug = strcmp(prefs_get("audio.resume_on_replug", "1"), "0") != 0;
	memcpy(out->panel_rgb, panel_rgb, sizeof panel_rgb);
	out->panel_rgb_available = panelcal_rgb_supported();
	out->panel_cal = system_panel_cal();
	out->panel_cal_available = display_panel_cal_available();
	out->adb = usbg_adb_enabled();
	find_update(out);
	out->version = system_version();
	out->built = R1_BUILD_DATE;
}

void system_set_usb_mode(ui_usb_mode_t m) {
	static const char *const names[] = {[UI_USB_ASK] = "ask", [UI_USB_STORAGE] = "storage", [UI_USB_CHARGE] = "charge",
		[UI_USB_DAC] = "dac"};
	prefs_set("usb.on_connect", (unsigned)m <= UI_USB_DAC ? names[m] : "ask");
}

void system_set_screen_timeout(int seconds) {
	char v[16];
	snprintf(v, sizeof v, "%d", seconds < 0 ? 0 : seconds);
	prefs_set("display.timeout", v);
	duties_power_changed();
}

void system_set_standby(bool on, int after_s) {
	char v[16];
	snprintf(v, sizeof v, "%d", after_s < 0 ? 0 : after_s);
	prefs_set("power.standby", on ? "1" : "0");
	prefs_set("power.standby_after", v);
	duties_power_changed();
}

static bool system_panel_cal(void) {
	return strcmp(prefs_get("display.panel_cal", "1"), "0") != 0;
}

void system_init_panel_cal(void) {
	int rgb[3];
	if (sscanf(prefs_get("display.panel_rgb", ""), "%4d,%4d,%4d", &rgb[0], &rgb[1], &rgb[2]) == 3 &&
	    abs(rgb[0]) <= PANEL_RGB_LIMIT && abs(rgb[1]) <= PANEL_RGB_LIMIT && abs(rgb[2]) <= PANEL_RGB_LIMIT)
		memcpy(panel_rgb, rgb, sizeof panel_rgb);
	display_set_panel_rgb(panel_rgb);
	display_set_panel_cal(system_panel_cal());
}

void system_set_panel_rgb(const int rgb[3], bool save) {
	if (memcmp(panel_rgb, rgb, sizeof panel_rgb)) {
		memcpy(panel_rgb, rgb, sizeof panel_rgb);
		display_set_panel_rgb(rgb);
	}
	if (save) {
		char value[32];
		snprintf(value, sizeof value, "%d,%d,%d", rgb[0], rgb[1], rgb[2]);
		prefs_set("display.panel_rgb", value);
		display_commit_panel_cal();
	}
}

void system_set_panel_cal(bool on) {
	prefs_set("display.panel_cal", on ? "1" : "0");
	display_set_panel_cal(on);
}

void system_set_keys_screen_off(bool on) {
	prefs_set("power.keys_screen_off", on ? "1" : "0");
	duties_power_changed();
}

/* v into the pref; an empty one only over something. */
static void set_beside(const char *key, const char *v) {
	if (v[0] || prefs_get(key, "")[0]) prefs_set(key, v);
}

void system_set_button(int slot, int action, const char *what, const char *name) {
	const char *key = keybind_pref(slot);
	char beside[KEYBIND_PREF_CAP];
	if (!key) return;
	if ((what && strpbrk(what, "\r\n")) || (name && strpbrk(name, "\r\n"))) { /* settings.ini cannot hold it */
		ui_toast("%s", tr("Not available"));
		return;
	}
	if (keybind_what_pref(slot, beside)) set_beside(beside, what ? what : "");
	if (keybind_name_pref(slot, beside)) set_beside(beside, name ? name : "");
	prefs_set(key, keybind_name((kb_action_t)action));
	duties_buttons_changed();
}

void system_set_pause_on_unplug(bool on) {
	prefs_set("audio.pause_on_unplug", on ? "1" : "0");
	duties_power_changed();
}

void system_set_resume_on_replug(bool on) {
	prefs_set("audio.resume_on_replug", on ? "1" : "0");
	duties_power_changed();
}

#define CHARGE_LIMIT_DEFAULT 80 /* %: what the first switch on sets */

/* A limit as saved: 1 to 99, else 0. */
static int limit_pref(const char *key) {
	int pct = atoi(prefs_get(key, "0"));
	return pct > 0 && pct < 100 ? pct : 0;
}

int system_charge_limit(void) {
	return limit_pref("power.charge_limit");
}

int system_charge_limit_last(void) {
	int pct = limit_pref("power.charge_limit_last");
	return pct ? pct : CHARGE_LIMIT_DEFAULT;
}

void system_set_charge_limit(int pct) {
	char v[16];
	int was = system_charge_limit();
	if (pct <= 0 && was > 0) {
		snprintf(v, sizeof v, "%d", was);
		prefs_set("power.charge_limit_last", v);
	}
	snprintf(v, sizeof v, "%d", pct);
	prefs_set("power.charge_limit", v);
	duties_charge_limit_changed();
}

ui_lights_t system_lights(void) {
	const char *v = prefs_get("power.indicator_lights", "1");
	return strcmp(v, "0") == 0 ? UI_LIGHTS_OFF : strcmp(v, "2") == 0 ? UI_LIGHTS_DIM : UI_LIGHTS_NORMAL;
}

void system_set_indicator_lights(ui_lights_t lights) {
	prefs_set("power.indicator_lights", lights == UI_LIGHTS_OFF ? "0" : lights == UI_LIGHTS_DIM ? "2" : "1");
	duties_indicator_lights_changed();
}

int system_get_brightness(void) {
	return display_brightness();
}

void system_set_brightness(int level, bool save) {
	display_set_brightness(level);
	if (!save) return;
	int now = display_brightness(); /* clamped */
	char v[16];
	snprintf(v, sizeof v, "%d", now);
	prefs_set("display.brightness", v);
	printf("brightness: %d saved\n", now);
}

bool system_set_adb(bool on) {
	char err[128];
	/* adb_demo holds the card: S440adb stop would unbind it under the computer, mid-write
	 * perhaps, and leave the gadget half torn down. */
	if (sys.mode == CARD_EXPORTED) {
		ui_toast(tr("ADB: eject the R1 first"));
		return false;
	}
	/* The mode's gadget is adb_demo, or r1_dac holds the UDC: S440adb would take it apart. */
	if (usbdac_on()) {
		ui_toast(tr("ADB: stop USB DAC first"));
		return false;
	}
	if (usbg_adb(on, err, sizeof err)) return true;
	ui_toast_status(TOAST_ERROR, tr("ADB: %s"), err[0] ? err : tr("failed"));
	return false;
}

#define UPDATE_MIN_PCT 30
#define CHECK_TICK_MS 250 /* the check's progress looked at */

/* The image is checked before recovery sees it (uptcheck.c), on a thread of its own: 64 KiB reads and their md5 over
 * the whole file, about 48 MB, which takes seconds on the R1. The toast shows the percentage meanwhile. */
static struct {
	bool running;
	pthread_t thread;
	upt_watch_t watch;
	atomic_bool done;
	atomic_bool hashed; /* past upt_signed, the first half of the percentage */
	upt_result_t result;
	char path[1300];
	char sha256[65]; /* system_install's; "": any image */
	char detail[200], device[32];
	lv_timer_t *timer;
	int shown; /* the percentage toasted */
	bool (*place)(void); /* system_install's; NULL: Update from SD card */
	void (*refused)(void);
} chk;

static void *check_run(void *arg) {
	(void)arg;
	/* The card may have been in a computer since the download: the image is again the signed one, or not looked into. */
	chk.result = chk.sha256[0] ? upt_signed(chk.path, chk.sha256, &chk.watch, chk.detail, sizeof chk.detail) : UPT_OK;
	atomic_store(&chk.watch.permille, 0);
	atomic_store(&chk.hashed, true);
	if (chk.result == UPT_OK)
		chk.result = upt_check(chk.path, "R1", &chk.watch, chk.detail, sizeof chk.detail, chk.device, sizeof chk.device);
	atomic_store(&chk.done, true);
	return NULL;
}

/* A check that runs ends at its next read, its file closed (the card may go next). */
static void check_stop(void) {
	if (!chk.running) return;
	atomic_store(&chk.watch.cancel, true);
	pthread_join(chk.thread, NULL);
	if (chk.timer) lv_timer_delete(chk.timer);
	chk.timer = NULL;
	chk.running = false;
	printf("update: the check of %s stopped\n", chk.path);
}

static void check_progress(int pct) {
	chk.shown = pct;
	if (chk.place) ui_toast(tr("Checking the update\u2026 %d %%"), pct);
	else if (pct) ui_toast(tr("Checking r1.upt\u2026 %d %%"), pct);
	else ui_toast(tr("Checking r1.upt\u2026 0 %%"));
}

static void check_tick(lv_timer_t *t) {
	(void)t;
	if (!atomic_load(&chk.done)) {
		int pct = (int)(atomic_load(&chk.watch.permille) / 10);
		if (chk.sha256[0]) pct = pct / 2 + (atomic_load(&chk.hashed) ? 50 : 0); /* two readings of the file */
		if (pct > chk.shown) check_progress(pct);
		return;
	}
	pthread_join(chk.thread, NULL);
	lv_timer_delete(chk.timer);
	chk.timer = NULL;
	chk.running = false;
	ui_toast_hide();
	if (chk.result == UPT_OK) {
		printf("update: %s checked (an image for the %s)\n", chk.path, chk.device);
		if (chk.place && !chk.place()) {
			ui_toast_status(TOAST_ERROR, tr("The update can't be saved to the card"));
			return;
		}
		restart(PEND_UPDATE, "update");
		return;
	}
	printf("update: %s refused: %s\n", chk.path, chk.detail);
	char body[640];
	if (chk.place) { /* unreadable: the card's trouble, the image may be good */
		if (chk.result != UPT_UNREADABLE) chk.refused();
		snprintf(body, sizeof body, "%s %s", chk.result == UPT_UNREADABLE ? tr("The update can't be read from the card.")
			: tr("The update is not one this R1 can install."), tr("Nothing was installed."));
		ui_notice(tr("Can't update"), body);
		return;
	}
	bool stock_way = false; /* a HiBy image of a shape this check doesn't know may still be good: stock's update can take it */
	switch (chk.result) {
	case UPT_UNREADABLE: snprintf(body, sizeof body, "%s", tr("r1.upt can't be read from the card.")); break;
	case UPT_DAMAGED: snprintf(body, sizeof body, "%s", tr("r1.upt is incomplete or damaged. Copy it to the card again.")); break;
	case UPT_FOREIGN:
		if (chk.device[0]) snprintf(body, sizeof body, tr("r1.upt is for another player (%s), not the HiBy R1."), chk.device);
		else {
			snprintf(body, sizeof body, "%s", tr("The player r1.upt is for can't be read."));
			stock_way = true;
		}
		break;
	default:
		snprintf(body, sizeof body, "%s", tr("r1.upt is not an R1 firmware image."));
		stock_way = true;
		break;
	}
	size_t n = strlen(body);
	/* TR: follows the reason in the notice; a space is added before it */
	snprintf(body + n, sizeof body - n, " %s", tr("Nothing was installed."));
	if (stock_way) {
		n = strlen(body);
		/* TR: "Restart into stock player" is the name of a row in Settings; keep it the same as its translation */
		snprintf(body + n, sizeof body - n, " %s", tr("For a HiBy firmware, use Restart into stock player, then the stock player's own update."));
	}
	ui_notice(tr("Can't update"), body);
}

/* Whether an install may start now: none does, and the battery will last it (else a toast). */
static bool check_may_start(void) {
	int pct;
	bool external;
	if (chk.running || sys.quitting) return false; /* the toast says it is being checked */
	duties_battery_now(&pct, &external);
	if (!external && pct < UPDATE_MIN_PCT) { /* unknown (-1) counts as not enough */
		ui_toast(tr("Charge to 30 %% first"));
		return false;
	}
	return true;
}

/* Checks the image at chk.path. */
static void check_start(bool (*place)(void), void (*refused)(void)) {
	chk.place = place;
	chk.refused = refused;
	atomic_store(&chk.watch.permille, 0);
	atomic_store(&chk.watch.cancel, false);
	atomic_store(&chk.done, false);
	atomic_store(&chk.hashed, false);
	chk.detail[0] = chk.device[0] = '\0';
	if (pthread_create(&chk.thread, NULL, check_run, NULL) != 0) {
		ui_toast_status(TOAST_ERROR, place ? tr("Cannot check the update") : tr("Cannot check r1.upt"));
		return;
	}
	chk.running = true;
	chk.timer = lv_timer_create(check_tick, CHECK_TICK_MS, NULL);
	printf("update: checking %s\n", chk.path);
	check_progress(0);
}

void system_update_from_sd(void) {
	struct stat st;
	if (!check_may_start()) return;
	if (!update_file(chk.path, sizeof chk.path, &st)) {
		ui_toast(tr("No r1.upt on the card"));
		return;
	}
	chk.sha256[0] = '\0';
	check_start(NULL, NULL);
}

void system_install(const char *path, const char *sha256, bool (*place)(void), void (*refused)(void)) {
	if (!check_may_start()) return;
	snprintf(chk.path, sizeof chk.path, "%s", path);
	snprintf(chk.sha256, sizeof chk.sha256, "%s", sha256);
	check_start(place, refused);
}

const char *system_version(void) {
#if !defined(R1_TARGET)
	const char *v = getenv("R1_FAKE_VERSION");
	if (v && *v) return v;
#endif
	return R1_VERSION;
}

void system_boot_stock(void) {
	char path[600];
	snprintf(path, sizeof path, "%s/boot-stock", state_dir);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		fprintf(stderr, "koto: cannot write %s\n", path);
		ui_toast_status(TOAST_ERROR, tr("Cannot restart into the stock player"));
		return;
	}
	fsync(fd);
	close(fd);
	duties_quit(2, "stock player");
}
